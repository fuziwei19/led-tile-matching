/**
 * @file led_strip.h
 * @brief WS2812 LED strip — public API.
 *
 * Typical call sequence
 * ─────────────────────
 *   led_strip_init();          // once, after board_register_hardware()
 *   led_strip_start();         // launches background animation task
 *   led_strip_set_effect(x);   // switch effect at any time (thread-safe)
 *
 * Adding a new effect
 * ───────────────────
 *   1. Add an enum value below (before LED_EFFECT_COUNT).
 *   2. Declare the render function in led_effects.h.
 *   3. Implement the render function in led_effects.c.
 *   4. Add a case in the switch inside led_strip.c → led_task().
 */

#ifndef __LED_STRIP_H__
#define __LED_STRIP_H__

#include "tuya_cloud_types.h"
#include "tdl_pixel_dev_manage.h"   /* PIXEL_HANDLE_T */

/**
 * Available LED visual effects.
 *
 * LED_EFFECT_COUNT is a sentinel — always keep it last.
 * It is used for bounds-checking in led_strip_set_effect().
 */
typedef enum {
    LED_EFFECT_OFF      = 0,  /* All LEDs off                                   */
    LED_EFFECT_COMET    = 1,  /* Green 4-LED comet sweeping from LED 0 to 71    */
    LED_EFFECT_BREATHE  = 2,  /* All-white breathing (triangle-wave brightness) */
    LED_EFFECT_RUNNING  = 3,  /* RGB triple-comet running lights                */
    LED_EFFECT_STROBE   = 4,  /* Rapid colour-jump strobe                       */
    LED_EFFECT_RAINBOW  = 5,  /* Full-strip HSV rainbow wheel rotating          */
    LED_EFFECT_GRADIENT = 6,  /* All LEDs same hue, slowly cycling the spectrum */
    LED_EFFECT_GAME     = 7,  /* Game task owns rendering; led_task yields      */
    LED_EFFECT_SPECTRUM = 8,  /* 8-band audio spectrum visualiser               */
    LED_EFFECT_METEOR   = 9,  /* coloured meteors falling top → bottom          */
    LED_EFFECT_FIREWORKS= 10, /* three-burst fireworks expanding along the strip */
    LED_EFFECT_STATIC        = 11, /* fixed per-LED colour buffer (voice control) */
    LED_EFFECT_WHITE_METEOR  = 12, /* 3 white shooting-star comets falling top→bottom */
    /* ↓ Add new effects above this line ↓ */
    LED_EFFECT_COUNT          /* sentinel — do not assign an explicit value here */
} LED_EFFECT_E;

/**
 * @brief Register the WS2812 driver and open the pixel device.
 *
 * Must be called once before led_strip_start() or led_strip_set_effect().
 * Safe to call multiple times (subsequent calls are no-ops).
 *
 * @return OPRT_OK on success.
 */
OPERATE_RET led_strip_init(void);

/**
 * @brief Launch the background animation task.
 *
 * The task calls the active effect's render function every LED_STEP_MS ms.
 * Default effect on start: LED_EFFECT_COMET.
 *
 * @return OPRT_OK if the thread was created successfully.
 */
OPERATE_RET led_strip_start(void);

/**
 * @brief Switch to a different visual effect (thread-safe).
 *
 * Takes effect on the next animation tick — no delay visible to the caller.
 * Step counter resets to 0 so the new effect starts from its beginning.
 *
 * @param effect  One of the LED_EFFECT_E values (not LED_EFFECT_COUNT).
 * @return OPRT_OK, or OPRT_INVALID_PARM if the effect is out of range.
 */
OPERATE_RET led_strip_set_effect(LED_EFFECT_E effect);

/**
 * @brief Return the open pixel device handle.
 *
 * Exposed so external tasks (e.g. the game task) can drive the LED hardware
 * directly when LED_EFFECT_GAME is active and led_task yields.
 * Only valid after led_strip_init() returns OPRT_OK.
 */
PIXEL_HANDLE_T led_strip_get_handle(void);

#endif /* __LED_STRIP_H__ */
