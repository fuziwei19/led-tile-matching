/**
 * @file led_strip.c
 * @brief WS2812 LED strip — driver initialisation and animation task.
 *
 * Layer responsibilities
 * ──────────────────────
 *   led_config.h   Hardware constants (pin, count, timing) — edit to port.
 *   led_effects.c  Visual effect render functions — add here to extend.
 *   led_strip.c    Driver init, RTOS task, public API — rarely needs editing.
 *
 * Extending with a new effect requires changes to three files:
 *   led_strip.h   → add enum value before LED_EFFECT_COUNT
 *   led_effects.h → declare render function
 *   led_effects.c → implement render function
 *   led_strip.c   → add one case in the switch inside led_task()
 */

#include "led_strip.h"
#include "led_config.h"
#include "led_effects.h"
#include "led_ai_indicator.h"

#include "tal_api.h"
#include "tal_thread.h"
#include "tal_log.h"

#if defined(ENABLE_SPI) && (ENABLE_SPI) && defined(ENABLE_LEDS_PIXEL) && (ENABLE_LEDS_PIXEL)

#include "tdd_pixel_ws2812.h"       /* tdd_ws2812_driver_register */
#include "tdd_pixel_type.h"         /* PIXEL_DRIVER_CONFIG_T, GRB_ORDER */
#include "tdl_pixel_dev_manage.h"   /* tdl_pixel_dev_find / open / refresh */

/* Internal device name registered in the TDL layer. */
#define PIXEL_DEV_NAME  "ws2812"

/* ── Module state ───────────────────────────────────────────────────────
 *
 * s_effect is written by the caller (led_strip_set_effect) and read by the
 * animation task.  'volatile' prevents the compiler from caching the value
 * in a register, ensuring the task always sees the latest assignment.
 * On 32-bit MCUs a single-word read/write is atomic, so no mutex is needed.
 */
static PIXEL_HANDLE_T         s_hdl         = NULL;
static volatile LED_EFFECT_E  s_effect      = LED_EFFECT_RAINBOW;
static BOOL_T                 s_initialized = FALSE;

/* ── Animation task ─────────────────────────────────────────────────────
 *
 * Runs forever at low priority.  Each iteration:
 *   1. Detects an effect change and resets the step counter.
 *   2. Calls the active effect's render function.
 *   3. Sleeps LED_STEP_MS ms before the next tick.
 */
static void led_task(void *arg)
{
    uint32_t     step        = 0;
    LED_EFFECT_E prev_effect = (LED_EFFECT_E)-1;   /* forces step reset on first tick */

    PR_NOTICE("led_task: %d LEDs, %d ms/tick", LED_COUNT, LED_STEP_MS);

    for (;;) {
        LED_EFFECT_E cur = s_effect;

        /* Reset step counter when the effect changes so every effect
         * always starts from step 0.                                  */
        if (cur != prev_effect) {
            step        = 0;
            prev_effect = cur;
        }

        /* Dispatch to the effect's render function.
         * Effect functions write the pixel buffer but do NOT call
         * tdl_pixel_dev_refresh() — we apply overlays first, then flush.
         * When adding a new effect: add one case here.               */
        switch (cur) {
            case LED_EFFECT_OFF:      effect_off(s_hdl, step);      break;
            case LED_EFFECT_COMET:    effect_comet(s_hdl, step);    break;
            case LED_EFFECT_BREATHE:  effect_breathe(s_hdl, step);  break;
            case LED_EFFECT_RUNNING:  effect_running(s_hdl, step);  break;
            case LED_EFFECT_STROBE:   effect_strobe(s_hdl, step);   break;
            case LED_EFFECT_RAINBOW:  effect_rainbow(s_hdl, step);  break;
            case LED_EFFECT_GRADIENT: effect_gradient(s_hdl, step); break;
            /* case LED_EFFECT_SPECTRUM:  effect_spectrum(s_hdl, step);  break; */
            case LED_EFFECT_METEOR:    effect_meteor(s_hdl, step);    break;
            case LED_EFFECT_FIREWORKS: effect_fireworks(s_hdl, step); break;
            case LED_EFFECT_STATIC:    effect_static(s_hdl, step);    break;
            case LED_EFFECT_WHITE_METEOR: effect_white_meteor(s_hdl, step); break;
            case LED_EFFECT_GAME:     /* game task renders; yield */  break;
            /* ↓ Add new cases above LED_EFFECT_COUNT ↓ */
            case LED_EFFECT_COUNT: /* sentinel — should never be set */
            default:               break;
        }

        /* Overlays + single flush point (GAME and OFF handle their own) */
        if (cur != LED_EFFECT_GAME && cur != LED_EFFECT_OFF) {
            led_ai_indicator_apply(s_hdl, step);
        }
        if (cur != LED_EFFECT_GAME) {
            tdl_pixel_dev_refresh(s_hdl);
        }

        step++;
        tal_system_sleep(LED_STEP_MS);
    }
}

/* ── Public API ─────────────────────────────────────────────────────────*/

OPERATE_RET led_strip_init(void)
{
    if (s_initialized) {
        return OPRT_OK;   /* idempotent */
    }

    OPERATE_RET rt;

    /* Step 1 — Register the WS2812 SPI driver with the TDL layer.
     *
     * LED_SPI_PORT = TUYA_SPI_NUM_1 whose default MOSI is GPIO_4 (P4).
     * LED_COLOR_ORDER = GRB_ORDER — reorders RGB frame bytes to G-R-B
     * to match the WS2812 physical wire protocol.                     */
    PIXEL_DRIVER_CONFIG_T drv_cfg = {
        .port     = LED_SPI_PORT,
        .line_seq = LED_COLOR_ORDER,
    };
    rt = tdd_ws2812_driver_register(PIXEL_DEV_NAME, &drv_cfg);
    if (rt != OPRT_OK) {
        PR_ERR("led_strip_init: driver register failed (rt=%d)", rt);
        return rt;
    }

    /* Step 2 — Locate the just-registered device in the TDL registry. */
    rt = tdl_pixel_dev_find(PIXEL_DEV_NAME, &s_hdl);
    if (rt != OPRT_OK) {
        PR_ERR("led_strip_init: device '%s' not found (rt=%d)", PIXEL_DEV_NAME, rt);
        return rt;
    }

    /* Step 3 — Open the device; allocates the per-LED frame buffer. */
    PIXEL_DEV_CONFIG_T dev_cfg = {
        .pixel_num        = LED_COUNT,
        .pixel_resolution = LED_COLOR_RESOLUTION,
    };
    rt = tdl_pixel_dev_open(s_hdl, &dev_cfg);
    if (rt != OPRT_OK) {
        PR_ERR("led_strip_init: open failed (rt=%d)", rt);
        return rt;
    }

    s_initialized = TRUE;
    PR_NOTICE("led_strip_init: %d × WS2812 ready (SPI1/P4, GRB)", LED_COUNT);
    return OPRT_OK;
}

OPERATE_RET led_strip_start(void)
{
    if (!s_initialized) {
        PR_ERR("led_strip_start: call led_strip_init() first");
        return OPRT_COM_ERROR;
    }

    THREAD_HANDLE thrd     = NULL;
    THREAD_CFG_T  task_cfg = {
        .stackDepth = LED_TASK_STACK_SIZE,
        .priority   = LED_TASK_PRIORITY,
        .thrdname   = LED_TASK_NAME,
    };

    OPERATE_RET rt = tal_thread_create_and_start(&thrd, NULL, NULL,
                                                 led_task, NULL, &task_cfg);
    if (rt != OPRT_OK) {
        PR_ERR("led_strip_start: thread create failed (rt=%d)", rt);
    }
    return rt;
}

OPERATE_RET led_strip_set_effect(LED_EFFECT_E effect)
{
    if (effect >= LED_EFFECT_COUNT) {
        PR_ERR("led_strip_set_effect: unknown effect %d", (int)effect);
        return OPRT_INVALID_PARM;
    }
    s_effect = effect;
    return OPRT_OK;
}

PIXEL_HANDLE_T led_strip_get_handle(void)
{
    return s_hdl;
}

/* ── Stubs (ENABLE_SPI or ENABLE_LEDS_PIXEL not set in Kconfig) ─────────
 *
 * Keeps the build clean when the pixel LED component is disabled.
 * The compiler warning from PR_WARN is intentional — it signals the
 * developer that LED output will not work in this build configuration.
 */
#else

OPERATE_RET led_strip_init(void)
{
    PR_WARN("led_strip_init: built without ENABLE_SPI / ENABLE_LEDS_PIXEL");
    return OPRT_NOT_SUPPORTED;
}
OPERATE_RET led_strip_start(void)                          { return OPRT_NOT_SUPPORTED; }
OPERATE_RET led_strip_set_effect(LED_EFFECT_E effect)      { return OPRT_NOT_SUPPORTED; }
PIXEL_HANDLE_T led_strip_get_handle(void)                  { return NULL; }

#endif /* ENABLE_SPI && ENABLE_LEDS_PIXEL */
