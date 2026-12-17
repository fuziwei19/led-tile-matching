/**
 * @file led_ai_indicator.h
 * @brief 灯带上的 AI 状态指示层（本工程为空实现）
 *
 * 原工程在非游戏效果上叠加了一层 AI 状态指示（对话中呼吸、思考中跑马灯等）。
 * 本工程只跑游戏，用空实现占位，保持 led_strip.c 的调用结构不变。
 */

#ifndef __LED_AI_INDICATOR_H__
#define __LED_AI_INDICATOR_H__

#include "tuya_cloud_types.h"
#include "tdl_pixel_dev_manage.h"

#ifdef __cplusplus
extern "C" {
#endif

void led_ai_indicator_apply(PIXEL_HANDLE_T hdl, uint32_t step);

#ifdef __cplusplus
}
#endif
#endif /* __LED_AI_INDICATOR_H__ */
