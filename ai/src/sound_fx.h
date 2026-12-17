/**
 * @file sound_fx.h
 * @brief 异步音效播放：游戏逻辑只"点单"，音频由独立任务去播。
 *
 * 为什么要有这一层
 * ────────────────
 * ai_audio_play_data() / ai_audio_player_stop() 内部会走
 * playlist_stop → player_start → player_feed，这几个调用一旦碰到
 * 音频设备状态不对（codec 没注册、喇叭没上电），**会长时间阻塞**。
 *
 * 原来的代码是在 game_fire() 里、并且是在持有游戏锁的情况下直接调用它们的，
 * 结果就是：一按发射键，游戏任务拿不到锁 → 整条灯带停在那一帧不动。
 *
 * 现在改成：调用方（任何任务）只调 sound_fx_play()，它只写一个变量就返回，
 * 真正的音频调用全部在 sound_fx 自己的任务里做。音频再怎么卡，画面照跑。
 */

#ifndef __SOUND_FX_H__
#define __SOUND_FX_H__

#include "tuya_cloud_types.h"

/** 音效编号。0 = 无 / 停止。 */
typedef enum {
    SND_NONE = 0,
    SND_STOP,             /* 只停止当前正在播放的音效 */
    SND_READYGO,          /* 3-2-1 开始 */
    SND_KAISHI,           /* 通关 */
    SND_LASER,            /* 发射 */
    SND_XIAOCHU,          /* 消除 */
    SND_JINJI,            /* 9 连紫激光 */
    SND_CUOWU,            /* 打错颜色 */
    SND_CUOWUWENGWENG,    /* 底部被撞警告 */
    SND_JINGBAO,          /* 报警 */
    SND_SHIBAI,           /* 失败 */
} SND_ID_E;

/**
 * @brief 创建音效任务（内部完成 ai_audio_player_init）。
 *
 * 绝不阻塞调用方：音频初始化放在任务里做，init 失败就永久静音，
 * 游戏完全不受影响。
 */
void sound_fx_init(void);

/**
 * @brief 请求播放一个音效，立即返回（非阻塞、可在中断外的任意任务调用）。
 *
 * 同一时刻只保留最后一个请求：连续按发射键不会堆积播不完的音效。
 */
void sound_fx_play(SND_ID_E id);

/** @brief 请求停止当前音效，立即返回。 */
void sound_fx_stop(void);

/**
 * @brief 请求播报本轮最终得分，立即返回（不阻塞调用方）。
 *
 * 中文读法拼段播出：「本轮得分」+ 数字 + 「分」。
 *   0~9   零…九          10~19 十 + 个位
 *   20~99 二十…九十 + 个位（个位为 0 时不读）
 * 分工会话：与普通音效不互相覆盖 —— 该请求单独排队，音效任务先播完
 * 当前排队的音效，再播这条播报。分数超出 0~99 会被钳制。
 *
 * 每段素材都出自 game_sounds_score.c（8 kHz），内部重采样到 16 kHz。
 */
void sound_fx_play_score(int score);

/**
 * @brief 调一档音量（暂停态下由红色/黄色按键触发）。
 *
 * @param delta  +1 加大，-1 减小
 *
 * 档位 0~10，0 = 静音，默认 8。只改目标值并立刻返回，真正的
 * tdl_audio_volume_set() 和提示音都在音效任务里做，调用方不会被阻塞。
 * 已到最大/最小时档位不变，但依然会播一声「到底了」的提示音。
 */
void sound_fx_volume_step(int delta);

/** @brief 当前音量档位 0~10。 */
int sound_fx_volume_level(void);

/**
 * @brief 音频通路状态，用于无串口环境下的现场诊断。
 *
 * 这块板子的日志口（COM39/COM40）在这版 SDK 里收不到任何输出，音频出问题
 * 时没法看错误码。所以把状态透出来，由游戏用灯带颜色显示：
 *
 *   1   音频就绪，且数据能正常写进喇叭
 *   2   设备开着，但一块数据都写不进去（堵在播放侧，不是初始化问题）
 *   0   仍在初始化
 *  -N   初始化失败，N 就是底层返回的错误码
 */
int sound_fx_status(void);

/* ── AI 对话模式（仅 AI 版使用）────────────────────────────────────────
 * 暂停游戏进入语音对话时挂起游戏音效，退出对话时恢复。
 * 由 game_audio_arbiter 的钩子调用，普通课程版不需要用。
 */
void sound_fx_suspend(void);
void sound_fx_resume(void);
int  sound_fx_is_enabled(void);

/* ── AI 栈 codec 交接（仅 AI 版，由 ai_dialog_bridge 调用）──────────────
 * 游戏侧先 open 播自检音，AI 栈的 ai_audio_input_init() 还要再 open 一次
 * 才能拿到麦克风回调。两次 tkl_ai_init 之间没有 uninit 会重复初始化 voice
 * 链路，所以在两者之间先 close 一次，让 AI 栈那次成为干净的重新 open。
 */
void sound_fx_release_for_ai(void);  /* 交出 AI 输入侧，等 AI 栈重新 open */
void sound_fx_ai_ready(void);        /* AI 栈 open 完后恢复功放与游戏音量 */

#endif /* __SOUND_FX_H__ */
