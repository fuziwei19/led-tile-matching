/**
 * @file game_mcp_tools.h
 * @brief 把「灯带消消乐」注册为 TClaw / TuyaOpen 的设备 MCP 硬件技能
 *
 * 注册后，Agent 能发现并调用 6 个工具，于是下面这些话都能直接生效：
 *   「把游戏调简单一点」          → game_preset_apply(easy)
 *   「敌人下落快一倍」            → game_rule_set(fall_speed_ticks, 2)
 *   「5 连击就放激光」            → game_rule_set(combo_laser, 5)
 *   「现在规则是什么」            → game_rule_get()
 *   「暂停 / 继续 / 重新开始」    → game_control()
 *   「让灯带跑彩虹」              → game_strip_effect(rainbow)
 *
 * 【重要】本模块只注册工具，不初始化 MCP Server。
 * 主工程的 ai_mcp_tools.c::__ai_mcp_init() 已经调用过
 * ai_mcp_server_init()；重复初始化会 destroy 掉已注册的工具。
 * 正确挂接位置见 README_接入方案.md。
 */

#ifndef __GAME_MCP_TOOLS_H__
#define __GAME_MCP_TOOLS_H__

#include "tuya_cloud_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 注册全部消消乐工具。
 *        必须在 ai_mcp_server_init() 成功之后、MQTT 连上之后调用一次。
 * @return OPRT_OK / 错误码
 */
OPERATE_RET game_mcp_tools_register(void);

#ifdef __cplusplus
}
#endif

#endif /* __GAME_MCP_TOOLS_H__ */
