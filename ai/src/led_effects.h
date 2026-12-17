/**
 * @file led_effects.h
 * @brief WS2812 effect render-function declarations (internal to led/ module).
 *
 * Each function renders one animation tick for a specific visual effect.
 *
 * Signature contract
 * ──────────────────
 *   hdl   Pixel device handle opened by led_strip_init().
 *   step  Tick counter that starts at 0 when an effect is activated and
 *         increments by 1 each LED_STEP_MS milliseconds.  Effects use this
 *         to compute the current animation position without holding state.
 *
 * To add a new effect: declare it here, implement it in led_effects.c.
 */

#ifndef __LED_EFFECTS_H__
#define __LED_EFFECTS_H__

#include "tdl_pixel_dev_manage.h"   /* PIXEL_HANDLE_T */

/* Turns all LEDs off.  Only writes to hardware on step == 0. */
void effect_off(PIXEL_HANDLE_T hdl, uint32_t step);

/* Green 4-LED comet sweeping from LED 0 to LED_COUNT-1, then loops. */
void effect_comet(PIXEL_HANDLE_T hdl, uint32_t step);

/* All-white breathing: smooth triangle-wave brightness over LED_BREATHE_PERIOD ticks. */
void effect_breathe(PIXEL_HANDLE_T hdl, uint32_t step);

/* Three RGB comets (red, green, blue) running simultaneously. */
void effect_running(PIXEL_HANDLE_T hdl, uint32_t step);

/* Strobe: 7-colour jump pattern (R/G/B/RG/GB/RB/W) with dark frames between. */
void effect_strobe(PIXEL_HANDLE_T hdl, uint32_t step);

/* Classic WS2812 rainbow: HSV wheel mapped across all LEDs, rotating each tick. */
void effect_rainbow(PIXEL_HANDLE_T hdl, uint32_t step);

/* Gradient: all LEDs show the same hue, slowly cycling through the spectrum. */
void effect_gradient(PIXEL_HANDLE_T hdl, uint32_t step);

/* Spectrum: 8-band audio frequency visualiser (72 LEDs / 8 segments × 9 LEDs). */
void effect_spectrum(PIXEL_HANDLE_T hdl, uint32_t step);

/* Meteor shower: multiple coloured meteors falling from top (index 71) to bottom. */
void effect_meteor(PIXEL_HANDLE_T hdl, uint32_t step);

/* Fireworks: three burst points that launch, explode and fade along the strip. */
void effect_fireworks(PIXEL_HANDLE_T hdl, uint32_t step);

/* Static: render a per-LED fixed-colour buffer.
 * Call effect_static_set() / effect_static_clear() to change the buffer,
 * then switch to LED_EFFECT_STATIC so the task keeps rendering it. */
void effect_static(PIXEL_HANDLE_T hdl, uint32_t step);

/**
 * @brief Set one LED (or all LEDs) in the static colour buffer.
 *
 * @param idx   0-indexed LED number, or -1 to set all LEDs.
 * @param r     Red brightness 0–LED_MAX_BRIGHTNESS.
 * @param g     Green brightness 0–LED_MAX_BRIGHTNESS.
 * @param b     Blue brightness 0–LED_MAX_BRIGHTNESS.
 */
void effect_static_set(int idx, uint16_t r, uint16_t g, uint16_t b);

/** @brief Fill the entire static buffer with black (all off). */
void effect_static_clear(void);

/* White shooting-star: 3 white comets (8 LEDs each with tail) falling top→bottom. */
void effect_white_meteor(PIXEL_HANDLE_T hdl, uint32_t step);

#endif /* __LED_EFFECTS_H__ */
