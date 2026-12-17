/**
 * @file game_mode.h
 * @brief LED shooting game — public API.
 *
 * Game concept
 * ────────────
 * The LED strip is a vertical play field: top = LED_COUNT-1, bottom = LED 0.
 *
 * Falling bullets (R/G/Y) spawn at the top in a fixed repeating sequence,
 * making the game predictable and learnable.
 * Player presses P44/P45/P46 to fire a matching-coloured bullet from the bottom.
 *
 * Collision rules
 * ───────────────
 *   Same colour   → both bullets vanish (successful hit).
 *   Wrong colour  → both bullets vanish, life -1, error sound. No fission.
 *   3 consecutive hits → life +1, green breath light increases.
 *   6 consecutive hits → auto-fire purple laser that clears all falling bullets.
 *   Lives reach 8 → game victory: rainbow flows from the strip centre outward.
 */

#ifndef __GAME_MODE_H__
#define __GAME_MODE_H__

#include "tuya_cloud_types.h"

/**
 * @brief Bullet colour — also used as index into colour tables.
 * Keep COLOR_NONE = 0 so zero-initialised structs are inactive.
 *
 * COLOR_YELLOW 沿用原 COLOR_BLUE 的槽位（值 3）：
 * 硬件按键由「红绿蓝」换成「红绿黄」，逻辑层不用动，
 * 只把这一号的显示颜色改成 红+绿 混出的黄色即可。
 */
typedef enum {
    COLOR_NONE   = 0,
    COLOR_RED    = 1,
    COLOR_GREEN  = 2,
    COLOR_YELLOW = 3,  /* 原 COLOR_BLUE 槽位，改为黄色 */
    COLOR_PURPLE = 4,  /* laser projectile (purple) */
} BULLET_COLOR_E;

/**
 * @brief 初始化游戏模块（创建内部互斥量、复位状态）。
 *        在 tuya_app_main() 里、按键与灯带任务之前调用一次。
 */
void game_mode_init(void);

/**
 * @brief 查询当前是否有一局正在运行（1 = 运行中）。
 *        按键回调据此决定「开局」还是「发射子弹」。
 */
uint8_t game_mode_is_active(void);

/**
 * @brief Start the game: set the led_strip effect to LED_EFFECT_GAME and
 *        launch the game task.  No-op if already running.
 */
void game_mode_start(void);

/**
 * @brief Stop the game: terminate the task and clear the LED strip.
 *        The caller is responsible for restoring the desired led_strip effect.
 */
void game_mode_stop(void);

/**
 * @brief Fire a player bullet of the given colour from LED 0 upward.
 *        Thread-safe; called from P44/P45/P46 button callbacks.
 *        Ignored if the game is not running.
 */
void game_fire(BULLET_COLOR_E color);

/**
 * @brief 暂停 / 继续当前这一局（1 = 暂停，0 = 继续）。线程安全。
 *
 * 暂停期间：子弹不落、生命不扣、待机计时不累加，灯带整条呼吸显示暂停状态。
 * 没有在运行时调用无副作用。
 */
void game_mode_set_paused(uint8_t paused);

/** @brief 查询是否处于暂停中（1 = 暂停）。 */
uint8_t game_mode_is_paused(void);

/**
 * @brief 上一局的最终得分（一局结束才更新，过程中不对外暴露）。
 *
 * 计分口径：打对一个颜色 +1；紫色激光扫掉的、打错的都不计分。
 * 一局结束时会用中文语音播报这个分数，本接口供 MCP 状态查询复用。
 */
int game_mode_get_last_score(void);

#endif /* __GAME_MODE_H__ */
