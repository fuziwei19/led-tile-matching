/**
 * @file hw_event.h
 * @brief 极简事件总线（本项目替代 DuckyClaw 框架的 hw_event 模块）
 *
 * 原工程依赖 DuckyClaw 应用层的事件总线，本工程独立编译时用这个轻量实现，
 * 只保留 game_mode.c 里用到的发布接口，行为为打印日志。
 */

#ifndef __HW_EVENT_H__
#define __HW_EVENT_H__

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HW_EVT_NONE = 0,
    HW_EVT_GAME_OVER,   /* 一局结束（通关或失败） */
    HW_EVT_GAME_START,  /* 开局                   */
    HW_EVT_MAX,
} HW_EVENT_E;

/**
 * @brief 发布一个硬件事件（本实现仅打印，不做分发）
 */
void hw_event_publish(HW_EVENT_E evt, void *data);

#ifdef __cplusplus
}
#endif
#endif /* __HW_EVENT_H__ */
