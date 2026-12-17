/**
 * @file ai_dialog_bridge.c
 * @brief 云栈桥接层：授权码 → IoT 客户端 → 配网 → AI 对话 → MCP → yield
 *
 * 初始化顺序（照 SDK apps/tuya.ai/your_chat_bot/src/tuya_main.c，但砍掉
 * LCD / 电池 / 打印机 / 低功耗这些本工程用不到的分支）
 * ────────────────────────────────────────────────────────────────────
 *   tal_kv / sw_timer / workq / time_service / cli / authorize
 *     → tuya_authorize_read（KV 里的 uuid + authkey）
 *     → tuya_iot_init(productkey = TUYA_PRODUCT_ID)
 *     → netmgr_init(Wi-Fi) + 配网方式
 *     → sound_fx_release_for_ai()   ★ 见下方 codec 交接
 *     → ai_chat_init(FREE 模式)      内部 tdl_audio_open(mic_cb)
 *     → ai_mcp_init()                订阅 MQTT 连接事件，一次性建 Server
 *     → tuya_iot_start()
 *     → 独立 task 跑 tuya_iot_yield()
 *
 * ★ codec 交接（本工程最容易踩的坑）
 * ──────────────────────────────────
 * sound_fx.c 在自检音阶段已经 tdl_audio_open(hdl, NULL)。而
 * ai_audio_input_init() 内部会再 tdl_audio_open(hdl, __audio_frame_put)。
 * __tdd_audio_open() 每次都跑 tkl_ai_init + tkl_ai_start，连续两次没有
 * uninit 配对会重复初始化 voice 链路。所以这里先 tdl_audio_close()
 * —— SDK 的 __tdd_audio_close 只停 AI 输入侧（tkl_ai_stop/uninit），
 * 正是低功耗路径 close→open 的前半段 —— 让 AI 栈那次 open 成为干净的
 * 重新初始化，mic_cb 也顺理成章被覆盖成 __audio_frame_put。
 * AO 播放通道由 tkl_ai_init 一并重建，游戏音效和 TTS 继续共用。
 */

#include "ai_dialog_bridge.h"

#include <string.h>

#include "cJSON.h"
#include "tal_api.h"
#include "tal_log.h"
#include "tal_cli.h"
#include "tal_thread.h"
#include "tal_system.h"
#include "tkl_output.h"

#include "tuya_iot.h"
#include "tuya_iot_dp.h"
#include "tuya_authorize.h"
#include "netmgr.h"
#if defined(ENABLE_WIFI) && (ENABLE_WIFI == 1)
#include "netconn_wifi.h"
#endif

#include "ai_chat_main.h"
#include "ai_mcp.h"
#include "ai_audio_input.h"
#include "ai_audio_player.h"

#include "sound_fx.h"
#include "game_mode.h"
#include "tuya_kconfig.h"

#ifndef PROJECT_VERSION
#define PROJECT_VERSION "1.1.0"
#endif
#ifndef TUYA_PRODUCT_ID
#define TUYA_PRODUCT_ID "ytqunkrsa49iwtrx"
#endif
#ifndef TUYA_OPENSDK_UUID
#define TUYA_OPENSDK_UUID ""
#endif
#ifndef TUYA_OPENSDK_AUTHKEY
#define TUYA_OPENSDK_AUTHKEY ""
#endif

#define CLOUD_TASK_NAME   "cloud_yield"
#define CLOUD_TASK_STACK  4096
#define CLOUD_TASK_PRIO   4

static tuya_iot_client_t  s_client;
static tuya_iot_license_t s_license;
static THREAD_HANDLE      s_cloud_thread = NULL;
static volatile uint8_t   s_ai_ready     = 0;
static volatile uint8_t   s_cloud_ready  = 0;

/* 期望的唤醒词状态：1=暂停态（允许唤醒词进对话）/ 0=游戏态（禁止）。
 * 1.1.7 起它同时是「KWS 回调准入开关」：__app_kws_cb 靠它决定放行还是丢弃。
 * 初值 1，保证 arbiter 首次 ai_wakeup_enable(false) 不会被幂等跳过、
 * 能真正关掉 KWS，兑现"上电不常驻唤醒"。 */
static volatile uint8_t   s_wakeup_enabled = 1;

/* 1.1.7：KWS 自愈诊断任务句柄 */
static THREAD_HANDLE      s_kws_diag_thread = NULL;

/* 1.1.8：是否观测到 RNN VAD 报过语音。
 * tkl_vad_get_status() 返回的 __s_aec_vad_flag 只在 __tkl_aec_vad_process
 * 内部更新，所以它一旦为 1，就证明「AEC 帧回调 → rnn_vad_process」这条链
 * 是通的、vadflag 会自然变 1，KWS 引擎能自运转；
 * 若长时间恒为 0，则说明 rnn_vad 恒判静音（疑似根因），此时我们用
 * 「强制 vadflag」旁路兜底（见 __kws_diag_task）。 */
static volatile uint8_t   s_vad_alive = 0;

/* ── SDK 接口声明（1.1.7）───────────────────────────────────────────────
 *
 * 用 extern 声明而非 include SDK 头文件：应用层 CMake 只暴露 ${APP_PATH}/src，
 * platform 侧头文件路径不稳定；这些接口在 SDK 里已全局可见。
 *
 * tkl_kws_reg_wakeup_cb 原型是 void(*)(TKL_KWS_WAKEUP_WORD_E)，枚举按 int
 * 传（ARM AAPCS 兼容），故用 void(*)(int) 声明；
 * ai_mode_handle_key 原型是 (TDL_BUTTON_TOUCH_EVENT_E, void*)，同样按 int。
 */
extern OPERATE_RET tkl_kws_enable(void);
extern OPERATE_RET tkl_kws_disable(void);
extern OPERATE_RET tkl_kws_reg_wakeup_cb(void (*wakeup_cb)(int));
extern OPERATE_RET tkl_kws_feed_with_vad(uint8_t *data, uint16_t datalen, uint8_t vadflag);
/* tkl_vad_get_status：RNN VAD 实时状态（0=NONE 1=SPEECH）。用它判断
 * 「麦克风 → VAD → 上行」这条链到底通没通——1.1.5 实测日志里全程没有
 * "kws vad on"（tkl_kws_feed_with_vad 的 vad 翻转打印），说明喂数链
 * 一直没拿到 vadflag=1 的帧。
 * ⚠️ 返回类型必须是 uint8_t：SDK 里 TKL_VAD_STATUS_T 是 typedef uint8_t，
 * 若声明成 int，跨编译单元读 r0 的高 24 位属未定义行为，诊断值会是垃圾。 */
extern uint8_t     tkl_vad_get_status(void);
extern OPERATE_RET tkl_vad_start(void);
/* 1.1.8：放宽 RNN VAD 阈值（公开 API）。SDK 内部默认 MID(-60dB)；
 * 暂停态改用 LOW(-80dB) 让 rnn_vad_process 更容易判定为语音。
 * 枚举 TKL_AUDIO_VAD_THRESHOLD_E = {HIGH=0, MID=1, LOW=2}，按 int 传参
 * （枚举在 AAPCS 下为 32 位整型，ABI 兼容）。 */
extern OPERATE_RET tkl_vad_set_threshold(int level);
#define VAD_THRESHOLD_LOW 2
/* 状态机查询：用于复位确认（SDK ai_manage_mode.h 导出，经 ai_chat_main.h
 * 传递包含已可见，此处不重复声明以免原型冲突） */
extern AI_MODE_STATE_E ai_mode_get_state(void);

/* 前置声明：__ai_event() 里要用它夺回 KWS 回调控制权 */
static void __app_kws_cb(int wakeup_word);

/* ai_chat_init() 会优先读取 KV 中保存的 chat_mode，cfg.default_mode 只在
 * 没有历史配置时生效。若设备曾被 P29 双击切到 HOLD，单击事件在 HOLD 中
 * 只会复位到 IDLE，表现为 KWS 已命中却始终不能进入 LISTEN。
 * 暂停对话必须使用 WAKEUP；切模式后还要重新接管被 SDK 覆盖的 KWS 回调。 */
static OPERATE_RET __ensure_wakeup_mode(void)
{
    AI_CHAT_MODE_E mode = AI_CHAT_MODE_WAKEUP;
    OPERATE_RET rt = ai_mode_get_curr_mode(&mode);
    if (rt != OPRT_OK) {
        bk_printf("[DIAG] get chat mode failed rt=%d\r\n", rt);
        return rt;
    }

    if (mode != AI_CHAT_MODE_WAKEUP) {
        bk_printf("[DIAG] chat mode %d is not WAKEUP, switching\r\n", (int)mode);
        rt = ai_mode_switch(AI_CHAT_MODE_WAKEUP);
        if (rt != OPRT_OK) {
            bk_printf("[DIAG] switch to WAKEUP failed rt=%d\r\n", rt);
            return rt;
        }
    }

    tkl_kws_reg_wakeup_cb(__app_kws_cb);
    return OPRT_OK;
}

/* ── 1.1.10：语音「进入对话」串行分派器 ─────────────────────────────────
 *
 * 为什么要单独一个任务（这是暂停态喊词进不了对话的关键修复）：
 *
 * 旧实现把「切模式 + ai_mode_handle_key()」直接写在 __app_kws_cb() 里。
 * 而 __app_kws_cb 是 KWS 引擎检测线程的回调 —— 它正跑在 KWS 检测循环内部。
 * 在这条上下文里调 ai_mode_handle_key() 会进入
 * player stop → ai_audio_input_reset() → 打断当前 AEC/KWS 喂数 → 播提示音
 * 这一整套重活；SDK 的状态机是另一个任务轮询推动的，回调里一旦阻塞或
 * 触发重入，紧随其后的 set_state(LISTEN) 就会被下一次模式重建/喂数复位
 * 冲掉，结果正是实测看到的：
 *      TUTUClear_WakeWord -> 1 你好涂鸦   （引擎确实识别到了）
 *      KWS HIT word=1 allow=1 state=1     （回调也进来了）
 *      PROBE ... state=1                  （但状态机永远停在 IDLE）
 *
 * 另外 __ensure_wakeup_mode() 也在回调里：一旦 ai_mode_get_curr_mode()
 * 报的不是 WAKEUP（KV 里存着上一版固件写下的 HOLD / ONE_SHOT），
 * 每命中一次就 ai_mode_switch() 重建一次模式 —— 设备日志里
 * 「WAKEUP_info:nihaotuya-...」在每次命中后重复打印，就是这个重建，
 * 重建会把刚设好的 LISTEN 清回 IDLE，等于唤醒词永远「听得见、进不去」。
 *
 * 现在改成：回调只置一个请求标志，所有 SDK 重活都在本任务里串行、可重试地执行。
 */
static volatile uint8_t   s_voice_req        = 0;   /* 1 = 有待处理的进对话请求 */
static THREAD_HANDLE      s_voice_thread     = NULL;
static volatile uint8_t   s_mode_fix_cnt     = 0;   /* 模式自愈节流计数        */

#define VOICE_DISPATCH_TRIES   3     /* handle_key 最多重试次数            */
#define VOICE_STATE_POLL_MS    100   /* 状态机轮询步长                     */
#define VOICE_STATE_POLL_CNT   6     /* 6×100ms = 600ms 等待 LISTEN 落地   */

/* 当前 chat mode 是否已经是 WAKEUP（只读诊断，不改状态） */
static void __log_chat_mode(const char *tag)
{
    AI_CHAT_MODE_E cm = AI_CHAT_MODE_HOLD;
    OPERATE_RET    rt = ai_mode_get_curr_mode(&cm);
    bk_printf("[DIAG] %s: cur_mode=%d (rt=%d) state=%d\r\n",
              tag, (int)cm, rt, (int)ai_mode_get_state());
}

/* 真正把设备拉进 LISTEN 的那一段（只允许在 s_voice_thread 里跑） */
static void __voice_dispatch_do(void)
{
    __log_chat_mode("dispatch before");

    /* 1) 模式必须真的是 WAKEUP。HOLD/ONE_SHOT 下 ai_mode_handle_key 的
     *    SINGLE_CLICK 语义完全不同（HOLD 只是手动开关录音，VAD=MANUAL
     *    不会自动上行），表现就是「喊了词，没有任何反应」。
     *    这里在**非回调上下文**里切换，切完立刻把回调抢回来。 */
    {
        AI_CHAT_MODE_E cm = AI_CHAT_MODE_HOLD;
        if (ai_mode_get_curr_mode(&cm) != OPRT_OK || cm != AI_CHAT_MODE_WAKEUP) {
            OPERATE_RET srt = ai_mode_switch(AI_CHAT_MODE_WAKEUP);
            bk_printf("[DIAG] dispatch: switch WAKEUP rt=%d -> cur_mode=%d\r\n",
                      srt, (int)cm);
            if (srt == OPRT_OK) {
                tkl_kws_reg_wakeup_cb(__app_kws_cb);
            } else {
                /* 切不过去也继续往下一步走：至少把 handle_key 的返回码打出来，
                 * 下一个固件版本能据此定位是「模式切不动」还是「状态机不吃事件」。 */
                s_mode_fix_cnt = 2;
            }
        }
    }

    /* 2) 分发进对话事件，并**等状态机真的走到 LISTEN** 再收工。
     *    旧实现是「调完就走」，SDK 状态机是异步轮询的，于是经常
     *    「调用返回 OK 但状态没变」，用户听到的就是没反应。 */
    for (int attempt = 0; attempt < VOICE_DISPATCH_TRIES; attempt++) {
        OPERATE_RET rt = ai_mode_handle_key(TDL_BUTTON_PRESS_SINGLE_CLICK, NULL);
        bk_printf("[DIAG] dispatch: handle_key #%d rt=%d state=%d\r\n",
                  attempt + 1, rt, (int)ai_mode_get_state());

        for (int i = 0; i < VOICE_STATE_POLL_CNT; i++) {
            AI_MODE_STATE_E st;
            tal_system_sleep(VOICE_STATE_POLL_MS);
            st = ai_mode_get_state();
            if (st >= AI_MODE_STATE_LISTEN && st <= AI_MODE_STATE_SPEAK) {
                bk_printf("[DIAG] dispatch: entered LISTEN, state=%d\r\n", (int)st);
                return;
            }
        }
        bk_printf("[DIAG] dispatch: still idle after #%d, retry\r\n", attempt + 1);
    }

    bk_printf("[DIAG] dispatch: FAILED to enter LISTEN (state=%d)\r\n",
              (int)ai_mode_get_state());
}

static void __voice_dispatch_task(void *arg)
{
    (void)arg;

    for (;;) {
        tal_system_sleep(50);           /* 50ms 一次，对人耳是即时响应 */
        if (!s_voice_req) {
            continue;
        }
        s_voice_req = 0;
        if (!s_ai_ready || !s_wakeup_enabled) {
            bk_printf("[DIAG] dispatch: dropped (ready=%d allow=%d)\r\n",
                      (int)s_ai_ready, (int)s_wakeup_enabled);
            continue;
        }
        __voice_dispatch_do();
    }
}

/* ── IoT 事件 ──────────────────────────────────────────────────────────*/
static void __iot_event(tuya_iot_client_t *client, tuya_event_msg_t *event)
{
    switch (event->id) {
    case TUYA_EVENT_BIND_START:
        PR_NOTICE("iot: bind start (waiting for Smart Life App)");
        break;

    case TUYA_EVENT_DIRECT_MQTT_CONNECTED:
        /* 没有 LCD，配网二维码走串口日志；用智能生活 App 扫或手动输 uuid */
        PR_NOTICE("iot: netcfg QR -> https://smartapp.tuya.com/s/p?p=%s&uuid=%s&v=2.0",
                  TUYA_PRODUCT_ID, s_license.uuid);
        break;

    case TUYA_EVENT_MQTT_CONNECTED:
        s_cloud_ready = 1;
        PR_NOTICE("iot: MQTT connected, device ONLINE");
        break;

    case TUYA_EVENT_MQTT_DISCONNECT:
        s_cloud_ready = 0;
        PR_WARN("iot: MQTT disconnected, game still playable offline");
        break;

    case TUYA_EVENT_DP_RECEIVE_OBJ: {
        dp_obj_recv_t *dpobj = event->value.dpobj;
        if (dpobj != NULL) {
            PR_DEBUG("iot: DP recv cnt=%u", dpobj->dpscnt);
            /* 游戏没有 DP 面板，原样回执即可，避免云端认为下发失败 */
            tuya_iot_dp_obj_report(client, dpobj->devid, dpobj->dps, dpobj->dpscnt, 0);
        }
        break;
    }

    case TUYA_EVENT_RESET_COMPLETE:
        PR_NOTICE("iot: factory reset complete, rebooting");
        tal_system_reset();
        break;

    default:
        break;
    }
}

static bool __network_check(void)
{
    netmgr_status_e status = NETMGR_LINK_DOWN;
    netmgr_conn_get(NETCONN_AUTO, NETCONN_CMD_STATUS, &status);
    return (status == NETMGR_LINK_DOWN) ? false : true;
}

/* 1.1.2：让 AI 对话与游戏音效自动分时。
 * WAKEUP 模式的状态切换会发 MODE_STATE_UPDATE（data = AI_MODE_STATE_E）。
 * - 进入 LISTEN/UPLOAD/THINK/SPEAK（>=2）：说明用户已被唤醒词或 P29 唤起，
 *   游戏音效必须让位，否则会和 ASR/TTS 抢同一个播放通道、吵成一团。
 * - 回到 IDLE(1)：一轮对话结束，恢复游戏音效（若游戏被人工暂停则保持静默）。
 * 这样"游戏运行态直接喊你好涂鸦"也能干净地进入对话，无需先按暂停键。 */
static void __ai_event(AI_NOTIFY_EVENT_T *event)
{
    if (event == NULL || event->type != AI_USER_EVT_MODE_STATE_UPDATE) {
        return;
    }

    AI_MODE_STATE_E st = (AI_MODE_STATE_E)(long)event->data;
    /* 状态机每次真实流转都会发 MODE_STATE_UPDATE（task L225），
     * bk_printf 路由到 COM52。1=IDLE 2=LISTEN 3=UPLOAD 4=THINK 5=SPEAK。
     * 1.1.7：加上 vad 实时状态 —— vad=1 说明 RNN VAD 正在吐语音帧，
     * 这是「麦克风→VAD→KWS 喂数→上行」整条链通不通的实时心跳。 */
    bk_printf("[DIAG] MODE_STATE_UPDATE st=%d wakeup=%d vad=%d\r\n", (int)st,
              (int)s_wakeup_enabled, tkl_vad_get_status());

    /* 1.1.7：SDK 的 __ai_mode_wakeup_init()（MQTT 连上后才执行，比
     * ai_chat_init 晚很多）会无条件 tkl_kws_enable()，把我们在启动时
     * 关掉的 KWS 重新打开 → "应用层认为已关、引擎实际开着"的失配。
     * 首次收到 MODE_STATE_UPDATE 说明模式已初始化完，此时按期望状态补
     * 一次修正，并夺回 KWS 回调控制权。 */
    if (!s_wakeup_enabled) {
        tkl_kws_disable();
        tkl_kws_reg_wakeup_cb(__app_kws_cb);
        bk_printf("[DIAG] KWS re-assert OFF after mode init (mode=%d)\r\n",
                  (int)ai_mode_get_state());
    } else {
        tkl_kws_reg_wakeup_cb(__app_kws_cb);
    }

    if (st >= AI_MODE_STATE_LISTEN && st <= AI_MODE_STATE_SPEAK) {
        sound_fx_suspend();                     /* 对话进行中：静默游戏音效 */
    } else if (st == AI_MODE_STATE_IDLE) {
        if (!game_mode_is_paused()) {           /* 游戏没被暂停才恢复音效 */
            sound_fx_resume();
        }
    }
}

static void __cloud_task(void *arg)
{
    (void)arg;
    for (;;) {
        tuya_iot_yield(&s_client);
    }
}

/* ── KWS 唤醒启停（对外接口 + 仲裁钩子）───────────────────────────────
 *
 * 需求规格：游戏态不监听唤醒词、不常驻；仅暂停态开启 KWS、支持喊词进对话；
 * 恢复游戏立刻关闭休眠。原生 ai_mode 只有 WAKEUP 内部 tkl_kws_enable() 常驻，
 * 没有面向业务的启停 API，故在此封装 ai_wakeup_enable(bool)。
 *
 * KWS 要真正能"听见"，两个条件缺一不可：
 *   ① tkl_kws_enable()  —— 打开 KWS 识别引擎（enable 标志 + 清 ringbuf）；
 *   ② AEC 喂数链在跑    —— __tkl_aec_vad_process() 每帧调
 *      tkl_kws_feed_with_vad() 把 mic 数据写进 KWS ringbuf，而它挂在
 *      tkl_vad_start() 启动的 VAD 链上。
 * 1.1.4 只做了 ① 没保证 ②，所以暂停态喊词无反应。本实现两者一起管：
 *   enable(true)  → 先 ai_audio_input_start()（内部 tkl_vad_start 起喂数），
 *                   再 tkl_kws_enable() 开识别；
 *   enable(false) → 先 tkl_kws_disable()，再 ai_audio_input_stop()
 *                   （内部 tkl_vad_stop 停喂数，KWS 引擎休眠、不误触发）。
 *
 * 上行(wakeup_flag)完全交给 SDK WAKEUP 状态机自管，应用层不插手——
 * 1.1.2 曾用 ai_audio_input_wakeup_set(false) 当开关，那是 __record_task
 * 的发数据总闸，导致"唤醒了却说不出话"，绝不再用。
 *
 * 唤醒回调：SDK WAKEUP 模式内部 __ai_mode_kws_wakeup 收到词后直接切 LISTEN，
 * 走正常 ai_chat 聊天流程；本桥通过 __ai_event 监听状态变化做音效让位，
 * 不硬绑定 your_chat_bot 的默认按键逻辑。P29 按键走独立 handle_key 链兜底。
 *
 * 用 extern 声明而非 include "tkl_kws.h"：应用层 CMake 只暴露 ${APP_PATH}/src，
 * platform 侧头文件路径不稳定；这些 tkl 接口在 SDK 里已全局可见。
 * 声明统一放在文件顶部的「SDK 接口声明」块（__ai_event 用到，必须前置）。 */

/* ── 1.1.7：应用层接管 KWS 唤醒回调 ─────────────────────────────────────
 *
 * SDK 的 __ai_mode_kws_wakeup 直接改 SDK 私有的 sg_mode_set_state，
 * 应用层无法约束它何时生效 → 游戏态喊词会被 SDK 抢先拉进对话、打断游戏
 * （本项目的硬需求是"游戏态喊词不得打断游戏"）。
 * 覆盖它之后由我们自己决定：
 *   游戏态 → 直接 return：唤醒词被本地识别，但绝不进对话、绝不上行。
 *   暂停态 → 转调 ai_mode_handle_key(TDL_BUTTON_PRESS_SINGLE_CLICK)，
 *            走 SDK 里与 P29 按键完全等效的那条路径
 *            （__ai_mode_wakeup_handle_key：player stop → input reset →
 *             CHAT_BREAK → 提示音 → set_state=LISTEN → sg_is_wakeup=true），
 *            该路径已被实测验证可用，且不依赖任何 SDK 私有符号。
 */
static void __app_kws_cb(int wakeup_word)
{
    /* 回调运行在 KWS 检测线程里：这里**只允许**做极短的动作（判断 + 置标志），
     * 绝不能调 ai_mode_handle_key / ai_mode_switch —— 那会打断当前喂数链，
     * 让 SDK 状态机停在 IDLE（1.1.9 实测「识别到词但进不了对话」的根因）。 */
    bk_printf("[DIAG] KWS HIT word=%d allow=%d state=%d vad=%d\r\n",
              wakeup_word, (int)s_wakeup_enabled, (int)ai_mode_get_state(),
              tkl_vad_get_status());

    if (!s_wakeup_enabled) {
        /* 游戏态：识别到也绝不打断游戏 */
        bk_printf("[DIAG] KWS hit ignored (game state)\r\n");
        return;
    }

    s_voice_req = 1;                    /* 交给 __voice_dispatch_task 串行执行 */
}

/* ── 1.1.7：KWS 状态自愈 + 链路诊断任务 ────────────────────────────────
 *
 * 每 1 秒做三件事：
 *  1) 重新注册我们的 KWS 回调 —— SDK 的 __ai_mode_wakeup_init() 会注册它
 *     自己的回调，而且时机不定（MQTT 连上后才发生），每秒重注册一次保证
 *     最终由我们说了算（注册只是函数指针赋值，开销可忽略）。
 *  2) 游戏态探测 KWS 引擎真实 enable 状态：喂 0 字节，
 *     enable→OPRT_OK / 未 enable→OPRT_RESOURCE_NOT_READY，
 *     0 字节不写 ringbuf、无副作用；与期望不符就修正，
 *     这样 SDK 无论何时偷偷 enable 都会被我们按回去。
 *     只在游戏态探测：此时 KWS 本就该关，副作用（一次空 post）无害。
 *  3) 打印链路诊断：VAD 实时状态 + 模式状态 + 期望的唤醒状态。
 */
static void __kws_diag_task(void *arg)
{
    uint8_t probe[1] = {0};
    uint8_t dummy[1] = {0};

    (void)arg;
    for (;;) {
        tal_system_sleep(1000);

        /* (1) 夺回 KWS 回调控制权 */
        tkl_kws_reg_wakeup_cb(__app_kws_cb);

        /* (2) 游戏态：探测并修正引擎 enable 状态 */
        if (!s_wakeup_enabled) {
            OPERATE_RET prt = tkl_kws_feed_with_vad(probe, 0, 0);
            if (prt == OPRT_OK) {
                bk_printf("[DIAG] KWS was ON in game state -> disable\r\n");
                tkl_kws_disable();
            }
        }

        /* (2b) 1.1.10 模式自愈：暂停态发现 chat mode 不是 WAKEUP 时纠正，
         * 但**节流到 5 秒一次**。旧实现是在 KWS 回调里每命中一次就
         * ai_mode_switch() 重建一遍模式（日志里 WAKEUP_info 反复打印），
         * 重建会把刚设好的 LISTEN 清回 IDLE —— 这是「识别到词却不进对话」
         * 的第二个根因。这里挪到后台，且只在确实不对时才动。 */
        {
            AI_CHAT_MODE_E cm = AI_CHAT_MODE_HOLD;
            if (s_wakeup_enabled &&
                ai_mode_get_curr_mode(&cm) == OPRT_OK &&
                cm != AI_CHAT_MODE_WAKEUP) {
                if (++s_mode_fix_cnt >= 5) {
                    OPERATE_RET srt;
                    s_mode_fix_cnt = 0;
                    srt = ai_mode_switch(AI_CHAT_MODE_WAKEUP);
                    bk_printf("[DIAG] mode self-heal: switch WAKEUP rt=%d (was %d)\r\n",
                              srt, (int)cm);
                    tkl_kws_reg_wakeup_cb(__app_kws_cb);
                }
            } else {
                s_mode_fix_cnt = 0;
            }
        }

        /* ── (3) 1.1.8 核心旁路：强制 KWS 的 vadflag ────────────────────
         *
         * 根因（逐行核对 tkl_kws.c 得到）：
         *   tkl_kws_feed_with_vad() 先无条件把数据写进 ringbuf，然后才看
         *   vadflag：vadflag=1 → __tkl_kws_post() 唤醒检测线程；
         *             vadflag=0 → __tkl_kws_drop()  把历史丢到只剩最后 1000ms。
         *   vadflag 来自 __tkl_aec_vad_process 里的 rnn_vad_process()。
         *   只要 rnn_vad 恒判静音 → vadflag 恒 0 → 每帧都在 drop →
         *   ringbuf 永远攒不满 → 检测线程永不被唤醒 → 唤醒词零响应。
         *   （P29 按键链不经过这里，所以按键能对话、喊词永远不行。）
         *
         * 旁路原理：sg_kws_mgr.vadflag 是 KWS 引擎内部的粘滞状态，公开 API
         * tkl_kws_feed_with_vad() 就能改它。我们喂 0 字节 + vadflag=1，
         * 把这个粘滞状态拨到 1；SDK 下一次以 vadflag=0 喂真实音频时就会
         * 命中「1→0」翻转分支 → vad_change=1 → __tkl_kws_post(force=1)
         * 无条件投递信号量 → 检测线程被唤醒，去读 ringbuf 里 SDK 每 20ms
         * 写入的真实 AEC 帧（正是模型需要的 20ms 时域帧格式）。
         * 全程只用公开 API，不改 SDK 一行源码。
         *
         * 只在「暂停态 且 VAD 从未报过语音」时才旁路：
         *   - 游戏态一律不做（绝不打断游戏）；
         *   - 若 tkl_vad_get_status() 变过 1，说明 rnn_vad 本来就正常，
         *     SDK 的 vadflag 会自然变 1，此时不再插手，避免多打乱状态。
         *
         * 节奏 1 秒：ringbuf 由 drop() 保留最后 1000ms，正好凑成模型
         * 需要的 ~1 秒检测窗。 */
        if (s_wakeup_enabled) {
            if (tkl_vad_get_status() == 1) {
                s_vad_alive = 1;      /* VAD 自愈可用，不再旁路 */
            }
            if (!s_vad_alive) {
                tkl_kws_feed_with_vad(dummy, 0, 1);   /* 强制 vadflag=1 */
                bk_printf("[DIAG] KWS vad bypass ON (vad stuck at 0)\r\n");
            }
        }

        /* (4) 链路诊断。cmode 是新加的：只有它是 2(WAKEUP) 时，暂停态喊词
         * 才可能真正进 LISTEN；若一直是 0(HOLD)/1(ONE_SHOT)，说明 KV 里的
         * 旧模式还在生效，需要靠 (2b) 自愈或清 KV（见 README）。 */
        {
            AI_CHAT_MODE_E cm = AI_CHAT_MODE_HOLD;
            (void)ai_mode_get_curr_mode(&cm);
            bk_printf("[DIAG] PROBE allow=%d mode=%d cmode=%d vad=%d alive=%d paused=%d\r\n",
                      (int)s_wakeup_enabled, (int)ai_mode_get_state(), (int)cm,
                      tkl_vad_get_status(), (int)s_vad_alive,
                      (int)game_mode_is_paused());
        }
    }
}

OPERATE_RET ai_wakeup_enable(bool enable)
{
    /* 1.1.7 诊断：确认仲裁钩子确实被调用、调用前后状态 + VAD 实时状态 */
    bk_printf("[DIAG] wakeup_enable(%d) ready=%d prev=%d mode=%d vad=%d\r\n",
              (int)enable, (int)s_ai_ready, (int)s_wakeup_enabled,
              (int)ai_mode_get_state(), tkl_vad_get_status());
    if (!s_ai_ready) {
        PR_WARN("dialog: wakeup_enable(%d) ignored, AI not ready", enable);
        return OPRT_RESOURCE_NOT_READY;
    }
    if ((enable ? 1 : 0) == s_wakeup_enabled) {
        return OPRT_OK;                 /* 幂等：状态没变就不折腾音频链 */
    }

    OPERATE_RET rt = OPRT_OK;

    /* 先落「期望状态」，让 KWS 回调的准入判断立刻生效，避免竞态窗口 */
    s_wakeup_enabled = enable ? 1 : 0;

    if (enable) {
        /* ── 进暂停态：开启唤醒词对话 ────────────────────────────────
         * 顺序说明（每一步都有 SDK 源码依据）：
         *  1) EXIT 把 SDK 状态机压回 IDLE —— WAKEUP 状态机 task 开头有
         *     `if(cur==set) return` 早退，若 set 停在 LISTEN（上一轮对话
         *     结束时 PLAY_END 会回 LISTEN），喊词设的 LISTEN 会因 cur==set
         *     被吃掉 → enter_listen 不执行 → 上行总闸不开 → 词到无声。
         *  2) wakeup_set(false) + reset()：清 ringbuf、复位 VAD，从干净状态开始。
         *  3) wakeup_mode_set(AUTO)：确保 VAD 走 AUTO —— record_task 只有
         *     AUTO 模式才更新 vad_flag，vad_flag 不为 START 就不上行。
         *  4) input_start()：重建 record_task + tkl_vad_start()。
         *  5) 显式 tkl_vad_start() 兜底：RNN VAD 必须 running，否则
         *     rnn_vad_process 恒返回 0 → KWS 拿到的帧 vadflag 恒 0 →
         *     数据被 __tkl_kws_drop 丢弃 → 唤醒词永远识别不到。
         *  6) tkl_kws_enable() 开识别引擎；reg_wakeup_cb 接管回调。
         */
        /* KV 中保存的 chat_mode 优先于 default_mode；先确保当前确实是
         * WAKEUP，否则 HOLD 会把后续 SINGLE_CLICK 当成“回到 IDLE”。
         *
         * 1.1.10：切换失败时**不再整体放弃**。旧实现在这里把 s_wakeup_enabled
         * 打回 0 并 return，后果是暂停态麦克风/KWS 都没起来、allow 一直为 0，
         * 喊词连回调都进不来 —— 用户看到的就是「暂停后完全不能语音对话」。
         * 现在保留对话态，由 __voice_dispatch_task 在真要进对话时再校正并重试。 */
        rt = __ensure_wakeup_mode();
        if (rt != OPRT_OK) {
            bk_printf("[DIAG] wakeup_enable(1): ensure mode failed rt=%d, keep dialog state\r\n",
                      rt);
        }
        __log_chat_mode("wakeup_enable(1)");
        ai_user_event_notify(AI_USER_EVT_EXIT, NULL);
        ai_audio_input_wakeup_set(false);
        ai_audio_input_reset();
        ai_audio_input_wakeup_mode_set(AI_AUDIO_VAD_AUTO);
        ai_audio_input_start();
        tkl_vad_start();
        /* 1.1.8：把 RNN VAD 阈值从 SDK 默认 MID(-60dB) 放宽到 LOW(-80dB)。
         * 阈值越低 rnn_vad_process 越容易判定为语音 → vadflag 更容易变 1
         * → KWS 检测线程能被唤醒。若放宽后 vad 仍恒 0，由 __kws_diag_task
         * 的「强制 vadflag」旁路兜底。 */
        tkl_vad_set_threshold(VAD_THRESHOLD_LOW);
        s_vad_alive = 0;              /* 重新观测本轮的 VAD 活性 */
        rt = tkl_kws_enable();
        tkl_kws_reg_wakeup_cb(__app_kws_cb);
        PR_NOTICE("dialog: WAKEUP ON (pause) rt=%d mode_state=%d vad=%d", rt,
                  (int)ai_mode_get_state(), tkl_vad_get_status());
    } else {
        /* ── 恢复游戏：立刻关闭唤醒识别，绝不误触发、绝不上行 ──────────
         * 顺序说明：先关期望状态（KWS 回调准入立刻失效）→ 注册我们的
         * 回调（覆盖 SDK 的，防止它把我们拉进对话）→ 关识别引擎 →
         * 状态机回 IDLE → 关上行总闸 → 停麦（内部 tkl_vad_stop，
         * RNN VAD 休眠省电）。
         */
        tkl_kws_reg_wakeup_cb(__app_kws_cb);
        rt = tkl_kws_disable();
        ai_user_event_notify(AI_USER_EVT_EXIT, NULL);
        ai_audio_input_wakeup_set(false);
        ai_audio_input_stop();
        PR_NOTICE("dialog: WAKEUP OFF (game) rt=%d mode_state=%d", rt,
                  (int)ai_mode_get_state());
    }
    return rt;
}

/* ── 1.1.9：物理按键直接进入语音对话（不依赖唤醒词引擎）────────────────
 *
 * 背景：T5AI 的 KWS 唤醒词引擎在 T5AI-CORE 上的 vadflag 门控是平台级问题，
 * 依赖它做唯一入口风险太高。所以增加一条完全独立的物理通道：
 * 手柄上某个键 → 直接触发「进入对话」，与 P29 走完全同一条 SDK 路径。
 *
 * 实现要点：调用公开 API ai_mode_handle_key(TDL_BUTTON_PRESS_SINGLE_CLICK)，
 * 它在 WAKEUP 模式下分发到 __ai_mode_wakeup_handle_key —— 与 P29 单击
 * 逐行等效（player stop → input reset → CHAT_BREAK → 提示音 →
 * set_state=LISTEN → sg_is_wakeup=true），已被实测验证可用。
 *
 * 与唤醒词的关系：两条通道是「或」的关系，谁先到谁触发。
 *   - 唤醒词命中 → __app_kws_cb → 同一个 ai_mode_handle_key 调用
 *   - 物理按键   → ai_dialog_talk_now() → 同一个 ai_mode_handle_key 调用
 * 物理通道的价值：即使 KWS 引擎彻底不可用，对话能力依然完整可用。
 */
OPERATE_RET ai_dialog_talk_now(void)
{
    bk_printf("[DIAG] TALK_NOW via physical key, mode=%d vad=%d\r\n",
              (int)ai_mode_get_state(), tkl_vad_get_status());

    if (!s_ai_ready) {
        PR_WARN("dialog: talk_now ignored, AI not ready");
        return OPRT_RESOURCE_NOT_READY;
    }

    /* 未进暂停态时，物理键不应该能拉起对话 —— 否则会打断正在进行的游戏。
     * 暂停态由游戏仲裁层负责切到 DIALOG 并开启麦克风。 */
    if (!s_wakeup_enabled) {
        bk_printf("[DIAG] TALK_NOW ignored (not in dialog state)\r\n");
        return OPRT_COM_ERROR;
    }

    /* 1.1.10：不在调用方上下文里做 SDK 重活（旧实现在按键线程里直接
     * ai_mode_handle_key，同样是「调了但状态没变」）。统一交给分派器，
     * 与唤醒词命中走完全同一条路径，两条入口的行为从此一致。 */
    s_voice_req = 1;
    bk_printf("[DIAG] TALK_NOW queued (cur_mode check in dispatcher)\r\n");
    return OPRT_OK;
}

/* 仲裁层兼容别名：转调统一接口 */
void ai_dialog_input_start(void)
{
    (void)ai_wakeup_enable(true);
}

void ai_dialog_input_stop(void)
{
    (void)ai_wakeup_enable(false);
}

void ai_dialog_player_stop(void)
{
    if (!s_ai_ready) {
        return;
    }
    ai_audio_player_stop(AI_AUDIO_PLAYER_ALL);
}

BOOL_T ai_dialog_is_ready(void)
{
    return s_ai_ready ? TRUE : FALSE;
}

const char *ai_dialog_uuid(void)
{
    return s_license.uuid ? s_license.uuid : "";
}

/* ── 主入口 ────────────────────────────────────────────────────────────*/
OPERATE_RET ai_dialog_bridge_init(void)
{
    OPERATE_RET rt = OPRT_OK;

    PR_NOTICE("dialog bridge: starting, PID=%s", TUYA_PRODUCT_ID);

    /* 1. 云栈依赖的运行时服务。离线课程版没有这些，必须补齐，
     *    否则 authorize 写不进 KV、CLI 也没有，tyutool_cli 写码无响应。 */
    cJSON_InitHooks(&(cJSON_Hooks){.malloc_fn = tal_malloc, .free_fn = tal_free});

    tal_kv_init(&(tal_kv_cfg_t){
        .seed = "vmlkasdh93dlvlcy",
        .key  = "dflfuap134ddlduq",
    });
    tal_sw_timer_init();
    tal_workq_init();
    tal_time_service_init();
    tal_cli_init();
    tuya_authorize_init();

    /* 2. 授权码：运行时从 KV 读，不编进 bin。没写码时留空并强警告，
     *    游戏照常能玩，只是上不了云。 */
    if (OPRT_OK != tuya_authorize_read(&s_license)) {
        s_license.uuid    = TUYA_OPENSDK_UUID;
        s_license.authkey = TUYA_OPENSDK_AUTHKEY;
        PR_WARN("dialog: NO license in KV -> run 'tyutool_cli authorize' to write uuid/authkey");
    } else {
        PR_NOTICE("dialog: license loaded from KV (uuid tail=%.4s)",
                  (strlen(s_license.uuid) > 4) ? s_license.uuid + strlen(s_license.uuid) - 4
                                               : s_license.uuid);
    }

    /* 3. IoT 客户端 */
    rt = tuya_iot_init(&s_client, &(const tuya_iot_config_t){
                                      .software_ver  = PROJECT_VERSION,
                                      .productkey    = TUYA_PRODUCT_ID,
                                      .uuid          = s_license.uuid,
                                      .authkey       = s_license.authkey,
                                      .event_handler = __iot_event,
                                      .network_check = __network_check,
                                  });
    if (rt != OPRT_OK) {
        PR_ERR("dialog: tuya_iot_init failed rt=%d", rt);
        return rt;
    }

    /* 4. 网络与配网方式 */
    netmgr_type_e type = 0;
#if defined(ENABLE_WIFI) && (ENABLE_WIFI == 1)
    type |= NETCONN_WIFI;
#endif
    netmgr_init(type);
#if defined(ENABLE_WIFI) && (ENABLE_WIFI == 1)
    netmgr_conn_set(NETCONN_WIFI, NETCONN_CMD_NETCFG,
                    &(netcfg_args_t){.type = NETCFG_TUYA_BLE | NETCFG_TUYA_WIFI_AP});
#endif

    /* 5. codec 交接：让 AI 栈那次 tdl_audio_open 成为唯一一次干净的 open */
    sound_fx_release_for_ai();

    /* 6. AI 对话组件。默认 WAKEUP：暂停进对话后喊「你好涂鸦」唤醒；
     *    HOLD 仍注册，长按板载 P29 也能直接说话。
     *    KWS 唤醒词模型约 587 KB，靠关掉 LVGL 与微信 GUI 省出的空间容纳。
     *
     *    1.1.3 唤醒词开关：由 game_audio_arbiter 通过 tkl_kws_enable/disable
     *    控制。GAME 态 disable → 游戏音效再响也不会误唤醒；DIALOG 态 enable
     *    → 喊词即进 LISTEN。上行（wakeup_flag）完全交给 SDK 状态机，
     *    应用层不再插手，避免「唤醒了却说不出话」。 */
    AI_CHAT_MODE_CFG_T cfg = {
        .default_mode = AI_CHAT_MODE_WAKEUP,
        .default_vol  = 70,
        .evt_cb       = __ai_event,
    };
    rt = ai_chat_init(&cfg);
    if (rt != OPRT_OK) {
        PR_ERR("dialog: ai_chat_init failed rt=%d (game still playable)", rt);
        sound_fx_ai_ready();        /* 把功放拉回来，别让游戏音效哑掉 */
        return rt;
    }
    s_ai_ready = 1;

    /* 1.1.10：语音「进入对话」串行分派器。唤醒词回调与绿键入口都只丢请求
     * 进来，真正的切模式 / handle_key / 状态确认在这个任务里做，互不抢占。 */
    {
        THREAD_CFG_T voice_cfg = {
            .stackDepth = 4096,
            .priority   = 4,
            .thrdname   = "voice_dsp",
            .psram_mode = 0,
        };
        rt = tal_thread_create_and_start(&s_voice_thread, NULL, NULL,
                                         __voice_dispatch_task, NULL, &voice_cfg);
        if (rt != OPRT_OK) {
            PR_ERR("dialog: voice dispatch task start failed rt=%d", rt);
        }
    }

    /* 1.1.7：起 KWS 自愈 + 链路诊断任务（每秒一次）。
     * 它做两件我们无法从外部观测的事：
     *   ① 持续夺回 KWS 回调控制权（SDK 的 __ai_mode_wakeup_init() 会在
     *      MQTT 连上后注册它自己的回调，时机不可控）；
     *   ② 在游戏态探测 KWS 引擎真实 enable 状态并按期望修正，
     *      杜绝"上电常驻唤醒"。 */
    THREAD_CFG_T kws_cfg = {
        .stackDepth = 2048,
        .priority   = 5,
        .thrdname   = "kws_diag",
        .psram_mode = 0,
    };
    rt = tal_thread_create_and_start(&s_kws_diag_thread, NULL, NULL,
                                     __kws_diag_task, NULL, &kws_cfg);
    if (rt != OPRT_OK) {
        PR_WARN("dialog: kws diag task start failed rt=%d", rt);
    }

    /* AI 栈 open 会重新配置 spk_gpio 并把功放拉回默认，这里再显式打开一次，
     * 同时把游戏音效的音量档位写回去。 */
    sound_fx_ai_ready();

    /* 7. MCP：ai_mcp_init() 订阅 MQTT 连接事件，连上后一次性建 Server。
     *    游戏 6 个工具由 SDK ai_mcp_tools.c 的 __ai_mcp_tools_register() 追加。 */
#if defined(ENABLE_COMP_AI_MCP) && (ENABLE_COMP_AI_MCP == 1)
    rt = ai_mcp_init();
    if (rt != OPRT_OK) {
        PR_WARN("dialog: ai_mcp_init failed rt=%d (dialog works, no game tools)", rt);
    }
#endif

    /* 8. 启动云客户端 + yield 常驻任务 */
    tuya_iot_start(&s_client);

    THREAD_CFG_T thrd = {
        .stackDepth = CLOUD_TASK_STACK,
        .priority   = CLOUD_TASK_PRIO,
        .thrdname   = CLOUD_TASK_NAME,
        .psram_mode = 0,
    };
    rt = tal_thread_create_and_start(&s_cloud_thread, NULL, NULL,
                                     __cloud_task, NULL, &thrd);
    if (rt != OPRT_OK) {
        PR_ERR("dialog: cloud task start failed rt=%d", rt);
        return rt;
    }

    PR_NOTICE("dialog bridge: READY (PID=%s, mode=WAKEUP, game audio shared)",
              TUYA_PRODUCT_ID);
    return OPRT_OK;
}
