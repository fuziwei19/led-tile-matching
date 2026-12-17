/**
 * @file game_rule_profile.c
 * @brief 灯带消消乐运行时规则表实现
 *
 * 默认值逐项对齐 v1.0.0 基线的 game_mode.c：
 *   GAME_FALL_SPEED_BASE=3 / GAME_SPAWN_BASE=10 / GAME_MAX_LIVES_INIT=3
 *   GAME_MAX_LIVES=8 / LASER_COMBO_THRESH_3=3 / LASER_COMBO_THRESH_9=9
 *   GAME_MAX_BRIGHTNESS=50 / GAME_IDLE_TIMEOUT=30000ms
 * 也就是说：接入本模块后若不发任何对话指令，玩法与 1.0.0 逐帧一致。
 */

#include "game_rule_profile.h"

#include <string.h>

/* ── 规则描述表 ────────────────────────────────────────────────────────
 * min/max 不是装饰：大模型会传离谱的值（"速度调到 999"），
 * 在这里钳制，避免把游戏任务算到卡死或灯带过流。
 * ────────────────────────────────────────────────────────────────────── */
static const game_rule_desc_t s_rule_desc[GAME_RULE_COUNT] = {
    [GAME_RULE_FALL_SPEED]        = { "fall_speed_ticks",     1,   12,  "下落速度间隔tick，越小敌人下落越快" },
    [GAME_RULE_SPAWN_INTERVAL]    = { "spawn_interval_ticks", 2,   60,  "敌人生成间隔tick，越小敌人越密"     },
    [GAME_RULE_LIVES_INIT]        = { "lives_init",           1,    7,  "开局生命数"                         },
    [GAME_RULE_LIVES_WIN]         = { "lives_win",            2,   12,  "达到多少生命通关"                   },
    [GAME_RULE_COMBO_LIFE_GAIN]   = { "combo_life_gain",      2,   10,  "连续命中多少次奖励一条命"           },
    [GAME_RULE_COMBO_LASER]       = { "combo_laser",          2,   20,  "连续命中多少次自动放激光"           },
    [GAME_RULE_SEQUENCE_ID]       = { "sequence_id",          0,    3,  "下落颜色序列编号0-3"                },
    [GAME_RULE_IDLE_TIMEOUT_MS]   = { "idle_timeout_ms",   5000, 120000, "无操作待机超时毫秒"               },
};

/* 预设：一次改一整组，比逐条 set 更适合一句话指令 */
typedef struct {
    const char          *name;
    game_rule_profile_t  profile;
} game_rule_preset_t;

static const game_rule_preset_t s_presets[] = {
    { "easy",   { 4, 14, 4,  6, 3,  9, 0, 30000 } },  /* 慢 / 稀 / 4 命开局 */
    { "normal", { 3, 10, 3,  8, 3,  9, 0, 30000 } },  /* 默认参数          */
    { "hard",   { 2,  6, 2, 10, 4, 12, 2, 20000 } },  /* 快 / 密 / 2 命开局 */
    { "demo",   { 3,  8, 3,  6, 2,  6, 1, 10000 } },  /* 密 / 6 连击放激光 */
};
#define GAME_RULE_PRESET_COUNT  (sizeof(s_presets) / sizeof(s_presets[0]))

static game_rule_profile_t s_profile;
static const char         *s_active_preset = "normal";

/* ── 内部工具 ──────────────────────────────────────────────────────────── */
static int __clamp(int v, int lo, int hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static uint8_t *__slot(GAME_RULE_KEY_E key)
{
    switch (key) {
    case GAME_RULE_FALL_SPEED:      return &s_profile.fall_speed_ticks;
    case GAME_RULE_SPAWN_INTERVAL:  return &s_profile.spawn_interval_ticks;
    case GAME_RULE_LIVES_INIT:      return &s_profile.lives_init;
    case GAME_RULE_LIVES_WIN:       return &s_profile.lives_win;
    case GAME_RULE_COMBO_LIFE_GAIN: return &s_profile.combo_life_gain;
    case GAME_RULE_COMBO_LASER:     return &s_profile.combo_laser;
    case GAME_RULE_SEQUENCE_ID:     return &s_profile.sequence_id;
    default:                        return NULL;
    }
}

void game_rule_profile_init(void)
{
    /* 不硬编码一份默认值，直接复用 normal 预设，保证「接入即等价 1.0.0」 */
    s_profile       = s_presets[1].profile;
    s_active_preset = s_presets[1].name;
}

const game_rule_desc_t *game_rule_profile_desc(GAME_RULE_KEY_E key)
{
    if ((int)key >= (int)GAME_RULE_COUNT) {
        return NULL;
    }
    return &s_rule_desc[key];
}

OPERATE_RET game_rule_profile_set(const char *key, int value, int *applied)
{
    int i = 0;
    int v = 0;

    if (key == NULL) {
        return OPRT_INVALID_PARM;
    }

    for (i = 0; i < (int)GAME_RULE_COUNT; i++) {
        if (strcmp(s_rule_desc[i].key, key) != 0) {
            continue;
        }

        v = __clamp(value, s_rule_desc[i].min_val, s_rule_desc[i].max_val);

        if ((GAME_RULE_KEY_E)i == GAME_RULE_IDLE_TIMEOUT_MS) {
            /* 唯一一个 16 位字段，单独处理 */
            s_profile.idle_timeout_ms = (uint16_t)v;
        } else {
            *__slot((GAME_RULE_KEY_E)i) = (uint8_t)v;
        }

        s_active_preset = "custom";
        if (applied != NULL) {
            *applied = v;
        }
        return OPRT_OK;
    }

    return OPRT_INVALID_PARM;
}

OPERATE_RET game_rule_profile_apply_preset(const char *name)
{
    size_t i = 0;

    if (name == NULL) {
        return OPRT_INVALID_PARM;
    }

    for (i = 0; i < GAME_RULE_PRESET_COUNT; i++) {
        if (strcmp(s_presets[i].name, name) == 0) {
            s_profile       = s_presets[i].profile;
            s_active_preset = s_presets[i].name;
            return OPRT_OK;
        }
    }
    return OPRT_INVALID_PARM;
}

const game_rule_profile_t *game_rule_profile_get(void)
{
    return &s_profile;
}

cJSON *game_rule_profile_to_json(void)
{
    cJSON *root = cJSON_CreateObject();
    int    i    = 0;

    if (root == NULL) {
        return NULL;
    }

    /* 8 位字段走 __slot；idle_timeout_ms 是唯一 16 位字段，单独导出。
     * 边界写成 GAME_RULE_IDLE_TIMEOUT_MS，保证新增 8 位字段时自动纳管。 */
    for (i = 0; i < (int)GAME_RULE_IDLE_TIMEOUT_MS; i++) {
        uint8_t *slot = __slot((GAME_RULE_KEY_E)i);
        if (slot != NULL) {
            cJSON_AddNumberToObject(root, s_rule_desc[i].key, (double)*slot);
        }
    }
    cJSON_AddNumberToObject(root, s_rule_desc[GAME_RULE_IDLE_TIMEOUT_MS].key,
                            (double)s_profile.idle_timeout_ms);
    cJSON_AddStringToObject(root, "preset", s_active_preset);
    cJSON_AddStringToObject(root, "presets", game_rule_profile_preset_list());

    return root;
}

const char *game_rule_profile_preset_list(void)
{
    return "easy, normal, hard, demo";
}
