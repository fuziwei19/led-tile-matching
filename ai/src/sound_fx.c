/**
 * @file sound_fx.c
 * @brief 异步音效播放实现。见 sound_fx.h 说明。
 *
 * 为什么不用 ai_audio_player
 * ─────────────────────────
 * 那一层是「播放列表 + 解码 + 重采样」的完整链路，任何一环状态不对都会
 * 静默失败，而且它默认假定音频设备已经被 ai_audio_input_init() 打开过。
 * 这个游戏只需要往外吐一小段 PCM，走最底下的 tdl_audio_play() 更短、
 * 更可控：注册 codec → 打开设备 → 逐块写 16k PCM。
 */

#include "sound_fx.h"
#include "game_sounds.h"

#include <string.h>

#include "tal_api.h"
#include "tal_log.h"
#include "tal_mutex.h"
#include "tal_system.h"
#include "tal_thread.h"

#include "tuya_kconfig.h"       /* AUDIO_CODEC_NAME */
#include "tdd_audio.h"          /* tdd_audio_register / TDD_AUDIO_T5AI_T */
#include "tdl_audio_manage.h"   /* tdl_audio_find / open / play */
#include "tkl_audio.h"          /* TKL_AUDIO_SAMPLE_16K 等 */
#include "tkl_gpio.h"           /* 功放使能脚 */

#define SND_TASK_NAME    "sound_task"
#define SND_TASK_STACK   8192
#define SND_TASK_PRIO    THREAD_PRIO_3
#define SND_POLL_MS      20

/* 平台喇叭固定按 16 kHz 输出（tkl_audio.c 用 cfg.spk_sample 配 DAC），
 * 所以送进去的 PCM 必须重采样到 16 kHz。 */
#define SND_OUT_RATE        16000

/* 每次送的块大小，两个数一起卡住了：
 *
 * 1) 启动阈值。底层 voice write 服务（bk_voice_write_service.c）有个
 *    pool_reach_level 门限：池里攒够 VOICE_WRITE_START_THRESHOLD = 1280 字节
 *    才开始把数据往喇叭送，低于它就只是躺着。所以单次写入必须 ≥ 1280，
 *    否则第一块永远出不去。
 * 2) 消费粒度。同一个文件里 write_size 固定成 320 字节，读的时候一次 320。
 *    写入量必须是 320 的整数倍，否则读出来的块会跨帧错位 —— 声音会变成
 *    加速的杂音甚至整段丢掉。
 *
 * 640 个单声道样本 = 1280 字节，同时满足「≥ 阈值」和「320 的整数倍」。
 * 之前送 1024 字节，两条都不满足，数据全堵在池子里。 */
#define SND_CHUNK_SAMPLES   640

/* 功放使能脚。
 *
 * 这块板是 TUYA_T5AI_CORE（T5AI 核心板 / T5-E1 底板），不是标准
 * TUYA_T5AI_BOARD。两者最容易搞混的地方就在这里：
 *
 *   板型                功放使能    用户按键    指示灯
 *   TUYA_T5AI_BOARD     P28         P12        P1
 *   TUYA_T5AI_CORE      P39  ←      P29        P9
 *
 * 板上丝印的 USER-P29 就是核心板的按键脚，据此确认板型。
 * 功放同理接在 P39：高电平工作、低电平关断。
 *
 * 之前按标准板写成了 P28 —— 那个脚在这块板上跟功放没关系，于是功放
 * 一直处于 shutdown，DAC 输出再正常也是全静音，连自检音都被吞掉。
 *
 * 2026-11-12：工程板型配置（app_default.config 与 config 下的
 * T5AI_CORE.config）已由 TUYA_T5AI_BOARD 正式切到 TUYA_T5AI_CORE，
 * 与实物一致。这次只改配置，
 * P39 等脚位定义不变 —— 正是这个「源码按 CORE 写、配置却按 BOARD 编」的
 * 错位，才让板型切换显得必要。切完以后板级注册的功放脚也是 P39。 */
#define SND_SPK_EN_GPIO     TUYA_GPIO_NUM_39
#define SND_SPK_EN_LEVEL    1       /* 1 = 高电平使能（polarity=0） */

static MUTEX_HANDLE       s_mutex     = NULL;
static int                s_pending   = SND_NONE;  /* 待播放的音效编号 */
static int                s_score_req = -1;        /* 待播报的分数，-1 = 无请求 */
static volatile uint8_t   s_ready     = 0;         /* 音频通路是否可用 */
static volatile int       s_last_err  = 0;         /* 最近一次失败的错误码（诊断用） */
static volatile uint32_t  s_play_ok   = 0;         /* 成功写进喇叭的块数 */
static volatile uint32_t  s_play_err  = 0;         /* 写失败的块数 */
static volatile uint8_t   s_selftest  = 0;         /* 上电自检音是否播放成功 */
static volatile uint8_t   s_enabled   = 1;         /* AI 对话态挂起游戏音效   */
static TDL_AUDIO_HANDLE_T s_audio_hdl = NULL;

/* ── 音量 ───────────────────────────────────────────────────────────────
 *
 * 不能直接拿 0~100 的百分比做步进。平台层的映射非常偏（tkl_ao_set_vol）：
 *
 *     vol   0 ~ 30   →  DAC 增益   0% ~ 49%
 *     vol  30 ~ 100  →  DAC 增益  50% ~ 70%
 *
 * 也就是说 100 往下按到 40，增益只从 70% 掉到 51%，按七八下都听不出
 * 变化；再往下从 30 掉到 0 时又突然小得很快。用它做 10 档调节，手感
 * 会非常差。
 *
 * 所以这里自己定 11 个档位，取值让每一档在听感上都分得开。默认第 8 档
 * （DAC 约 57%），比满音量只低一点点，还能再往上加两档。
 */
static const uint8_t SND_VOL_LUT[11] = {
    /* 档位  0    1    2    3    4    5    6    7    8    9   10 */
          0,   4,   8,  12,  16,  20,  24,  28,  34,  55, 100
};

#define SND_VOL_LVL_MIN   0
#define SND_VOL_LVL_MAX   10
#define SND_VOL_LVL_DEF   8

static volatile int s_vol_lvl     = SND_VOL_LVL_DEF;  /* 目标档位 */
static volatile int s_vol_req     = 0;                /* 按键请求计数 */
static int          s_vol_applied = -1;               /* 已写入设备的档位 */
static int          s_vol_req_seen = 0;

/* ── 音效表 ─────────────────────────────────────────────────────────────
 *
 * 注意：g_sound_*_len 是 const 变量而不是编译期常量（有些还是链接期才定下来），
 * 所以不能拿来初始化 static 数组，只能运行时用 switch 取。
 */
typedef struct {
    const uint8_t *data;
    uint32_t       len;
} sound_entry_t;

static sound_entry_t sound_lookup(SND_ID_E id)
{
    sound_entry_t e = { NULL, 0 };

    switch (id) {
        case SND_READYGO:       e.data = g_sound_readygo;       e.len = g_sound_readygo_len;       break;
        case SND_KAISHI:        e.data = g_sound_kaishi;        e.len = g_sound_kaishi_len;        break;
        case SND_LASER:         e.data = g_sound_laser;         e.len = g_sound_laser_len;         break;
        case SND_XIAOCHU:       e.data = g_sound_xiaochu;       e.len = g_sound_xiaochu_len;       break;
        case SND_JINJI:         e.data = g_sound_jinji;         e.len = g_sound_jinji_len;         break;
        case SND_CUOWU:         e.data = g_sound_cuowu;         e.len = g_sound_cuowu_len;         break;
        case SND_CUOWUWENGWENG: e.data = g_sound_cuowuwengweng; e.len = g_sound_cuowuwengweng_len; break;
        case SND_JINGBAO:       e.data = g_sound_jingbao;       e.len = g_sound_jingbao_len;       break;
        /* SND_SHIBAI（「哈哈你失败了」）自 1.2.0 起不再播放：一局结束改成播报
         * 本轮最终得分（见 sound_do_report_score）。这里故意不建立映射，
         * 让链接器把 g_sound_shibai 那 916 KB 素材回收掉，正好给播报素材腾地方。
         * 想恢复：把下面这行 case 放开即可，资源文件一直都在。 */
        /* case SND_SHIBAI:     e.data = g_sound_shibai;        e.len = g_sound_shibai_len;        break; */
        default:                break;
    }

    return e;
}

/* ── codec 注册 ─────────────────────────────────────────────────────────
 *
 * 板级的 __board_register_audio() 整段包在 `#if defined(AUDIO_CODEC_NAME)` 里，
 * 但板级编译单元（tuya_t5ai_board.c / tuya_t5ai_core.c 都没有）包含
 * tuya_kconfig.h —— 那个宏在板级编译单元里是未定义的，于是整个函数编译
 * 出来是空的。
 *
 * 切到 CORE 后这点尤其重要：CORE 板级把 cfg.aec_enable 硬编码为 1，
 * 若哪天它真的注册成功，就会抢在本函数前面装一个「语音对讲」codec，
 * 纯播放反而可能初始化失败。这里的 find 探活 + aec_enable=0 是双保险。
 *
 * 后果：tdd_audio_register() 从未被调用，TDL 设备表里没有 codec，
 * tdl_audio_find() 必然失败 —— 播放数据全部被静默丢弃，一声都没有。
 *
 * 这里自己注册一次。先用 find 探一下，避免和板级重复注册。
 */
static char s_codec_name[] = AUDIO_CODEC_NAME;

static OPERATE_RET sound_codec_register(void)
{
    TDL_AUDIO_HANDLE_T probe = NULL;

    if (tdl_audio_find(s_codec_name, &probe) == OPRT_OK) {
        /* 正常走不到这里：板级注册函数体为空，codec 只由本文件注册。
         * 一旦出现，说明 SDK 变化让板级抢先注册（CORE 板级 aec_enable=1），
         * 纯播放可能受影响，串口留一条醒目告警便于定位。 */
        PR_WARN("sound: codec already registered by board, aec config unknown");
        return OPRT_OK;
    }

    TDD_AUDIO_T5AI_T cfg;
    memset(&cfg, 0, sizeof(cfg));

    /* aec_enable = 0 很关键：平台层 tkl_ai_init() 的条件是
     *     if (spk_sample == 0 || enable)  → 走 AEC 语音对讲路径
     * 关掉 AEC、同时给一个非 0 的 spk_sample，才会走「纯播放」的简单路径。
     * 游戏不用麦克风，AEC 只会增加初始化失败的几率。 */
    cfg.aec_enable       = 0;
    cfg.ai_chn           = TKL_AI_0;
    cfg.sample_rate      = TKL_AUDIO_SAMPLE_16K;
    cfg.data_bits        = TKL_AUDIO_DATABITS_16;
    cfg.channel          = TKL_AUDIO_CHANNEL_MONO;
    cfg.spk_sample_rate  = TKL_AUDIO_SAMPLE_16K;
    cfg.spk_pin          = SND_SPK_EN_GPIO;     /* P39：核心板功放使能 */
    cfg.spk_pin_polarity = 0;                    /* 0 = 低电平静音、高电平工作 */

    OPERATE_RET rt = tdd_audio_register(s_codec_name, cfg);
    if (rt != OPRT_OK) {
        PR_ERR("sound: codec register failed rt=%d", rt);
    }
    return rt;
}

/* ── 功放使能 ───────────────────────────────────────────────────────────
 *
 * 不把这件事交给 tkl_ai_init 的隐式初始化，原因有三：
 *   1. 那条路径只在 spk_gpio < 56 时生效，一旦上层传错就直接跳过；
 *   2. 它把 mode 写成 PULLUP/PULLDOWN 来表达极性，语义绕，不同 SDK 版本
 *      行为未必一致；
 *   3. tkl_ai_stop() 和出错清理 __tkl_ai_error_cleanup() 都会把这个脚
 *      拉回静音态 —— 任何一次误触都会让后面所有播放变成无声。
 *
 * 所以这里自己钉死方向与电平，播放前再确认一次。代价只有一次寄存器写。
 */
static void sound_pa_set(int on)
{
    TUYA_GPIO_BASE_CFG_T cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.direct = TUYA_GPIO_OUTPUT;
    cfg.mode   = TUYA_GPIO_PUSH_PULL;
    cfg.level  = on ? TUYA_GPIO_LEVEL_HIGH : TUYA_GPIO_LEVEL_LOW;

    tkl_gpio_init(SND_SPK_EN_GPIO, &cfg);
    tkl_gpio_write(SND_SPK_EN_GPIO, cfg.level);
}

/* ── 打开音频设备 ───────────────────────────────────────────────────────
 * tdl_audio_open() → __tdd_audio_open() → tkl_ai_init() + tkl_ai_start()，
 * 这一步才会真正配置 codec 并起喇叭数据流。
 * 而 tkl_ao_put_frame() 第一行就是「未 init/start 直接返回 NOT_READY」，
 * 所以没 open 就播放，数据被原样丢掉。
 */
static OPERATE_RET sound_audio_hw_open(void)
{
    OPERATE_RET rt = tdl_audio_find(s_codec_name, &s_audio_hdl);
    if (rt != OPRT_OK || s_audio_hdl == NULL) {
        PR_ERR("sound: audio device not found rt=%d", rt);
        return (rt != OPRT_OK) ? rt : OPRT_COM_ERROR;
    }

    rt = tdl_audio_open(s_audio_hdl, NULL);   /* mic_cb = NULL，不录音 */
    if (rt != OPRT_OK) {
        PR_ERR("sound: audio open failed rt=%d", rt);
        s_audio_hdl = NULL;
        return rt;
    }

    /* tkl_ai_init/start 已经跑过（喇叭数据流已建立），这里把功放明确打开。
     * CS8302M 从 shutdown 唤醒到输出稳定约 10~20 ms，给足再开始送数据，
     * 否则开头那一小段会被削掉，听起来像"没响"。 */
    sound_pa_set(1);
    tal_system_sleep(30);

    /* 用默认档位起机；自检音和后面的游戏音效都是这个响度 */
    s_vol_applied = s_vol_lvl;
    tdl_audio_volume_set(s_audio_hdl, SND_VOL_LUT[s_vol_applied]);
    return OPRT_OK;
}

/* ── WAV 解析 ───────────────────────────────────────────────────────────
 * 游戏音效是标准 PCM WAV（44.1 kHz / 单声道 / 16 bit）。这里只需要拿到
 * 采样率和 data 段的位置，不做解码。
 */
typedef struct {
    const uint8_t *data;
    uint32_t       len;         /* data 段字节数 */
    uint32_t       rate;        /* 源采样率 */
    uint16_t       bits;
    uint16_t       channels;
} wav_info_t;

static uint16_t wav_rd16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static uint32_t wav_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int wav_parse(const uint8_t *buf, uint32_t len, wav_info_t *out)
{
    if (buf == NULL || out == NULL || len < 44) {
        return -1;
    }
    if (memcmp(buf, "RIFF", 4) != 0 || memcmp(buf + 8, "WAVE", 4) != 0) {
        return -2;
    }

    memset(out, 0, sizeof(*out));

    uint32_t pos      = 12;
    int      have_fmt = 0;

    while (pos + 8 <= len) {
        const uint8_t *id = buf + pos;
        uint32_t       sz = wav_rd32(buf + pos + 4);
        pos += 8;

        if (sz > len - pos) {
            sz = len - pos;         /* 截断的数据也能凑合播 */
        }

        if (memcmp(id, "fmt ", 4) == 0 && sz >= 16) {
            out->channels = wav_rd16(buf + pos + 2);
            out->rate     = wav_rd32(buf + pos + 4);
            out->bits     = wav_rd16(buf + pos + 14);
            have_fmt = 1;
        } else if (memcmp(id, "data", 4) == 0) {
            if (!have_fmt || out->rate == 0) {
                return -3;
            }
            out->data = buf + pos;
            out->len  = sz;
            return 0;
        }

        pos += sz + (sz & 1u);      /* chunk 按偶数字节对齐 */
    }

    return -4;
}

/* ── 重采样并送喇叭 ─────────────────────────────────────────────────────
 * tdl_audio_play() 最终会阻塞在 ring buffer 上（满了就 sleep 重试），
 * 所以这里分块写，内存占用恒定，不需要为整段音效申请缓冲。
 */
static void sound_stream_pcm(const wav_info_t *w)
{
    if (w->bits != 16 || w->data == NULL || w->len < 4) {
        return;
    }

    const int16_t *src   = (const int16_t *)w->data;
    uint32_t       ch    = (w->channels == 2) ? 2u : 1u;
    uint32_t       src_n = (w->len / 2u) / ch;
    if (src_n < 2) {
        return;
    }

    uint32_t out_total = (uint32_t)(((uint64_t)src_n * SND_OUT_RATE) / w->rate);
    if (out_total == 0) {
        return;
    }

    /* 源采样率已经等于 16k 时 step 正好是 1.0，下面就是直通 */
    uint32_t step_q16 = (uint32_t)(((uint64_t)w->rate << 16) / SND_OUT_RATE);
    uint32_t pos_q16  = 0;

    int16_t buf[SND_CHUNK_SAMPLES];

    for (uint32_t done = 0; done < out_total; ) {
        uint32_t n = out_total - done;
        if (n > SND_CHUNK_SAMPLES) {
            n = SND_CHUNK_SAMPLES;
        }

        for (uint32_t i = 0; i < n; i++) {
            uint32_t idx  = pos_q16 >> 16;
            uint32_t frac = pos_q16 & 0xFFFFu;

            if (idx >= src_n - 1) {
                buf[i] = src[(src_n - 1) * ch];
            } else {
                int32_t a = src[idx * ch];
                int32_t b = src[(idx + 1) * ch];
                /* 用 64 位算：两个 16 位样本的差可以到 ±65535，
                 * 再乘 65535（frac）会溢出 int32。 */
                int32_t d = (int32_t)(((int64_t)(b - a) * (int32_t)frac) >> 16);
                buf[i] = (int16_t)(a + d);
            }

            pos_q16 += step_q16;
        }

        /* 返回值必须看：tkl_ao_put_frame 写不进时返回 OPRT_TIMEOUT，
         * 以前忽略它，整段音效静默丢掉都查不出来。 */
        OPERATE_RET prt = tdl_audio_play(s_audio_hdl, (uint8_t *)buf, n * 2u);
        if (prt != OPRT_OK) {
            s_play_err++;
            return;                 /* 通路已经堵住，别继续硬塞 */
        }
        s_play_ok++;

        done += n;
    }
}

/* ── 上电自检音 ─────────────────────────────────────────────────────────
 *
 * 这段不依赖任何 WAV 资源，直接合成 440 Hz 方波送进喇叭。
 * 目的只有一个：把「硬件通路到底响不响」和「音效数据对不对」两件事分开。
 * 上电听到一声短促的「嘀——」说明 DAC + 功放是通的，问题只在音效数据；
 * 听不到就说明通路本身没打开，得从功放使能 / 采样率那侧查。
 */
static void sound_selftest_tone(void)
{
    int16_t  buf[SND_CHUNK_SAMPLES];

    /* 三声短促的「嘀」，1 kHz。比一声长音更容易在环境噪声里被听出来，
     * 也能顺带确认喇叭瞬态正常（不是只能"嗡"一下）。 */
    uint32_t beep    = (SND_OUT_RATE * 120u) / 1000u;   /* 每声 120 ms */
    uint32_t gap     = (SND_OUT_RATE * 110u) / 1000u;
    uint32_t period  = beep + gap;
    uint32_t real_n  = period * 3u;
    uint32_t half    = SND_OUT_RATE / 2000u;            /* 1 kHz 半周期 */
    uint32_t fade    = (SND_OUT_RATE * 6u) / 1000u;     /* 6 ms 渐入渐出 */
    uint32_t pos     = 0;

    s_selftest = 0;

    if (half == 0 || fade == 0) {
        return;
    }

    /* 补齐到整块：底层池子按 1280 字节起步，最后一块不足会被留在池子里，
     * 尾巴丢掉听不出来，但补齐更干净。 */
    uint32_t total = ((real_n + SND_CHUNK_SAMPLES - 1u) / SND_CHUNK_SAMPLES) * SND_CHUNK_SAMPLES;

    for (uint32_t done = 0; done < total; ) {
        uint32_t n = total - done;
        if (n > SND_CHUNK_SAMPLES) {
            n = SND_CHUNK_SAMPLES;
        }

        for (uint32_t i = 0; i < n; i++, pos++) {
            uint32_t at  = done + i;
            uint32_t rel = at % period;
            int16_t  v   = 0;

            if (at < real_n && rel < beep) {
                v = ((pos / half) & 1u) ? (int16_t)-12000 : (int16_t)12000;

                if (rel < fade) {                       /* 渐入，防爆音 */
                    v = (int16_t)((int32_t)v * (int32_t)rel / (int32_t)fade);
                } else if (rel + fade > beep) {         /* 渐出 */
                    v = (int16_t)((int32_t)v * (int32_t)(beep - rel) / (int32_t)fade);
                }
            }

            buf[i] = v;
        }

        if (tdl_audio_play(s_audio_hdl, (uint8_t *)buf, n * 2u) != OPRT_OK) {
            return;                 /* s_selftest 保持 0 */
        }

        done += n;
    }

    s_selftest = 1;
}

/* ── 通用短提示音 ───────────────────────────────────────────────────────
 *
 * 两段方波，各带自己的渐入渐出，所以听起来是「嘀·嘀」两声。
 * 相位按段内位置重新起算，换频率时不会因为相位跳变产生咔哒声。
 * 不依赖任何 WAV 资源，调音量时随时可用。
 */
static void sound_tone(uint32_t f1_hz, uint32_t f2_hz, uint32_t ms1, uint32_t ms2)
{
    int16_t  buf[SND_CHUNK_SAMPLES];

    uint32_t n1     = (SND_OUT_RATE * ms1) / 1000u;
    uint32_t n2     = (SND_OUT_RATE * ms2) / 1000u;
    uint32_t real_n = n1 + n2;
    uint32_t fade   = (SND_OUT_RATE * 5u) / 1000u;      /* 5 ms */

    if (real_n == 0 || fade == 0) {
        return;
    }

    /* 补齐到整块，避免尾巴留在底层池子里 */
    uint32_t total = ((real_n + SND_CHUNK_SAMPLES - 1u) / SND_CHUNK_SAMPLES) * SND_CHUNK_SAMPLES;

    for (uint32_t done = 0; done < total; ) {
        uint32_t n = total - done;
        if (n > SND_CHUNK_SAMPLES) {
            n = SND_CHUNK_SAMPLES;
        }

        for (uint32_t i = 0; i < n; i++) {
            uint32_t at  = done + i;
            int16_t  v   = 0;

            if (at < real_n) {
                uint32_t in1 = (at < n1) ? 1u : 0u;
                uint32_t f   = in1 ? f1_hz : f2_hz;
                uint32_t rel = in1 ? at : (at - n1);
                uint32_t seg = in1 ? n1 : n2;

                uint32_t half = (f == 0) ? 0 : (SND_OUT_RATE / (f * 2u));
                if (half == 0) {
                    half = 1;
                }

                v = ((rel / half) & 1u) ? (int16_t)-8000 : (int16_t)8000;

                if (rel < fade) {
                    v = (int16_t)((int32_t)v * (int32_t)rel / (int32_t)fade);
                } else if (rel + fade > seg) {
                    v = (int16_t)((int32_t)v * (int32_t)(seg - rel) / (int32_t)fade);
                }
            }

            buf[i] = v;
        }

        if (tdl_audio_play(s_audio_hdl, (uint8_t *)buf, n * 2u) != OPRT_OK) {
            s_play_err++;
            return;
        }
        s_play_ok++;

        done += n;
    }
}

/* ── 音量：写入设备 + 听觉反馈 ─────────────────────────────────────────
 *
 * 调音量之所以要「调完立刻响一声」，是因为这块板子没有屏幕也没有串口，
 * 用户唯一能确认「刚才那一下有没有生效、现在是多大」的渠道就是耳朵。
 * 升调用上行音、降调用下行音、到顶/到底用一声低音，不用记就能听出来。
 */
static void sound_volume_apply(int lvl)
{
    if (lvl < SND_VOL_LVL_MIN) {
        lvl = SND_VOL_LVL_MIN;
    }
    if (lvl > SND_VOL_LVL_MAX) {
        lvl = SND_VOL_LVL_MAX;
    }

    if (!s_ready || s_audio_hdl == NULL) {
        return;
    }

    tdl_audio_volume_set(s_audio_hdl, SND_VOL_LUT[lvl]);
    s_vol_applied = lvl;
}

static void sound_volume_cue(int old_lvl, int new_lvl)
{
    if (new_lvl > old_lvl) {
        sound_tone(660, 990, 60, 70);       /* 升调：加大了 */
    } else if (new_lvl < old_lvl) {
        sound_tone(990, 660, 60, 70);       /* 降调：减小了 */
    } else {
        sound_tone(300, 300, 140, 1);       /* 单声低音：已经到顶 / 到底 */
    }
}

/* ── 真正做音频操作 ─────────────────────────────────────────────────────*/
static void sound_do_play(SND_ID_E id)
{
    if (!s_ready || s_audio_hdl == NULL || !s_enabled) {
        return;     /* 对话态：音效全部静默，喇叭让给 TTS */
    }

    if (id == SND_STOP || id == SND_NONE) {
        return;     /* 音效都很短，不必打断；新请求会覆盖旧的 */
    }

    sound_entry_t e = sound_lookup(id);
    if (e.data == NULL || e.len == 0) {
        return;
    }

    /* 每次播放前再确认一遍功放是开着的：SDK 在 stop / 出错清理时会把
     * 这个脚拉低，一旦发生过，后面所有音效都会静音且毫无征兆。 */
    sound_pa_set(1);

    wav_info_t w;
    if (wav_parse(e.data, e.len, &w) != 0) {
        PR_WARN("sound: wav parse failed id=%d", (int)id);
        return;
    }

    sound_stream_pcm(&w);
}

/* ── 本轮最终得分播报 ───────────────────────────────────────────────────
 *
 * 分数只有运行时才知道，不可能给 0~99 每个分数都存一段语音（要 2 MB 以上，
 * 这个工程 AP 核装不下）。所以按中文读法把一句话拆成「十位 + 个位」两段
 * 素材，播的时候现拼：
 *
 *     0 ~ 9    零 一 二 …
 *     10       十
 *     11 ~ 19  十 + 一 二 …
 *     20 ~ 99  二十 / 三十 … + 个位（个位是 0 就只读十位）
 *     超范围    钳到 0 ~ 99
 *
 * 每段都是一段独立 WAV，段与段之间不 sleep：底层播放池是持续消费的，
 * 连着写进去听感就是一句话。段末尾巴不足一个整块时会留在池子里，
 * 正好由下一段的数据顶出去，不会被吞。
 */
static void sound_stream_clip(const uint8_t *data, uint32_t len)
{
    if (data == NULL || len == 0) {
        return;
    }

    wav_info_t w;
    if (wav_parse(data, len, &w) != 0) {
        PR_WARN("sound: score clip parse failed");
        return;
    }

    sound_stream_pcm(&w);
}

static void sound_stream_digit(int d)
{
    switch (d) {
        case 0: sound_stream_clip(g_score_d0, g_score_d0_len); break;
        case 1: sound_stream_clip(g_score_d1, g_score_d1_len); break;
        case 2: sound_stream_clip(g_score_d2, g_score_d2_len); break;
        case 3: sound_stream_clip(g_score_d3, g_score_d3_len); break;
        case 4: sound_stream_clip(g_score_d4, g_score_d4_len); break;
        case 5: sound_stream_clip(g_score_d5, g_score_d5_len); break;
        case 6: sound_stream_clip(g_score_d6, g_score_d6_len); break;
        case 7: sound_stream_clip(g_score_d7, g_score_d7_len); break;
        case 8: sound_stream_clip(g_score_d8, g_score_d8_len); break;
        case 9: sound_stream_clip(g_score_d9, g_score_d9_len); break;
        default: break;
    }
}

/** @param t 十位数字，2 ~ 9 */
static void sound_stream_tens(int t)
{
    switch (t) {
        case 2: sound_stream_clip(g_score_t20, g_score_t20_len); break;
        case 3: sound_stream_clip(g_score_t30, g_score_t30_len); break;
        case 4: sound_stream_clip(g_score_t40, g_score_t40_len); break;
        case 5: sound_stream_clip(g_score_t50, g_score_t50_len); break;
        case 6: sound_stream_clip(g_score_t60, g_score_t60_len); break;
        case 7: sound_stream_clip(g_score_t70, g_score_t70_len); break;
        case 8: sound_stream_clip(g_score_t80, g_score_t80_len); break;
        case 9: sound_stream_clip(g_score_t90, g_score_t90_len); break;
        default: break;
    }
}

static void sound_do_report_score(int score)
{
    if (!s_ready || s_audio_hdl == NULL || !s_enabled) {
        return;     /* 对话态：让喇叭给 TTS */
    }

    if (score < 0) {
        score = 0;
    }
    if (score > 99) {
        score = 99;     /* 素材只做到 99，够一局用 */
    }

    sound_pa_set(1);    /* SDK stop / 出错清理会拉低功放脚，播前再确认一次 */

    sound_stream_clip(g_score_pre, g_score_pre_len);

    if (score < 10) {
        sound_stream_digit(score);
    } else if (score < 20) {
        sound_stream_clip(g_score_ten, g_score_ten_len);
        if (score % 10) {
            sound_stream_digit(score % 10);
        }
    } else {
        sound_stream_tens(score / 10);
        if (score % 10) {
            sound_stream_digit(score % 10);
        }
    }

    sound_stream_clip(g_score_unit, g_score_unit_len);
}

static void sound_task(void *arg)
{
    (void)arg;

    OPERATE_RET rt = sound_codec_register();

    /* 打开设备，失败重试几次：codec 上电有时序要求 */
    for (int i = 0; rt == OPRT_OK && i < 3; i++) {
        rt = sound_audio_hw_open();
        if (rt == OPRT_OK) {
            PR_NOTICE("sound: audio hw opened (try %d)", i + 1);
            break;
        }
        tal_system_sleep(200);
    }

    if (rt == OPRT_OK) {
        /* DAC / 功放上电到稳定输出有几十毫秒的爬升，立刻写数据容易被吞掉 */
        tal_system_sleep(200);
        sound_selftest_tone();
        s_ready = 1;
        PR_NOTICE("sound: ready (selftest %u, ok=%u err=%u)",
                  s_selftest, s_play_ok, s_play_err);
    } else {
        s_last_err = (int)rt;
        PR_ERR("sound: init failed rt=%d (mute)", rt);
    }

    for (;;) {
        int want = SND_NONE;
        int vol_req = 0;
        int vol_lvl = 0;
        int score_req = -1;

        tal_mutex_lock(s_mutex);
        want        = s_pending;
        s_pending   = SND_NONE;
        vol_req     = s_vol_req;
        vol_lvl     = s_vol_lvl;
        score_req   = s_score_req;   /* 只读不清：音量分支 continue 时不能丢 */
        tal_mutex_unlock(s_mutex);

        /* 音量请求优先于音效：这是用户刚做的操作，要立刻有反馈 */
        if (vol_req != s_vol_req_seen) {
            s_vol_req_seen = vol_req;
            if (!s_enabled) {
                continue;       /* 对话态只记账，不播音量提示音打断 TTS */
            }

            int old = (s_vol_applied < 0) ? vol_lvl : s_vol_applied;

            sound_volume_apply(vol_lvl);
            if (s_ready) {
                sound_volume_cue(old, vol_lvl);
            }
            PR_NOTICE("sound: vol %d -> %d", old, vol_lvl);
            continue;               /* 本轮已经播过提示音，别压掉它 */
        }

        if (want != SND_NONE) {
            sound_do_play((SND_ID_E)want);
        } else if (score_req >= 0) {
            /* 音效优先于播报：通关音 / 结算音先出来，紧接着再报分 */
            sound_do_report_score(score_req);

            tal_mutex_lock(s_mutex);
            if (s_score_req == score_req) {
                s_score_req = -1;   /* 播完才清；期间来的新请求留着下轮播 */
            }
            tal_mutex_unlock(s_mutex);
        }

        tal_system_sleep(SND_POLL_MS);
    }
}

void sound_fx_init(void)
{
    if (s_mutex == NULL) {
        if (tal_mutex_create_init(&s_mutex) != OPRT_OK) {
            PR_ERR("sound_fx_init: mutex create failed");
            return;
        }
    }

    THREAD_HANDLE thrd = NULL;
    THREAD_CFG_T  cfg  = {
        .stackDepth = SND_TASK_STACK,
        .priority   = SND_TASK_PRIO,
        .thrdname   = SND_TASK_NAME,
    };

    OPERATE_RET rt = tal_thread_create_and_start(&thrd, NULL, NULL,
                                                 sound_task, NULL, &cfg);
    if (rt != OPRT_OK) {
        PR_ERR("sound_fx_init: thread create failed rt=%d", rt);
    }
}

void sound_fx_play(SND_ID_E id)
{
    if (s_mutex == NULL || id == SND_NONE) {
        return;
    }
    tal_mutex_lock(s_mutex);
    s_pending = (int)id;   /* 后到的覆盖先到的：不排队，只播最新一个 */
    tal_mutex_unlock(s_mutex);
}

void sound_fx_stop(void)
{
    sound_fx_play(SND_STOP);
}

/* 播报请求和普通音效分开排队：
 *   s_pending  只保留最后一个音效（原有行为：连按发射键不堆积）
 *   s_score_req 单独一格，不会被音效覆盖，也不覆盖音效
 * 这样「通关音 + 得分播报」可以先后都播到，而不是后者把前者顶掉。 */
void sound_fx_play_score(int score)
{
    if (s_mutex == NULL) {
        return;
    }
    tal_mutex_lock(s_mutex);
    s_score_req = score;
    tal_mutex_unlock(s_mutex);
}

void sound_fx_volume_step(int delta)
{
    if (s_mutex == NULL) {
        return;
    }

    tal_mutex_lock(s_mutex);

    int v = s_vol_lvl + delta;
    if (v < SND_VOL_LVL_MIN) {
        v = SND_VOL_LVL_MIN;
    }
    if (v > SND_VOL_LVL_MAX) {
        v = SND_VOL_LVL_MAX;
    }

    s_vol_lvl = v;
    s_vol_req++;    /* 档位没变（已经到顶/到底）也要记一次：要播边界提示音 */

    tal_mutex_unlock(s_mutex);
}

int sound_fx_volume_level(void)
{
    return s_vol_lvl;
}

/* ── AI 对话模式：挂起 / 恢复游戏音效 ───────────────────────────────
 *
 * 由 game_audio_arbiter 在暂停键切换模式时调用。
 * 不关 codec、不动功放：TTS 和游戏音效用的是同一路喇叭，
 * 物理切换反而会让 sdk 的 AO 通道进入半死状态（__tdd_audio_close
 * 只停 AI 输入侧，没停 AO）。这里只掐数据流。
 */
void sound_fx_suspend(void)
{
    if (s_mutex == NULL) {
        return;
    }

    tal_mutex_lock(s_mutex);
    s_enabled = 0;
    s_pending = SND_NONE;       /* 暂停瞬间待播的音效直接丢掉，别漏一声 */
    s_score_req = -1;           /* 结算播报同样丢：这会儿喇叭要留给 TTS */
    tal_mutex_unlock(s_mutex);

    if (s_ready && s_audio_hdl != NULL) {
        tdl_audio_play_stop(s_audio_hdl);
    }
    sound_pa_set(1);            /* 功放保持打开，TTS 马上要用 */
    PR_NOTICE("sound: suspended for DIALOG");
}

void sound_fx_resume(void)
{
    if (s_mutex == NULL) {
        return;
    }

    tal_mutex_lock(s_mutex);
    s_enabled = 1;
    s_pending = SND_NONE;
    s_score_req = -1;           /* 对话期间攒下的播报请求作废，别一恢复就念一句 */
    tal_mutex_unlock(s_mutex);

    sound_pa_set(1);            /* SDK 在 stop / 出错清理时会拉低此脚 */
    PR_NOTICE("sound: resumed for GAME");
}

int sound_fx_is_enabled(void)
{
    return (int)s_enabled;
}

/* ── 把 codec 交给 AI 栈 ───────────────────────────────────────────────
 *
 * ai_audio_input_init() 里会 tdl_audio_open(hdl, __audio_frame_put)。
 * __tdd_audio_open() 每次都要 tkl_ai_init + tkl_ai_start，而自检音阶段
 * 我们已经 open 过一次（mic_cb=NULL）。连续两次 init 没有 uninit 配对，
 * voice 链路会被重复初始化。
 *
 * SDK 的低功耗路径本来就是 close → open：__tdd_audio_close() 里
 * tkl_ai_stop + tkl_ai_uninit 只拆 AI 输入侧，AO 通道不动；随后
 * tdl_audio_open() 用同一份 cfg 重建。这里借用同一条路径，顺带把
 * mic_cb 从 NULL 换成 __audio_frame_put，正是我们要的效果。
 */
void sound_fx_release_for_ai(void)
{
    if (s_audio_hdl == NULL) {
        PR_WARN("sound: codec not open, skip AI handover");
        return;
    }

    OPERATE_RET rt = tdl_audio_close(s_audio_hdl);
    PR_NOTICE("sound: codec released for AI stack rt=%d", rt);
}

void sound_fx_ai_ready(void)
{
    if (s_audio_hdl == NULL) {
        return;
    }

    /* __tdd_audio_open 会重新配置 spk_gpio 并把功放拉回默认电平，
     * 这里显式打开，等 CS8302M 稳定后再把游戏音量档位写回去。 */
    sound_pa_set(1);
    tal_system_sleep(30);

    if (s_vol_applied < SND_VOL_LVL_MIN || s_vol_applied > SND_VOL_LVL_MAX) {
        s_vol_applied = s_vol_lvl;
    }
    tdl_audio_volume_set(s_audio_hdl, SND_VOL_LUT[s_vol_applied]);
    PR_NOTICE("sound: codec re-opened by AI, PA on, vol lvl=%d", s_vol_applied);
}

int sound_fx_status(void)
{
    if (s_ready) {
        /* 设备开着但通路不响：要么上电自检就没写进去，要么后面的音效写失败。
         * 这和「初始化失败」是两类问题，要分开报。 */
        if (!s_selftest || s_play_err > 0) {
            return 2;
        }
        return 1;
    }
    if (s_last_err != 0) {
        return -s_last_err;     /* 负数即错误码 */
    }
    return 0;                   /* 还在初始化 */
}
