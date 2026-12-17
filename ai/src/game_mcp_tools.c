/**
 * @file game_mcp_tools.c
 * @brief 消消乐设备 MCP 工具实现
 *
 * API 依据（本机 SDK v1.9.0 实测存在）：
 *   ai_mcp_server.h            AI_MCP_TOOL_ADD / MCP_PROP_* / return_value_*
 *   apps/tuya.ai/your_otto_robot/src/otto/otto_mcp_tools.c   ← 属性读取写法范例
 *   src/ai_components/ai_mcp/src/ai_mcp_tools.c              ← 注册时机范例
 *
 * 依赖组件：CONFIG_ENABLE_COMP_AI_MCP=y（该 Kconfig 默认就是 y）
 */

#include "game_mcp_tools.h"
#include "game_rule_profile.h"
#include "game_mode.h"
#include "led_strip.h"

#include "ai_mcp_server.h"
#include "tal_api.h"
#include "tal_log.h"

#include <string.h>

/* ── 工具描述：写给大模型看的话，别写成给人看的简短注释 ────────────────── */
static const char *GAME_RULE_SET_DESC =
    "修改灯带消消乐的一条游戏规则，下一帧立即生效，无需重启。\n"
    "参数 key 必须是以下之一（括号为合法范围）：\n"
    "- fall_speed_ticks (1-12): 敌人下落间隔tick，越小越快\n"
    "- spawn_interval_ticks (2-60): 敌人生成间隔tick，越小越密\n"
    "- lives_init (1-7): 开局生命数\n"
    "- lives_win (2-12): 达到多少生命通关\n"
    "- combo_life_gain (2-10): 连续命中多少次奖一条命\n"
    "- combo_laser (2-20): 连续命中多少次自动放激光\n"
    "- sequence_id (0-3): 下落颜色序列编号\n"
    "- idle_timeout_ms (5000-120000): 无操作待机超时\n"
    "超出范围会自动钳制到边界。返回 true 表示修改成功。";

static const char *GAME_PRESET_DESC =
    "一次套用整组游戏难度预设。preset 取值：easy(新手) / normal(标准,同课程版1.0.0) "
    "/ hard(挑战) / demo(展厅演示)。用户说「简单一点」「恢复正常」「太难了」时优先用本工具，"
    "比逐条 game_rule_set 更稳妥。返回 true 表示成功。";

static const char *GAME_CONTROL_DESC =
    "控制游戏运行。action 取值：start(开局) / stop(结束) / pause(暂停) / "
    "resume(继续) / restart(重新开始)。返回 true 表示成功。";

static const char *GAME_EFFECT_DESC =
    "让灯带播放展示灯效，用于讲解或吸引观众。effect 取值：off / comet / breathe / "
    "running / strobe / rainbow / gradient / meteor / fireworks。"
    "若游戏正在进行会先自动结束游戏。返回 true 表示成功。";

/* ── 属性读取（与 otto_mcp_tools.c 同一写法） ──────────────────────────── */
static int __mcp_get_int(const MCP_PROPERTY_LIST_T *properties, const char *name, int def_val)
{
    int i = 0;

    if (properties == NULL || name == NULL) {
        return def_val;
    }
    for (i = 0; i < properties->count; i++) {
        MCP_PROPERTY_T *prop = properties->properties[i];
        if (prop != NULL && strcmp(prop->name, name) == 0 &&
            prop->type == MCP_PROPERTY_TYPE_INTEGER) {
            return prop->default_val.int_val;
        }
    }
    return def_val;
}

static const char *__mcp_get_str(const MCP_PROPERTY_LIST_T *properties, const char *name)
{
    int i = 0;

    if (properties == NULL || name == NULL) {
        return NULL;
    }
    for (i = 0; i < properties->count; i++) {
        MCP_PROPERTY_T *prop = properties->properties[i];
        if (prop != NULL && strcmp(prop->name, name) == 0 &&
            prop->type == MCP_PROPERTY_TYPE_STRING && prop->default_val.str_val != NULL) {
            return prop->default_val.str_val;
        }
    }
    return NULL;
}

/* ── 工具 1：读全部规则 ────────────────────────────────────────────────── */
static OPERATE_RET __game_rule_get(const MCP_PROPERTY_LIST_T *properties,
                                   MCP_RETURN_VALUE_T *ret_val, void *user_data)
{
    cJSON *json = NULL;

    (void)properties;
    (void)user_data;

    json = game_rule_profile_to_json();
    if (json == NULL) {
        ai_mcp_return_value_set_bool(ret_val, FALSE);
        return OPRT_MALLOC_FAILED;
    }
    /* set_json 接管所有权，退出后不要 cJSON_Delete */
    ai_mcp_return_value_set_json(ret_val, json);
    return OPRT_OK;
}

/* ── 工具 2：改一条规则 ────────────────────────────────────────────────── */
static OPERATE_RET __game_rule_set(const MCP_PROPERTY_LIST_T *properties,
                                   MCP_RETURN_VALUE_T *ret_val, void *user_data)
{
    const char *key   = NULL;
    int         value = 0;
    int         applied = 0;
    OPERATE_RET rt    = OPRT_OK;

    (void)user_data;

    key   = __mcp_get_str(properties, "key");
    value = __mcp_get_int(properties, "value", -1);

    if (key == NULL || value < 0) {
        PR_ERR("game_mcp rule_set missing key/value");
        ai_mcp_return_value_set_bool(ret_val, FALSE);
        return OPRT_INVALID_PARM;
    }

    rt = game_rule_profile_set(key, value, &applied);
    if (rt != OPRT_OK) {
        PR_ERR("game_mcp unknown rule key: %s", key);
        ai_mcp_return_value_set_bool(ret_val, FALSE);
        return rt;
    }

    PR_NOTICE("game_mcp rule_set %s -> %d (asked %d)", key, applied, value);
    ai_mcp_return_value_set_bool(ret_val, TRUE);
    return OPRT_OK;
}

/* ── 工具 3：套用难度预设 ──────────────────────────────────────────────── */
static OPERATE_RET __game_preset_apply(const MCP_PROPERTY_LIST_T *properties,
                                       MCP_RETURN_VALUE_T *ret_val, void *user_data)
{
    const char  *name = NULL;
    OPERATE_RET  rt   = OPRT_OK;

    (void)user_data;

    name = __mcp_get_str(properties, "preset");
    if (name == NULL) {
        ai_mcp_return_value_set_bool(ret_val, FALSE);
        return OPRT_INVALID_PARM;
    }

    rt = game_rule_profile_apply_preset(name);
    if (rt != OPRT_OK) {
        PR_ERR("game_mcp unknown preset: %s", name);
        ai_mcp_return_value_set_bool(ret_val, FALSE);
        return rt;
    }

    PR_NOTICE("game_mcp preset -> %s", name);
    ai_mcp_return_value_set_bool(ret_val, TRUE);
    return OPRT_OK;
}

/* ── 工具 4：开局 / 暂停 / 重开 ────────────────────────────────────────── */
static OPERATE_RET __game_control(const MCP_PROPERTY_LIST_T *properties,
                                  MCP_RETURN_VALUE_T *ret_val, void *user_data)
{
    const char *action = NULL;

    (void)user_data;

    action = __mcp_get_str(properties, "action");
    if (action == NULL) {
        ai_mcp_return_value_set_bool(ret_val, FALSE);
        return OPRT_INVALID_PARM;
    }

    if (strcmp(action, "start") == 0) {
        game_mode_start();
    } else if (strcmp(action, "stop") == 0) {
        game_mode_stop();
    } else if (strcmp(action, "pause") == 0) {
        game_mode_set_paused(1);
    } else if (strcmp(action, "resume") == 0) {
        game_mode_set_paused(0);
    } else if (strcmp(action, "restart") == 0) {
        game_mode_stop();
        game_mode_start();
    } else {
        PR_ERR("game_mcp unknown action: %s", action);
        ai_mcp_return_value_set_bool(ret_val, FALSE);
        return OPRT_INVALID_PARM;
    }

    PR_NOTICE("game_mcp control -> %s", action);
    ai_mcp_return_value_set_bool(ret_val, TRUE);
    return OPRT_OK;
}

/* ── 工具 5：读运行状态 ────────────────────────────────────────────────── */
static OPERATE_RET __game_status_get(const MCP_PROPERTY_LIST_T *properties,
                                     MCP_RETURN_VALUE_T *ret_val, void *user_data)
{
    cJSON *json = cJSON_CreateObject();

    (void)properties;
    (void)user_data;

    if (json == NULL) {
        ai_mcp_return_value_set_bool(ret_val, FALSE);
        return OPRT_MALLOC_FAILED;
    }

    cJSON_AddBoolToObject(json, "active", game_mode_is_active() ? 1 : 0);
    cJSON_AddBoolToObject(json, "paused", game_mode_is_paused() ? 1 : 0);
    /* 只有上一局的最终得分，没有实时分数：游戏过程中刻意不对外暴露，
     * 保证「打完一局才知道几分」的课堂节奏。 */
    cJSON_AddNumberToObject(json, "last_score", game_mode_get_last_score());
    cJSON_AddStringToObject(json, "presets", game_rule_profile_preset_list());
    ai_mcp_return_value_set_json(ret_val, json);
    return OPRT_OK;
}

/* ── 工具 6：展示灯效 ──────────────────────────────────────────────────── */
typedef struct {
    const char  *name;
    LED_EFFECT_E effect;
} game_effect_map_t;

static const game_effect_map_t s_effects[] = {
    { "off",        LED_EFFECT_OFF },
    { "comet",      LED_EFFECT_COMET },
    { "breathe",    LED_EFFECT_BREATHE },
    { "running",    LED_EFFECT_RUNNING },
    { "strobe",     LED_EFFECT_STROBE },
    { "rainbow",    LED_EFFECT_RAINBOW },
    { "gradient",   LED_EFFECT_GRADIENT },
    { "meteor",     LED_EFFECT_METEOR },
    { "fireworks",  LED_EFFECT_FIREWORKS },
};

static OPERATE_RET __game_strip_effect(const MCP_PROPERTY_LIST_T *properties,
                                       MCP_RETURN_VALUE_T *ret_val, void *user_data)
{
    const char *name = NULL;
    size_t      i    = 0;

    (void)user_data;

    name = __mcp_get_str(properties, "effect");
    if (name == NULL) {
        ai_mcp_return_value_set_bool(ret_val, FALSE);
        return OPRT_INVALID_PARM;
    }

    for (i = 0; i < sizeof(s_effects) / sizeof(s_effects[0]); i++) {
        if (strcmp(s_effects[i].name, name) == 0) {
            /* 游戏任务在 LED_EFFECT_GAME 下独占像素硬件，先退出再切 */
            if (game_mode_is_active()) {
                game_mode_stop();
            }
            led_strip_set_effect(s_effects[i].effect);
            PR_NOTICE("game_mcp effect -> %s", name);
            ai_mcp_return_value_set_bool(ret_val, TRUE);
            return OPRT_OK;
        }
    }

    PR_ERR("game_mcp unknown effect: %s", name);
    ai_mcp_return_value_set_bool(ret_val, FALSE);
    return OPRT_INVALID_PARM;
}

/* ── 注册入口 ──────────────────────────────────────────────────────────── */
OPERATE_RET game_mcp_tools_register(void)
{
    OPERATE_RET rt = OPRT_OK;

    TUYA_CALL_ERR_RETURN(AI_MCP_TOOL_ADD(
        "game_rule_get",
        "读取灯带消消乐当前的全部游戏规则与难度预设名。返回 JSON。",
        __game_rule_get, NULL
    ));

    TUYA_CALL_ERR_RETURN(AI_MCP_TOOL_ADD(
        "game_rule_set", GAME_RULE_SET_DESC, __game_rule_set, NULL,
        MCP_PROP_STR("key", "规则键名，必须是描述中列出的之一。"),
        MCP_PROP_INT_RANGE("value", "期望值，超出范围自动钳制。", 0, 120000)
    ));

    TUYA_CALL_ERR_RETURN(AI_MCP_TOOL_ADD(
        "game_preset_apply", GAME_PRESET_DESC, __game_preset_apply, NULL,
        MCP_PROP_STR_DEF("preset", "easy | normal | hard | demo", "normal")
    ));

    TUYA_CALL_ERR_RETURN(AI_MCP_TOOL_ADD(
        "game_control", GAME_CONTROL_DESC, __game_control, NULL,
        MCP_PROP_STR("action", "start | stop | pause | resume | restart")
    ));

    TUYA_CALL_ERR_RETURN(AI_MCP_TOOL_ADD(
        "game_status_get",
        "读取游戏是否在进行、是否暂停。返回 JSON。",
        __game_status_get, NULL
    ));

    TUYA_CALL_ERR_RETURN(AI_MCP_TOOL_ADD(
        "game_strip_effect", GAME_EFFECT_DESC, __game_strip_effect, NULL,
        MCP_PROP_STR("effect", "灯效名称")
    ));

    PR_NOTICE("game_mcp: 6 tools registered");
    return rt;
}
