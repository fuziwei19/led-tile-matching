/**
 * @file game_audio_arbiter.c
 * @brief 游戏 / 对话音频分时仲裁实现
 *
 * 切换顺序是有讲究的，两个方向都遵循「先关旧、再开新」：
 *
 *   GAME -> DIALOG
 *     1. 停 TTS 播放（避免残留语音在对话开始后继续出声）
 *     2. 挂起游戏音效并丢弃待播请求（否则暂停瞬间会漏一声）
 *     3. 再打开麦克风采集
 *     4. 最后翻转模式标志，通知 UI / 指示灯
 *
 *   DIALOG -> GAME
 *     1. 关麦克风（先断上行，避免恢复游戏时把音效当人声传上去）
 *     2. 停 TTS
 *     3. 再恢复游戏音效
 *     4. 翻转模式标志
 *
 * 全程持互斥量：按键扫描任务和 AI 事件回调都可能触发切换，
 * 必须保证钩子序列不会交叉执行。
 */

#include "game_audio_arbiter.h"

#include <string.h>

#include "tal_api.h"
#include "tal_log.h"
#include "tal_mutex.h"

static MUTEX_HANDLE               s_mutex = NULL;
static APP_AUDIO_ARBITER_HOOKS_T s_hooks;
static volatile uint8_t          s_mode     = APP_AUDIO_MODE_GAME;
static volatile uint8_t          s_sfx_allow = 1;
static volatile uint8_t          s_inited    = 0;

OPERATE_RET app_audio_arbiter_init(const APP_AUDIO_ARBITER_HOOKS_T *hooks)
{
    if (s_mutex == NULL) {
        OPERATE_RET rt = tal_mutex_create_init(&s_mutex);
        if (rt != OPRT_OK) {
            PR_ERR("arbiter: mutex create failed rt=%d", rt);
            return rt;
        }
    }

    memset(&s_hooks, 0, sizeof(s_hooks));
    if (hooks != NULL) {
        s_hooks = *hooks;
    }

    s_mode      = APP_AUDIO_MODE_GAME;
    s_sfx_allow = 1;
    s_inited    = 1;

    /* 起机默认游戏态：麦克风不上行，音效可用 */
    if (s_hooks.ai_input_stop != NULL) {
        s_hooks.ai_input_stop();
    }
    PR_NOTICE("arbiter: init, mode=GAME (sfx on, mic off)");
    return OPRT_OK;
}

OPERATE_RET app_audio_arbiter_set_mode(APP_AUDIO_MODE_E mode)
{
    if (!s_inited || s_mutex == NULL) {
        return OPRT_INVALID_PARM;
    }
    if (mode != APP_AUDIO_MODE_GAME && mode != APP_AUDIO_MODE_DIALOG) {
        return OPRT_INVALID_PARM;
    }

    tal_mutex_lock(s_mutex);

    if ((uint8_t)mode == s_mode) {
        tal_mutex_unlock(s_mutex);
        return OPRT_OK;             /* 幂等 */
    }

    if (mode == APP_AUDIO_MODE_DIALOG) {
        if (s_hooks.ai_player_stop != NULL) {
            s_hooks.ai_player_stop();
        }
        s_sfx_allow = 0;           /* 先关数据流，再调钩子 */
        if (s_hooks.game_audio_suspend != NULL) {
            s_hooks.game_audio_suspend();
        }
        if (s_hooks.ai_input_start != NULL) {
            s_hooks.ai_input_start();
        }
        s_mode = APP_AUDIO_MODE_DIALOG;
        PR_NOTICE("arbiter: GAME -> DIALOG (sfx off, mic on)");
    } else {
        if (s_hooks.ai_input_stop != NULL) {
            s_hooks.ai_input_stop();
        }
        if (s_hooks.ai_player_stop != NULL) {
            s_hooks.ai_player_stop();
        }
        if (s_hooks.game_audio_resume != NULL) {
            s_hooks.game_audio_resume();
        }
        s_sfx_allow = 1;
        s_mode = APP_AUDIO_MODE_GAME;
        PR_NOTICE("arbiter: DIALOG -> GAME (sfx on, mic off)");
    }

    APP_AUDIO_MODE_E now = (APP_AUDIO_MODE_E)s_mode;
    tal_mutex_unlock(s_mutex);

    /* 回调放锁外：里面可能播提示音 / 刷灯带，不能在锁里阻塞 */
    if (s_hooks.on_mode_changed != NULL) {
        s_hooks.on_mode_changed(now);
    }
    return OPRT_OK;
}

APP_AUDIO_MODE_E app_audio_arbiter_get_mode(void)
{
    return (APP_AUDIO_MODE_E)s_mode;
}

BOOL_T app_audio_arbiter_is_dialog(void)
{
    return (s_mode == APP_AUDIO_MODE_DIALOG) ? TRUE : FALSE;
}

BOOL_T app_audio_arbiter_game_sfx_allowed(void)
{
    return s_sfx_allow ? TRUE : FALSE;
}
