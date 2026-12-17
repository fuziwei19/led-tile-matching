/**
 * @file game_audio_arbiter.h
 * @brief 灯带消消乐 AI 版：游戏音效 / 语音对话 的音频分时仲裁
 *
 * 设计前提（2026-11-13 定案，讲师样机 1 台）
 * ─────────────────────────────────────────
 * 游戏音效（sound_fx.c 的 tdl_audio_play）和 AI 的 ASR/TTS
 * （consumer_speaker.c）本来就是同一个 AUDIO_CODEC_NAME 节点，
 * 播放通道是共用的，不需要物理切换 codec。
 *
 * 真正会打架的是「麦克风上行」：游戏运行时如果 AI 侧仍在采集，
 * 游戏音效会被当成语音上传；对话时如果游戏仍在播音效，
 * 又会把 TTS 冲掉。所以仲裁的是「数据流门控」而不是「设备开关」。
 *
 *   游戏运行态  : 音效可用；AI 麦克风上行关闭（ai_audio_input_stop）
 *   暂停对话态  : 音效静默；AI 麦克风上行 + TTS 开启（ai_audio_input_start）
 *
 * 不调用 tdl_audio_close / ai_audio_input_deinit：SDK 的
 * __tdd_audio_close 只停 AI 输入侧，没停 AO 输出侧，反复 close/open
 * 反而容易把播放通道搞成半死状态。这里只切 enable 标志和 record_task。
 */

#ifndef __GAME_AUDIO_ARBITER_H__
#define __GAME_AUDIO_ARBITER_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    APP_AUDIO_MODE_GAME   = 0,  /* 游戏中：音效开、麦克风关 */
    APP_AUDIO_MODE_DIALOG = 1,  /* 暂停对话：音效关、麦克风开 */
} APP_AUDIO_MODE_E;

/**
 * 仲裁层不直接依赖 SDK 的 ai_audio_* 头文件，由接入方注入钩子。
 * 这样本模块可以单独做语法检查，也方便在离线工程里做空实现。
 * 任何一个钩子都可以为 NULL（跳过该动作）。
 */
typedef struct {
    void (*game_audio_suspend)(void);   /* 停游戏音效、丢弃待播请求 */
    void (*game_audio_resume)(void);    /* 恢复游戏音效             */
    void (*ai_input_start)(void);       /* ai_audio_input_start()    */
    void (*ai_input_stop)(void);        /* ai_audio_input_stop()     */
    void (*ai_player_stop)(void);       /* ai_audio_player_stop(ALL) */
    void (*on_mode_changed)(APP_AUDIO_MODE_E mode);
} APP_AUDIO_ARBITER_HOOKS_T;

OPERATE_RET app_audio_arbiter_init(const APP_AUDIO_ARBITER_HOOKS_T *hooks);

/** 切换模式；重复设置同一模式是幂等的，不会重复触发钩子。 */
OPERATE_RET app_audio_arbiter_set_mode(APP_AUDIO_MODE_E mode);

APP_AUDIO_MODE_E app_audio_arbiter_get_mode(void);
BOOL_T           app_audio_arbiter_is_dialog(void);

/** 给 sound_fx / 按键扫描用的快速查询（无锁读，单字节原子） */
BOOL_T app_audio_arbiter_game_sfx_allowed(void);

#ifdef __cplusplus
}
#endif
#endif /* __GAME_AUDIO_ARBITER_H__ */
