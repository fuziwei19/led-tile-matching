/**
 * @file hw_event.c
 * @brief 极简事件总线实现（仅日志）
 */

#include "hw_event.h"
#include "tal_log.h"

void hw_event_publish(HW_EVENT_E evt, void *data)
{
    (void)data;
    PR_NOTICE("hw_event: %d", (int)evt);
}
