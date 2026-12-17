/**
 * @file game_sounds.h
 * @brief Embedded WAV audio assets for game sound effects.
 */

#ifndef __GAME_SOUNDS_H__
#define __GAME_SOUNDS_H__

#include "tuya_cloud_types.h"

extern const uint8_t  g_sound_kaishi[];
extern const uint32_t g_sound_kaishi_len;

extern const uint8_t  g_sound_xiaochu[];
extern const uint32_t g_sound_xiaochu_len;

extern const uint8_t  g_sound_cuowu[];
extern const uint32_t g_sound_cuowu_len;

extern const uint8_t  g_sound_laser[];
extern const uint32_t g_sound_laser_len;

extern const uint8_t  g_sound_shibai[];
extern const uint32_t g_sound_shibai_len;

extern const uint8_t  g_sound_jinji[];
extern const uint32_t g_sound_jinji_len;

extern const uint8_t  g_sound_jingbao[];
extern const uint32_t g_sound_jingbao_len;

extern const uint8_t  g_sound_cuowuwengweng[];
extern const uint32_t g_sound_cuowuwengweng_len;

extern const uint8_t  g_sound_readygo[];
extern const uint32_t g_sound_readygo_len;

/* ── 本轮得分播报素材（8 kHz / 16 bit / 单声道）────────────────────────
 *
 * 不生成 0~99 全量语音（那要 2 MB 以上，AP 核装不下），而是拆成
 * 「前缀 + 十位 + 个位 + 单位」19 个片段，播放时按分数拼：
 *     37 → 三十 + 七　　15 → 十 + 五　　60 → 六十　　7 → 七
 * 拼段逻辑在 sound_fx.c 的 sound_do_report_score() 里。
 */
extern const uint8_t  g_score_pre[];    /* 「本轮得分」 */
extern const uint32_t g_score_pre_len;

extern const uint8_t  g_score_d0[];     /* 零 */
extern const uint32_t g_score_d0_len;
extern const uint8_t  g_score_d1[];     /* 一 */
extern const uint32_t g_score_d1_len;
extern const uint8_t  g_score_d2[];     /* 二 */
extern const uint32_t g_score_d2_len;
extern const uint8_t  g_score_d3[];     /* 三 */
extern const uint32_t g_score_d3_len;
extern const uint8_t  g_score_d4[];     /* 四 */
extern const uint32_t g_score_d4_len;
extern const uint8_t  g_score_d5[];     /* 五 */
extern const uint32_t g_score_d5_len;
extern const uint8_t  g_score_d6[];     /* 六 */
extern const uint32_t g_score_d6_len;
extern const uint8_t  g_score_d7[];     /* 七 */
extern const uint32_t g_score_d7_len;
extern const uint8_t  g_score_d8[];     /* 八 */
extern const uint32_t g_score_d8_len;
extern const uint8_t  g_score_d9[];     /* 九 */
extern const uint32_t g_score_d9_len;

extern const uint8_t  g_score_ten[];    /* 十（10~19 的十位） */
extern const uint32_t g_score_ten_len;

extern const uint8_t  g_score_t20[];    /* 二十 */
extern const uint32_t g_score_t20_len;
extern const uint8_t  g_score_t30[];    /* 三十 */
extern const uint32_t g_score_t30_len;
extern const uint8_t  g_score_t40[];    /* 四十 */
extern const uint32_t g_score_t40_len;
extern const uint8_t  g_score_t50[];    /* 五十 */
extern const uint32_t g_score_t50_len;
extern const uint8_t  g_score_t60[];    /* 六十 */
extern const uint32_t g_score_t60_len;
extern const uint8_t  g_score_t70[];    /* 七十 */
extern const uint32_t g_score_t70_len;
extern const uint8_t  g_score_t80[];    /* 八十 */
extern const uint32_t g_score_t80_len;
extern const uint8_t  g_score_t90[];    /* 九十 */
extern const uint32_t g_score_t90_len;

extern const uint8_t  g_score_unit[];   /* 「分」 */
extern const uint32_t g_score_unit_len;

#endif /* __GAME_SOUNDS_H__ */
