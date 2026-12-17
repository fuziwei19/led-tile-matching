/**
 * @file game_mode.c
 * @brief LED shooting game — task and logic implementation.
 *
 * Architecture
 * ────────────
 * A dedicated RTOS task (game_task) runs at LED_STEP_MS (30 ms) intervals.
 * When active, led_strip's LED_EFFECT_GAME case does nothing, so the game
 * task has exclusive use of the pixel hardware via led_strip_get_handle().
 *
 * State is protected by a mutex so button callbacks can safely call
 * game_fire() from any thread.
 *
 * LED layout
 * ──────────
 *   Index LED_COUNT-1 = top    (falling bullet spawn point)
 *   Index  0         = bottom (player bullet spawn point / life-light base)
 */

#include "game_mode.h"
#include "led_strip.h"
#include "led_config.h"
#include "led_effects.h"
#include "hw_event.h"
#include "game_sounds.h"
#include "sound_fx.h"
#include "game_rule_profile.h"

/* 每 tick 取一次规则快照：MCP 改的规则下一帧生效，也避免 30ms 循环里反复跨模块取指针 */
static game_rule_profile_t g_rule;

#include "tdl_pixel_color_manage.h"
#include "tal_thread.h"
#include "tal_mutex.h"
#include "tal_system.h"
#include "tal_log.h"

static void game_reset(void);

/* ── Tunables ───────────────────────────────────────────────────────────*/
#define GAME_MAX_FALLING      8    /* max simultaneous falling bullets        */
#define GAME_MAX_PLAYER       8    /* max player bullets in flight (4 laser + 4 normal) */
#define GAME_FALL_SPEED_BASE  3    /* ticks per step — 3×30ms=90ms/LED (~6.7s top→bottom) */
#define GAME_SPAWN_BASE      10    /* ticks between spawns after bullet clears (~300ms)    */
#define GAME_MAX_LIVES_INIT   3    /* starting life count                     */
#define GAME_MAX_LIVES        8    /* reaching 8 lives = game victory         */
#define GAME_OVER_FRAMES     40    /* ~1.2 s red-flash on game-over (×30 ms) */
#define GAME_IDLE_TIMEOUT  (30000 / LED_STEP_MS)  /* 1000 ticks ≈ 30 s */
#define GAME_SCENE_TICKS   (5000  / LED_STEP_MS)  /* 167 ticks ≈ 5 s  */
#define GAME_TASK_STACK    4096
#define GAME_TASK_PRIORITY THREAD_PRIO_4
#define GAME_TASK_NAME    "game_task"

/* Laser constants */
#define LASER_OFF          0   /* laser inactive                              */
#define LASER_TRAVEL       1   /* laser head moving toward first falling block */
#define LASER_SWEEP        2   /* sweeping forward, clearing all              */
#define LASER_TRAVEL_SPEED 2   /* LEDs per tick during travel                 */
#define LASER_SWEEP_SPEED  8   /* LEDs per tick during sweep (fast)           */
#define LASER_BEAM_LEN     3   /* trailing tail LEDs on the travel beam       */
#define LASER_COMBO_THRESH_3  3    /* consecutive hits for +1 life            */
#define LASER_COMBO_THRESH_9  9    /* consecutive hits to auto-fire laser     */
#define BREATH_FAST_PERIOD (LED_BREATHE_PERIOD / 3)  /* 20 ticks ≈ 0.6 s   */

/* 下落序列：4 组可切换，全部是固定序列（保证可学习），由 MCP 的
 * sequence_id 选择。0 = 课程版 1.0.0 原版教学序列。 */
#define GAME_SEQ_LEN 16
static const BULLET_COLOR_E s_fall_seqs[4][GAME_SEQ_LEN] = {
    /* 0 = 原版，教学标准序列 */
    { COLOR_RED, COLOR_GREEN, COLOR_RED, COLOR_RED,
      COLOR_YELLOW, COLOR_GREEN, COLOR_YELLOW, COLOR_RED,
      COLOR_GREEN, COLOR_GREEN, COLOR_RED, COLOR_YELLOW,
      COLOR_RED, COLOR_YELLOW, COLOR_GREEN, COLOR_RED },
    /* 1 = 演示，颜色成对，容易连击 */
    { COLOR_RED, COLOR_RED, COLOR_GREEN, COLOR_GREEN,
      COLOR_YELLOW, COLOR_YELLOW, COLOR_RED, COLOR_RED,
      COLOR_GREEN, COLOR_GREEN, COLOR_YELLOW, COLOR_YELLOW,
      COLOR_RED, COLOR_RED, COLOR_GREEN, COLOR_GREEN },
    /* 2 = 挑战，交错 */
    { COLOR_RED, COLOR_YELLOW, COLOR_GREEN, COLOR_RED,
      COLOR_YELLOW, COLOR_GREEN, COLOR_RED, COLOR_YELLOW,
      COLOR_GREEN, COLOR_RED, COLOR_YELLOW, COLOR_GREEN,
      COLOR_RED, COLOR_GREEN, COLOR_YELLOW, COLOR_RED },
    /* 3 = 随机感，实际仍是固定序列 */
    { COLOR_GREEN, COLOR_RED, COLOR_YELLOW, COLOR_YELLOW,
      COLOR_RED, COLOR_GREEN, COLOR_RED, COLOR_YELLOW,
      COLOR_GREEN, COLOR_YELLOW, COLOR_RED, COLOR_GREEN,
      COLOR_YELLOW, COLOR_RED, COLOR_GREEN, COLOR_YELLOW },
};

static BULLET_COLOR_E __fall_color(int seq_idx)
{
    uint8_t id = g_rule.sequence_id > 3 ? 0 : g_rule.sequence_id;
    return s_fall_seqs[id][seq_idx % GAME_SEQ_LEN];
}

/* ── Internal types ─────────────────────────────────────────────────────*/
typedef struct {
    bool           active;
    int            pos;           /* LED index 0..LED_COUNT-1    */
    int            prev_pos;      /* position at start of current tick (for swept collision) */
    BULLET_COLOR_E color;
    int            speed_ticks;   /* steps between moves         */
    int            tick_count;    /* ticks since last move       */
    bool           is_cannonball; /* high-speed fission bullet   */
    bool           warned;        /* triggered bottom-alert sound (per-bullet) */
} game_bullet_t;

typedef struct {
    game_bullet_t  falling[GAME_MAX_FALLING];
    game_bullet_t  player[GAME_MAX_PLAYER];
    int            consecutive_hits;
    int            laser_state;      /* LASER_OFF / LASER_TRAVEL / LASER_SWEEP          */
    int            laser_pos;        /* current laser head position (LED index)         */
    int            laser_spawn_counter; /* ticks until next purple bullet spawn */
    int            laser_bullets_fired; /* how many purple bullets spawned so far */
    int            seq_idx;          /* current index into s_fall_seq[] */
    int            level;
    int            spawn_ticks;
    int            spawn_counter;
    int            double_spawn;
    int            lives;         /* current life count; 0 = game over       */
    int            score;         /* 本轮得分：打对一个颜色 +1（过程中不显示） */
    uint32_t       breath_tick;   /* drives the life-light breathe animation */
    int            idle_ticks;         /* frames with no button input       */
    bool           exhibition_mode;    /* true when showing idle LED effects */
    int            exhibition_ticks;   /* frame counter within exhibition    */
    int            exhibition_effect_idx; /* index into s_exh_effects[]     */
    uint32_t       last_collision_ms;    /* timestamp of last HIT or MISS  */
    bool           paused;               /* 暂停中：冻结逻辑，只画暂停指示 */
    uint32_t       pause_tick;           /* 驱动暂停画面的呼吸动画        */
} game_state_t;

/* ── Module state ───────────────────────────────────────────────────────*/
static game_state_t  s_state;
static MUTEX_HANDLE  s_mutex        = NULL;
static THREAD_HANDLE s_task         = NULL;
static volatile bool s_game_running = false;

/* 上一局的最终得分。只在结束那一刻写一次，供语音播报和 MCP 状态查询用；
 * 游戏过程中不对外暴露，避免中途被读走当成「实时分数」显示出来。 */
static volatile int  s_last_score   = 0;


/* ── Colour → pixel ─────────────────────────────────────────────────────*/
static const PIXEL_COLOR_T s_bullet_colors[5] = {
    {.red = 0,                 .green = 0,                 .blue = 0                },  /* COLOR_NONE   */
    {.red = LED_MAX_BRIGHTNESS,.green = 0,                 .blue = 0                },  /* COLOR_RED    */
    {.red = 0,                 .green = LED_MAX_BRIGHTNESS,.blue = 0                },  /* COLOR_GREEN  */
    {.red = LED_MAX_BRIGHTNESS,.green = LED_MAX_BRIGHTNESS,.blue = 0                },  /* COLOR_YELLOW */
    {.red = LED_MAX_BRIGHTNESS,.green = 0,                 .blue = LED_MAX_BRIGHTNESS},  /* COLOR_PURPLE */
};

/* ── HSV → pixel (integer arithmetic, hue 0-359) ───────────────────────*/
static void hsv_to_pixel_local(uint32_t hue, PIXEL_COLOR_T *c)
{
    uint32_t region = hue / 60;
    uint32_t frac   = (hue % 60) * 1000 / 60;
    uint32_t q = 1000 - frac, t = frac;
    c->cold = 0; c->warm = 0;
    switch (region) {
        case 0: c->red = 1000; c->green = t;    c->blue = 0;    break;
        case 1: c->red = q;    c->green = 1000; c->blue = 0;    break;
        case 2: c->red = 0;    c->green = 1000; c->blue = t;    break;
        case 3: c->red = 0;    c->green = q;    c->blue = 1000; break;
        case 4: c->red = t;    c->green = 0;    c->blue = 1000; break;
        case 5: c->red = 1000; c->green = 0;    c->blue = q;    break;
        default:c->red = 0;    c->green = 0;    c->blue = 0;    break;
    }
    c->red   = (uint16_t)((uint32_t)c->red   * LED_MAX_BRIGHTNESS / 1000);
    c->green = (uint16_t)((uint32_t)c->green * LED_MAX_BRIGHTNESS / 1000);
    c->blue  = (uint16_t)((uint32_t)c->blue  * LED_MAX_BRIGHTNESS / 1000);
}

/* ── Spawn a normal falling bullet at the top of the strip ─────────────*/
static void spawn_one(void)
{
    for (int i = 0; i < GAME_MAX_FALLING; i++) {
        if (!s_state.falling[i].active) {
            int sp = (int)g_rule.fall_speed_ticks - s_state.level / 2;
            s_state.falling[i].active        = true;
            s_state.falling[i].pos           = LED_COUNT - 1;
            s_state.falling[i].prev_pos      = LED_COUNT - 1;
            s_state.falling[i].color         = __fall_color(s_state.seq_idx);
            s_state.seq_idx++;
            s_state.falling[i].speed_ticks   = sp < 1 ? 1 : sp;
            s_state.falling[i].tick_count    = 0;
            s_state.falling[i].is_cannonball = false;
            s_state.falling[i].warned        = false;
            break;
        }
    }
}

/* ── Level-up ───────────────────────────────────────────────────────────*/
static void level_up(void)
{
    s_state.level++;
    s_state.double_spawn = 1;
    int new_spawn = (int)((int)g_rule.spawn_interval_ticks * 8 / (10 + s_state.level));
    s_state.spawn_ticks = new_spawn < 5 ? 5 : new_spawn;
    PR_NOTICE("game: level up → %d  spawn_ticks=%d", s_state.level, s_state.spawn_ticks);
}

/* ── Laser advancement and collision ────────────────────────────────────
 * Spawn 4 purple projectiles at intervals to create trailing/tail effect.
 * Each purple bullet moves up and clears all falling bullets on contact.
 */
static void check_laser(void)
{
    if (s_state.laser_state == LASER_OFF) return;

    if (s_state.laser_state == LASER_TRAVEL) {
        /* Spawn purple bullets at intervals (every 3 ticks, spawn 1 for 4 total) */
        s_state.laser_spawn_counter++;
        if (s_state.laser_spawn_counter >= 3 && s_state.laser_bullets_fired < 4) {
            /* Find free slot and spawn purple bullet */
            for (int i = 0; i < GAME_MAX_PLAYER; i++) {
                if (!s_state.player[i].active) {
                    s_state.player[i].active        = true;
                    s_state.player[i].pos           = 0;
                    s_state.player[i].prev_pos      = 0;
                    s_state.player[i].color         = COLOR_PURPLE;
                    s_state.player[i].speed_ticks   = 1;
                    s_state.player[i].tick_count    = 0;
                    s_state.player[i].is_cannonball = false;
                    s_state.laser_bullets_fired++;
                    s_state.laser_spawn_counter = 0;
                    PR_DEBUG("game: laser spawn #%d", s_state.laser_bullets_fired);
                    break;
                }
            }
        }

        /* Purple projectiles handle their own collision in check_collisions() */
        /* Check if all 4 purple bullets have been spawned and all are consumed or reached top */
        if (s_state.laser_bullets_fired >= 4) {
            bool all_done = true;
            for (int p = 0; p < GAME_MAX_PLAYER; p++) {
                if (s_state.player[p].active && s_state.player[p].color == COLOR_PURPLE) {
                    all_done = false;
                    break;
                }
            }

            if (all_done) {
                /* All 4 purple bullets consumed — clear any remaining falling bullets */
                for (int i = 0; i < GAME_MAX_FALLING; i++) {
                    s_state.falling[i].active = false;
                }
                s_state.laser_state = LASER_OFF;
                s_state.laser_pos = 0;
                level_up();
                PR_NOTICE("game: laser sequence complete → level up");
            }
        }
    }
}

/* ── Per-tick game logic ────────────────────────────────────────────────*/
static void game_tick(void)
{
    /* 0. Snapshot positions for swept collision detection this tick */
    for (int i = 0; i < GAME_MAX_FALLING; i++) {
        s_state.falling[i].prev_pos = s_state.falling[i].pos;
    }
    for (int p = 0; p < GAME_MAX_PLAYER; p++) {
        s_state.player[p].prev_pos = s_state.player[p].pos;
    }

    /* 1. Spawn (continuous: spawn next when latest bullet has dropped 3–6 LEDs from top) */
    {
        int max_pos = -1;
        for (int i = 0; i < GAME_MAX_FALLING; i++) {
            if (s_state.falling[i].active && s_state.falling[i].pos > max_pos)
                max_pos = s_state.falling[i].pos;
        }
        /* gap cycles 3→4→5→6→3... using seq_idx for variety */
        int gap = 3 + (s_state.seq_idx % 4);
        if (max_pos < 0 || max_pos <= LED_COUNT - 1 - gap) {
            spawn_one();
        }
    }

    /* 2. Move falling bullets */
    for (int i = 0; i < GAME_MAX_FALLING; i++) {
        if (!s_state.falling[i].active) continue;
        s_state.falling[i].tick_count++;
        if (s_state.falling[i].tick_count >= s_state.falling[i].speed_ticks) {
            s_state.falling[i].tick_count = 0;
            s_state.falling[i].pos--;
            if (s_state.falling[i].pos < 0) {
                s_state.falling[i].active = false;
            }
        }
    }

    /* 3. Move player bullets upward */
    for (int p = 0; p < GAME_MAX_PLAYER; p++) {
        if (!s_state.player[p].active) continue;

        int steps;
        if (s_state.player[p].color == COLOR_PURPLE) {
            /* Purple laser accelerates: 2 LEDs/tick → up to 8 LEDs/tick */
            s_state.player[p].tick_count++;
            steps = 2 + s_state.player[p].tick_count / 3;
            if (steps > 8) steps = 8;
        } else {
            steps = 1;
        }

        s_state.player[p].pos += steps;
        if (s_state.player[p].pos >= LED_COUNT) {
            s_state.player[p].active = false;
        }
    }

    /* 4. Advance laser (travel or sweep) */
    check_laser();

    /* 5. Collision detection */

    /* Phase A: Purple lasers clear all falling bullets in swept range,
     * and also clear any non-purple player bullets overtaken by the laser. */
    for (int p = 0; p < GAME_MAX_PLAYER; p++) {
        if (!s_state.player[p].active || s_state.player[p].color != COLOR_PURPLE) continue;
        int lo = s_state.player[p].prev_pos;
        int hi = s_state.player[p].pos;
        for (int f = 0; f < GAME_MAX_FALLING; f++) {
            if (s_state.falling[f].active &&
                s_state.falling[f].pos >= lo && s_state.falling[f].pos <= hi) {
                s_state.falling[f].active = false;
                PR_NOTICE("game: laser clears falling pos %d", s_state.falling[f].pos);
            }
        }
        /* Clear non-purple player bullets that the laser has overtaken */
        for (int q = 0; q < GAME_MAX_PLAYER; q++) {
            if (q == p || !s_state.player[q].active ||
                s_state.player[q].color == COLOR_PURPLE) continue;
            if (s_state.player[q].pos >= lo && s_state.player[q].pos <= hi) {
                s_state.player[q].active = false;
                PR_NOTICE("game: laser overtakes player bullet at pos %d",
                          s_state.player[q].pos);
            }
        }
    }

    /* Phase B: Normal player bullets collide with falling bullets */
    int frame_sound = 0; /* 0=none  1=hit  2=laser-combo  3=miss  (higher wins) */

    for (int p = 0; p < GAME_MAX_PLAYER; p++) {
        if (!s_state.player[p].active || s_state.player[p].color == COLOR_PURPLE) continue;

        int same_f = -1, diff_f = -1;
        for (int f = 0; f < GAME_MAX_FALLING; f++) {
            if (!s_state.falling[f].active) continue;
            bool pos_match = (s_state.falling[f].pos == s_state.player[p].pos);
            bool crossed   = (s_state.player[p].prev_pos <  s_state.falling[f].prev_pos &&
                              s_state.player[p].pos      >= s_state.falling[f].pos);
            if (!pos_match && !crossed) continue;
            if (s_state.falling[f].color == s_state.player[p].color) {
                same_f = f;
                break;
            }
            if (diff_f < 0) diff_f = f;
        }

        int chosen = (same_f >= 0) ? same_f : diff_f;
        if (chosen < 0) continue;

        if (s_state.falling[chosen].color == s_state.player[p].color) {
            /* Same color: successful hit */
            s_state.falling[chosen].active = false;
            s_state.player[p].active = false;
            s_state.consecutive_hits++;
            s_state.score++;      /* 计分口径：只有「打对颜色」算一分；
                                   * 紫色激光扫掉的、打错扣命都不计分 */
            if (frame_sound < 1) frame_sound = 1;
            PR_NOTICE("game: HIT color=%d pos=%d combo=%d lives=%d score=%d",
                      s_state.player[p].color, s_state.falling[chosen].pos,
                      s_state.consecutive_hits, s_state.lives, s_state.score);
            s_state.idle_ticks        = 0;
            s_state.last_collision_ms = (uint32_t)tal_system_get_millisecond();

            /* 3 consecutive hits: +1 life */
            if (s_state.consecutive_hits == (int)g_rule.combo_life_gain) {
                if (s_state.lives < (int)g_rule.lives_win) {
                    s_state.lives++;
                    PR_NOTICE("game: combo +1 life → %d", s_state.lives);
                }
            }

            /* combo laser threshold: auto-fire purple laser */
            if (s_state.consecutive_hits >= (int)g_rule.combo_laser) {
                if (s_state.laser_state == LASER_OFF) {
                    s_state.laser_state         = LASER_TRAVEL;
                    s_state.laser_pos           = 0;
                    s_state.laser_spawn_counter = 0;
                    s_state.laser_bullets_fired = 0;
                    s_state.consecutive_hits    = 0;
                    if (frame_sound < 2) frame_sound = 2;
                    PR_NOTICE("game: 9-combo auto laser!");
                }
            }
        } else {
            /* Wrong color: player bullet disappears, falling bullet keeps going */
            s_state.player[p].active = false;
            s_state.consecutive_hits = 0;
            s_state.lives--;
            if (frame_sound < 3) frame_sound = 3;
            PR_NOTICE("game: MISS player=%d falling=%d lives → %d",
                      s_state.player[p].color, s_state.falling[chosen].color, s_state.lives);
            s_state.idle_ticks        = 0;
            s_state.last_collision_ms = (uint32_t)tal_system_get_millisecond();
        }
    }

    /* Play the single highest-priority sound for this frame */
    if (frame_sound == 3) {
        sound_fx_play(SND_CUOWUWENGWENG);
    } else if (frame_sound == 2) {
        sound_fx_play(SND_JINJI);
    } else if (frame_sound == 1) {
        sound_fx_play(SND_XIAOCHU);
    }
}

/* ── Render ─────────────────────────────────────────────────────────────*/
static void game_render(PIXEL_HANDLE_T hdl)
{
    PIXEL_COLOR_T black = {0};
    tdl_pixel_set_single_color_all(hdl, &black);

    /* Player bullets (rendered first, lower priority) */
    for (int i = 0; i < GAME_MAX_PLAYER; i++) {
        if (!s_state.player[i].active) continue;
        PIXEL_COLOR_T c = s_bullet_colors[s_state.player[i].color];
        tdl_pixel_set_single_color(hdl, (uint32_t)s_state.player[i].pos, 1, &c);
    }

    /* Falling bullets (rendered last, higher priority — never obscured by player bullets) */
    for (int i = 0; i < GAME_MAX_FALLING; i++) {
        if (!s_state.falling[i].active) continue;
        PIXEL_COLOR_T c = s_bullet_colors[s_state.falling[i].color];
        tdl_pixel_set_single_color(hdl, (uint32_t)s_state.falling[i].pos, 1, &c);
    }

    /* Life breath lights — always green */
    {
        uint32_t period = (uint32_t)LED_BREATHE_PERIOD;
        uint32_t phase  = s_state.breath_tick % period;
        uint32_t bri    = (phase < period / 2)
                          ? (phase * LED_MAX_BRIGHTNESS / (period / 2))
                          : ((period - phase) * LED_MAX_BRIGHTNESS / (period / 2));
        PIXEL_COLOR_T lc = {.red = 0, .green = (uint16_t)bri, .blue = 0};
        int n = s_state.lives < LED_COUNT ? s_state.lives : LED_COUNT;
        for (int i = 0; i < n; i++) {
            bool has_bullet = false;
            for (int f = 0; f < GAME_MAX_FALLING; f++) {
                if (s_state.falling[f].active && s_state.falling[f].pos == i) {
                    has_bullet = true;
                    break;
                }
            }
            if (!has_bullet) {
                for (int p = 0; p < GAME_MAX_PLAYER; p++) {
                    if (s_state.player[p].active && s_state.player[p].pos == i) {
                        has_bullet = true;
                        break;
                    }
                }
            }
            if (!has_bullet) {
                tdl_pixel_set_single_color(hdl, (uint32_t)i, 1, &lc);
            }
        }
        s_state.breath_tick++;
    }

    /* Laser rendered as purple projectiles (part of player[] array) */

    tdl_pixel_dev_refresh(hdl);
}

/* ── End-game animation: red flash ~2 s then clear ──────────────────────*/
static void play_game_over(PIXEL_HANDLE_T hdl)
{
    PIXEL_COLOR_T red   = {.red = LED_MAX_BRIGHTNESS, .green = 0, .blue = 0};
    PIXEL_COLOR_T black = {0};
    for (int f = 0; f < GAME_OVER_FRAMES; f++) {
        PIXEL_COLOR_T *c = ((f % 4) < 2) ? &red : &black;
        tdl_pixel_set_single_color_all(hdl, c);
        tdl_pixel_dev_refresh(hdl);
        tal_system_sleep(LED_STEP_MS);
    }
    tdl_pixel_set_single_color_all(hdl, &black);
    tdl_pixel_dev_refresh(hdl);
}

/* ── Victory animation: rainbow flowing from strip centre to both sides ─*/
#define VICTORY_CENTER  (LED_COUNT / 2)      /* 96 灯 → 48（原来写死 74 是按 150 灯） */
#define VICTORY_RADIUS  (LED_COUNT / 2)      /* 半条灯带的长度，原来写死 76 */
#define VICTORY_FRAMES  200  /* 200 × 30ms ≈ 6s */

static void play_victory(PIXEL_HANDLE_T hdl)
{
    sound_fx_play(SND_KAISHI);

    for (int f = 0; f < VICTORY_FRAMES; f++) {
        uint32_t hue_offset = (uint32_t)(f * 6) % 360;

        PIXEL_COLOR_T black = {0};
        tdl_pixel_set_single_color_all(hdl, &black);

        /* First 50 frames: expand from center; afterwards: full strip lit */
        int max_dist = (f < 50) ? (f * VICTORY_RADIUS / 50 + 1) : VICTORY_RADIUS;

        for (int d = 0; d < max_dist; d++) {
            uint32_t hue = (hue_offset + (uint32_t)d * 360 / VICTORY_RADIUS) % 360;
            PIXEL_COLOR_T c = {0};
            hsv_to_pixel_local(hue, &c);

            int r = VICTORY_CENTER + d;
            int l = VICTORY_CENTER - d;
            if (r < LED_COUNT)
                tdl_pixel_set_single_color(hdl, (uint32_t)r, 1, &c);
            if (l >= 0 && l != r)
                tdl_pixel_set_single_color(hdl, (uint32_t)l, 1, &c);
        }

        tdl_pixel_dev_refresh(hdl);
        tal_system_sleep(LED_STEP_MS);
    }
}

/* ── Exhibition mode: cycle LED effects while game is idle ──────────────*/
static const LED_EFFECT_E s_exh_effects[] = {
    LED_EFFECT_WHITE_METEOR, LED_EFFECT_RUNNING,
    LED_EFFECT_RAINBOW, LED_EFFECT_GRADIENT,
};
#define EXH_EFFECT_COUNT ((int)(sizeof(s_exh_effects)/sizeof(s_exh_effects[0])))

static void run_exhibition_frame(PIXEL_HANDLE_T hdl, game_state_t *st)
{
    if (st->exhibition_ticks > 0 &&
        (st->exhibition_ticks % GAME_SCENE_TICKS) == 0) {
        st->exhibition_effect_idx =
            (st->exhibition_effect_idx + 1) % EXH_EFFECT_COUNT;
    }
    uint32_t local_step = (uint32_t)(st->exhibition_ticks % GAME_SCENE_TICKS);
    switch (s_exh_effects[st->exhibition_effect_idx]) {
        case LED_EFFECT_WHITE_METEOR: effect_white_meteor(hdl, local_step); break;
        case LED_EFFECT_RUNNING:  effect_running(hdl, local_step);  break;
        case LED_EFFECT_RAINBOW:  effect_rainbow(hdl, local_step);  break;
        case LED_EFFECT_GRADIENT: effect_gradient(hdl, local_step); break;
        default: break;
    }
    tdl_pixel_dev_refresh(hdl);
    st->exhibition_ticks++;
}

/* ── Pause indicator ────────────────────────────────────────────────────
 *
 * 整条灯带一起呼吸，和游戏画面（单颗 R/G/Y 点在跑）区别明显，一眼就知道停了。
 *
 * 颜色顺便兼作音频诊断 —— 这块板子串口收不到日志，音频修没修好只能靠眼睛看：
 *   🔵 蓝色呼吸  = 音频就绪，数据写得进喇叭
 *   🟡 黄色呼吸  = 设备开着，但数据写不进去（堵在播放侧）
 *   ⚪ 白色呼吸  = 音频还在初始化
 *   🔴 红色快闪  = 音频初始化失败
 */
#define PAUSE_BREATH_PERIOD   40   /* 40 × 30 ms ≈ 1.2 s */

static void game_render_pause(PIXEL_HANDLE_T hdl)
{
    PIXEL_COLOR_T c = {0};
    int status = sound_fx_status();

    if (status < 0) {
        /* 失败：红色快闪，亮 4 帧灭 4 帧 */
        uint32_t ph = s_state.pause_tick & 7u;
        uint16_t bri = (ph < 4u) ? LED_MAX_BRIGHTNESS : 0;
        c.red = bri;
    } else {
        /* 就绪=蓝，播放堵住=黄，初始化中=白，都做平滑呼吸 */
        uint32_t half = PAUSE_BREATH_PERIOD / 2;
        uint32_t t    = s_state.pause_tick % PAUSE_BREATH_PERIOD;
        uint32_t ramp = (t < half) ? t : (PAUSE_BREATH_PERIOD - t);
        uint16_t bri  = (uint16_t)(8 + ramp * 32 / half);   /* 8..40 */

        if (status == 1) {
            c.blue = bri;                       /* 音频就绪、数据写得进去 */
        } else if (status == 2) {
            c.red = bri; c.green = bri;         /* 黄：设备开着但写不进去 */
        } else {
            c.red = bri; c.green = bri; c.blue = bri;   /* 初始化中 */
        }
    }

    tdl_pixel_set_single_color_all(hdl, &c);
    tdl_pixel_dev_refresh(hdl);
    s_state.pause_tick++;
}

/* ── Game task ──────────────────────────────────────────────────────────*/
static void game_task(void *arg)
{
    PIXEL_HANDLE_T hdl = led_strip_get_handle();
    PR_NOTICE("game_task: started (level %d, lives %d)", s_state.level, s_state.lives);

    while (s_game_running) {
        /* 规则快照：对话改的参数下一帧生效 */
        g_rule = *game_rule_profile_get();

        tal_mutex_lock(s_mutex);

        /* 暂停：冻结一切状态（子弹不落、生命不扣、idle 不累加），只画暂停指示。
         * 放在胜负判定之前 —— 暂停期间不该有任何状态变化。 */
        if (s_state.paused) {
            game_render_pause(hdl);
            tal_mutex_unlock(s_mutex);
            tal_system_sleep(LED_STEP_MS);
            continue;
        }

        /* Victory detection: lives reached win threshold */
        if (s_state.lives >= (int)g_rule.lives_win) {
            int final_score = s_state.score;
            tal_mutex_unlock(s_mutex);
            s_last_score = final_score;
            /* 通关音由 play_victory() 里的 SND_KAISHI 负责，播完紧接着报分 */
            sound_fx_play_score(final_score);
            play_victory(hdl);
            hw_event_publish(HW_EVT_GAME_OVER, NULL);
            s_game_running = false;
            PR_NOTICE("game_task: game victory! score=%d", final_score);
            break;
        }

        /* Game-over detection */
        if (s_state.lives <= 0) {
            int final_score = s_state.score;
            tal_mutex_unlock(s_mutex);
            s_last_score = final_score;
            /* 1.2.0 起：这里不再播「哈哈你失败了」（SND_SHIBAI），改成播报
             * 本轮最终得分，课堂结束语更具体、也更有正反馈。 */
            sound_fx_play_score(final_score);
            play_game_over(hdl);
            hw_event_publish(HW_EVT_GAME_OVER, NULL);
            s_game_running = false;
            PR_NOTICE("game_task: game over, score=%d", final_score);
            break;
        }

        /* Exhibition mode: increment idle counter, or run exhibition frame */
        if (!s_state.exhibition_mode) {
            s_state.idle_ticks++;
            if (s_state.idle_ticks >= ((uint32_t)g_rule.idle_timeout_ms / LED_STEP_MS)) {
                s_state.exhibition_mode       = true;
                s_state.exhibition_ticks      = 0;
                s_state.exhibition_effect_idx = 0;
                PR_NOTICE("game: idle timeout → exhibition mode");
            }
        }

        if (s_state.exhibition_mode) {
            run_exhibition_frame(hdl, &s_state);
        } else {
            game_tick();
            game_render(hdl);
        }

        tal_mutex_unlock(s_mutex);
        tal_system_sleep(LED_STEP_MS);
    }

    /* Normal stop (via game_mode_stop) */
    PIXEL_COLOR_T black = {.red = 0, .green = 0, .blue = 0, .cold = 0, .warm = 0};
    tdl_pixel_set_single_color_all(hdl, &black);
    tdl_pixel_dev_refresh(hdl);
    PR_NOTICE("game_task: stopped");

    /* 一局打完（通关/失败）后把灯带交还给待机动画，避免整条黑着等下一次按键 */
    led_strip_set_effect(LED_EFFECT_WHITE_METEOR);
}

/* ── Internal: reset all game state for a new round ─────────────────────*/
static void game_reset(void)
{
    /* game_task 尚未运行时，g_rule 仍是零初始化的静态变量。复位前必须主动
     * 同步规则，否则首次开局会把 lives 清成 0，任务启动后立即判负退出，
     * 表现为第一次按键无效、第二次按键才能开始。 */
    g_rule = *game_rule_profile_get();

    /* 1.1.10 兜底：即使规则表因任何原因（初始化顺序被改、MCP 写入异常）
     * 还是全零，也绝不允许把 lives_init 带进开局 —— lives=0 会让
     * game_task 第一帧就走「判负」分支并退出，用户看到的就是「按一次没反应」。
     * 这里直接回退 normal 预设（= 课程版 1.0.0 默认参数）。 */
    if (g_rule.lives_init == 0 || g_rule.lives_win == 0 ||
        g_rule.spawn_interval_ticks == 0 || g_rule.fall_speed_ticks == 0) {
        game_rule_profile_apply_preset("normal");
        g_rule = *game_rule_profile_get();
        PR_WARN("game: rule profile empty -> fallback to normal preset");
    }

    for (int i = 0; i < GAME_MAX_FALLING; i++) {
        s_state.falling[i].active = false;
        s_state.falling[i].warned = false;
    }
    for (int i = 0; i < GAME_MAX_PLAYER;  i++) s_state.player[i].active  = false;
    s_state.consecutive_hits      = 0;
    s_state.laser_state           = LASER_OFF;
    s_state.laser_pos             = 0;
    s_state.laser_spawn_counter   = 0;
    s_state.laser_bullets_fired   = 0;
    s_state.seq_idx               = 0;
    s_state.level                 = 0;
    s_state.spawn_ticks           = (int)g_rule.spawn_interval_ticks;
    s_state.spawn_counter         = (int)g_rule.spawn_interval_ticks;
    s_state.double_spawn          = 0;
    s_state.lives                 = (int)g_rule.lives_init;
    s_state.score                 = 0;
    s_state.breath_tick           = 0;
    s_state.idle_ticks            = 0;
    s_state.exhibition_mode       = false;
    s_state.exhibition_ticks      = 0;
    s_state.exhibition_effect_idx = 0;
    s_state.last_collision_ms     = 0;
    s_state.paused                = false;
    s_state.pause_tick            = 0;
}

/* ── Public API ─────────────────────────────────────────────────────────*/

void game_mode_init(void)
{
    game_rule_profile_init();   /* 必须早于 game_reset()，否则第一帧规则全 0 */
    if (s_mutex == NULL) {
        tal_mutex_create_init(&s_mutex);
    }
    game_reset();
    PR_NOTICE("game_mode_init: ready (LED_COUNT=%d)", LED_COUNT);
}

uint8_t game_mode_is_active(void)
{
    return s_game_running ? 1 : 0;
}

/* ── 暂停 / 继续 ────────────────────────────────────────────────────────
 * 暂停只冻结逻辑帧，不改渲染权：灯带仍然是 LED_EFFECT_GAME，由 game_task
 * 画暂停指示，所以恢复时下一帧就会重画真实场面，不需要重建任何状态。
 */
void game_mode_set_paused(uint8_t paused)
{
    if (!s_game_running) return;

    tal_mutex_lock(s_mutex);
    bool target = paused ? true : false;
    if (s_state.paused != target) {
        s_state.paused     = target;
        s_state.pause_tick = 0;
    }
    tal_mutex_unlock(s_mutex);
}

uint8_t game_mode_is_paused(void)
{
    return s_state.paused ? 1 : 0;
}

int game_mode_get_last_score(void)
{
    return s_last_score;
}

void game_mode_start(void)
{
    if (s_game_running) return;

    game_reset();

    if (s_mutex == NULL) {
        tal_mutex_create_init(&s_mutex);
    }

    s_game_running = true;

    /* Start game task FIRST — it renders life lights immediately */
    THREAD_CFG_T cfg = {
        .stackDepth = GAME_TASK_STACK,
        .priority   = GAME_TASK_PRIORITY,
        .thrdname   = GAME_TASK_NAME,
    };
    OPERATE_RET rt = tal_thread_create_and_start(&s_task, NULL, NULL,
                                                  game_task, NULL, &cfg);
    if (rt != OPRT_OK) {
        PR_ERR("game_mode_start: thread create failed rt=%d", rt);
        s_game_running = false;
        return;
    }

    /* 1.1.10 诊断：一次开局到底带了什么参数。「按一次键没反应」如果再次出现，
     * 这行日志（lives 是否为 0）就能立刻分清是规则问题还是按键问题。 */
    PR_NOTICE("game_mode_start: lives=%d win=%d spawn=%d fall=%d",
              s_state.lives, (int)g_rule.lives_win,
              (int)g_rule.spawn_interval_ticks, (int)g_rule.fall_speed_ticks);

    /* Play start sound after task is already running (task renders in parallel) */
    sound_fx_play(SND_READYGO);
}

void game_mode_stop(void)
{
    s_game_running = false;
}

void game_fire(BULLET_COLOR_E color)
{
    if (!s_game_running || s_state.paused) return;

    static uint32_t s_last_fire_sound_ms = 0;
    int want_sound = 0;

    tal_mutex_lock(s_mutex);

    s_state.idle_ticks      = 0;
    s_state.exhibition_mode = false;

    if (s_state.laser_state == LASER_OFF) {
        for (int i = 0; i < GAME_MAX_PLAYER; i++) {
            if (!s_state.player[i].active) {
                s_state.player[i].active        = true;
                s_state.player[i].pos           = 0;
                s_state.player[i].prev_pos      = 0;
                s_state.player[i].color         = color;
                s_state.player[i].speed_ticks   = 1;
                s_state.player[i].tick_count    = 0;
                s_state.player[i].is_cannonball = false;

                uint32_t now_ms = (uint32_t)tal_system_get_millisecond();
                if (now_ms - s_last_fire_sound_ms >= 200 &&
                    now_ms - s_state.last_collision_ms >= 300) {
                    s_last_fire_sound_ms = now_ms;
                    want_sound = 1;
                }
                break;
            }
        }
    }

    tal_mutex_unlock(s_mutex);

    /* 音效一定要在解锁之后再请求：音频子系统再怎么卡，都不会卡住渲染线程 */
    if (want_sound) {
        sound_fx_play(SND_LASER);
    }
}
