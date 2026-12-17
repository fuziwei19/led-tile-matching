/**
 * @file tuya_app_config.h
 * @brief DuckyClaw application configuration
 *
 * Configure Tuya Cloud credentials and application settings.
 * Get PID from: Tuya Developer Platform -> Product Development
 * Get UUID/AuthKey from: Tuya IoT Platform -> Open SDK purchase (free)
 */

#ifndef __TUYA_APP_CONFIG_H__
#define __TUYA_APP_CONFIG_H__

/* Tuya Cloud Configuration - Required for cloud connectivity */
#define TUYA_PRODUCT_ID         "your_product_id_here"
#define TUYA_OPENSDK_UUID       "uuidxxxxxxxxxxxxxxxx"
#define TUYA_OPENSDK_AUTHKEY    "keyxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"

/* IM Configuration (optional) - For messaging app integration */
/* Supported modes: feishu, telegram, discord, weixin */
#define IM_SECRET_CHANNEL_MODE   "feishu"
#define IM_SECRET_FS_APP_ID     ""
#define IM_SECRET_FS_APP_SECRET ""
#define IM_SECRET_DC_TOKEN       ""
#define IM_SECRET_DC_CHANNEL_ID  ""
#define IM_SECRET_TG_TOKEN       ""

/* Game Configuration */
#define GAME_LED_COUNT          96
#define GAME_MAX_BRIGHTNESS     50

/* Debug Configuration */
#define ENABLE_DEBUG_LOG         0

#endif /* __TUYA_APP_CONFIG_H__ */
