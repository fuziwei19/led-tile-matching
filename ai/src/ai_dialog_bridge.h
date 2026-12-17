/**
 * @file ai_dialog_bridge.h
 * @brief 灯带消消乐 AI 版：云栈桥接层
 *
 * 把涂鸦云客户端（授权码 / 配网 / MQTT）和 AI 对话组件
 * （ai_chat_init / ai_mcp_init）接进原本离线的游戏工程，
 * 同时给 game_audio_arbiter 提供三个麦克风 / 播放器钩子。
 *
 * 与「离线课程版」的关系
 * ──────────────────────
 * 离线版 main() 直接进 tuya_app_main()，没有 tuya_iot_init、KV、CLI、
 * authorize，所以 tyutool_cli authorize 写不进码、设备也上不了云。
 * 本模块补的就是这一段；游戏 task / 按键 task / 音效 task 保持不变。
 *
 * 调用位置：tuya_app_main() 里起的 ai_bringup_task，等 sound_fx 自检音
 * 播完、codec 注册好之后再调 ai_dialog_bridge_init()。顺序不能反：
 * ai_chat_init() 内部会 tdl_audio_open(AUDIO_CODEC_NAME)，
 * 设备必须先由 sound_fx.c 注册进 TDL 设备表。
 */

#ifndef __AI_DIALOG_BRIDGE_H__
#define __AI_DIALOG_BRIDGE_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化云栈 + AI 组件，并启动 tuya_iot_yield 常驻任务。
 *        必须由 ai_bringup_task 在 sound_fx_status() 就绪后调用一次。
 * @return OPRT_OK / 错误码（失败时游戏仍可离线运行，只是没有对话）
 */
OPERATE_RET ai_dialog_bridge_init(void);

/** AI 组件是否初始化完成；为假时下面三个钩子不可调用。 */
BOOL_T ai_dialog_is_ready(void);

/** 当前生效的 uuid（配网二维码 / 日志用；未写码时为空串）。 */
const char *ai_dialog_uuid(void);

/* ── 唤醒词启停接口（游戏状态钩子调用）─────────────────────────────────
 *
 * 规格：默认游戏态不监听唤醒词；进入暂停才打开，恢复游戏即关闭休眠。
 *
 *   ai_wakeup_enable(true)   —— 进入暂停：开 KWS 检测 + 恢复 AEC/VAD 喂数
 *                               链路，使「你好涂鸦」可唤醒对话；
 *   ai_wakeup_enable(false)  —— 恢复游戏：关 KWS 检测 + 停 AEC/VAD 喂数，
 *                               引擎休眠不耗算力、不误触发。
 *
 * 两个条件缺一不可：tkl_kws_enable() 只开「识别开关」，而喂给 KWS 的
 * 音频来自 AEC 处理回调（__tkl_aec_vad_process → tkl_kws_feed_with_vad），
 * 后者由 tkl_vad_start()/stop() 控制。本接口把两者封装成一次原子操作。
 *
 * 内部已做 ready / 幂等判断，重复调用或云栈未就绪时都是安全空操作。
 */
OPERATE_RET ai_wakeup_enable(bool enable);

/* ── 物理按键直接进入语音对话（1.1.9）───────────────────────────────────
 *
 * 用途：给唤醒词通道加一条物理兜底。调用方在检测到「对话触发键」时
 * 调它，效果与唤醒词命中完全一致（都是进入正常 AI 对话），但完全不
 * 依赖 T5AI 的 KWS 唤醒词引擎。
 *
 * 内部转调公开 API ai_mode_handle_key(TDL_BUTTON_PRESS_SINGLE_CLICK)，
 * 走 SDK 里与 P29 单击完全等效的那条路径（已被实测验证可用）。
 *
 * 约束：只在暂停态（对话态）有效 —— 游戏进行中调用会被拒绝，
 * 避免物理键把正在进行的游戏打断。
 */
OPERATE_RET ai_dialog_talk_now(void);

/* ── game_audio_arbiter 的三个钩子 ──────────────────────────────────────
 * 内部转调 ai_wakeup_enable()，为课程旧代码保留的兼容别名。
 */
void ai_dialog_input_start(void);
void ai_dialog_input_stop(void);
void ai_dialog_player_stop(void);

#ifdef __cplusplus
}
#endif
#endif /* __AI_DIALOG_BRIDGE_H__ */
