/**
 * @file game_rule_profile.h
 * @brief 灯带消消乐「可被对话修改」的规则参数表
 *
 * 背景
 * ────
 * 课程版 1.0.0 把游戏规则写死在 game_mode.c 的 #define 里（下落速度、
 * 生成间隔、初始生命、通关生命、连击阈值……）。MCU 上没有编译器，
 * 大模型不可能「说一句话就改 C 源码」。可行且可靠的做法是：
 *
 *   把规则从「编译期常量」降级为「运行时数据」，
 *   再由 MCP 工具把这张表暴露给 Agent。
 *
 * 于是「把游戏变简单一点」「每 5 连击就放激光」这类自然语言指令，
 * 最终落到一次 game_rule_profile_set() 调用，下一帧立即生效，
 * 不需要 OTA、不需要重编、不需要重启。
 *
 * 线程安全
 * ────────
 * 结构体成员均为 8/16 位单字，在 32 位 MCU 上读写原子，
 * 沿用 led_strip.c 的既有约定，不额外引入互斥量。
 * 游戏任务每 tick 取一次快照即可，中途改值不会撕裂。
 *
 * 本文件不依赖 TClaw，可单独挂进任何带 ai_mcp 组件的 TuyaOpen 工程。
 */

#ifndef __GAME_RULE_PROFILE_H__
#define __GAME_RULE_PROFILE_H__

#include "tuya_cloud_types.h"
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 运行时规则表：字段含义与 1.0.0 的 #define 一一对应 */
typedef struct {
    uint8_t  fall_speed_ticks;      /* 下落子弹每 N 个 tick 走一格，越小越快 */
    uint8_t  spawn_interval_ticks;  /* 两颗下落子弹的间隔 tick，越小越密   */
    uint8_t  lives_init;            /* 开局生命                            */
    uint8_t  lives_win;             /* 达到多少生命判胜                    */
    uint8_t  combo_life_gain;       /* 连续命中多少次 +1 命                */
    uint8_t  combo_laser;           /* 连续命中多少次自动放激光            */
    uint8_t  sequence_id;           /* 下落颜色序列编号 0-3                */
    uint16_t idle_timeout_ms;       /* 无操作待机超时（毫秒）              */
} game_rule_profile_t;

/** 规则键枚举：与 s_rule_desc[] 下标严格对应，勿手工改序 */
typedef enum {
    GAME_RULE_FALL_SPEED = 0,
    GAME_RULE_SPAWN_INTERVAL,
    GAME_RULE_LIVES_INIT,
    GAME_RULE_LIVES_WIN,
    GAME_RULE_COMBO_LIFE_GAIN,
    GAME_RULE_COMBO_LASER,
    GAME_RULE_SEQUENCE_ID,
    GAME_RULE_IDLE_TIMEOUT_MS,
    GAME_RULE_COUNT
} GAME_RULE_KEY_E;

/** 规则描述：key 会原样写进 MCP 工具的 description，供大模型选参 */
typedef struct {
    const char *key;
    int         min_val;
    int         max_val;
    const char *desc_cn;
} game_rule_desc_t;

/**
 * @brief 载入默认规则（数值与课程版 1.0.0 完全一致）。
 *        必须在 game_mode_init() 之前调用一次。
 */
void game_rule_profile_init(void);

/** @brief 取某条规则的键名与合法范围；越界返回 NULL。 */
const game_rule_desc_t *game_rule_profile_desc(GAME_RULE_KEY_E key);

/**
 * @brief 按键名修改一条规则，超出范围自动钳制到边界。
 * @param[in]  key     规则键名，如 "fall_speed_ticks"
 * @param[in]  value   期望值
 * @param[out] applied 实际生效值，可为 NULL
 * @return OPRT_OK / OPRT_INVALID_PARM（键名不存在）
 */
OPERATE_RET game_rule_profile_set(const char *key, int value, int *applied);

/**
 * @brief 套用整组预设。支持 "easy" / "normal" / "hard" / "demo"。
 * @return OPRT_OK / OPRT_INVALID_PARM
 */
OPERATE_RET game_rule_profile_apply_preset(const char *name);

/** @brief 取当前规则表只读指针，供 game_task 每 tick 取快照。 */
const game_rule_profile_t *game_rule_profile_get(void);

/**
 * @brief 导出为 cJSON 对象（含 preset 提示）。
 * @return 新建的 cJSON*；所有权移交调用方，
 *         可直接交给 ai_mcp_return_value_set_json()，由其内部 cJSON_Delete。
 */
cJSON *game_rule_profile_to_json(void);

/** @brief 返回可用预设名，逗号分隔，用于 MCP 工具描述。 */
const char *game_rule_profile_preset_list(void);

#ifdef __cplusplus
}
#endif

#endif /* __GAME_RULE_PROFILE_H__ */
