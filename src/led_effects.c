/**
 * @file led_effects.c
 * @brief WS2812 LED visual effect implementations.
 *
 * Each effect is a pure render function: it receives the device handle and
 * the current tick count, writes to the frame buffer, then returns WITHOUT
 * calling tdl_pixel_dev_refresh().  The refresh is the caller's (led_task)
 * responsibility so that overlays (AI indicator, spectrum) can be applied
 * before the final hardware flush.
 *
 * Exception: effect_off() writes black only on step 0 and does nothing on
 * subsequent ticks; the caller (led_task) handles the refresh there too.
 *
 * How to add a new effect
 * ───────────────────────
 *   1. Declare it in led_effects.h.
 *   2. Implement it here (follow the pattern of the existing functions).
 *   3. Add an enum value in led_strip.h.
 *   4. Add a case in the switch in led_strip.c → led_task().
 */

#include "led_effects.h"
#include "led_config.h"
#include "tdl_pixel_color_manage.h"   /* tdl_pixel_set_single_color_all / _single */

/* ── Internal helper ────────────────────────────────────────────────────
 *
 * Writes black to every LED.  Does NOT flush to hardware — the caller does
 * the flush after any overlays are applied.
 */
static void strip_clear_buf(PIXEL_HANDLE_T hdl)
{
    PIXEL_COLOR_T black = {0};
    tdl_pixel_set_single_color_all(hdl, &black);
}

/* ══ effect_off ══════════════════════════════════════════════════════════
 *
 * Turns every LED off.
 * Buffer write happens only on step 0 to avoid redundant bus traffic.
 */
void effect_off(PIXEL_HANDLE_T hdl, uint32_t step)
{
    if (step == 0) {
        strip_clear_buf(hdl);
    }
}

/* ══ effect_comet ════════════════════════════════════════════════════════
 *
 * A 4-LED green comet sweeps from LED 0 toward LED (LED_COUNT-1).
 *
 * Brightness per segment (head → tail): capped at LED_MAX_BRIGHTNESS.
 *   100 % / 50 % / 20 % / 5 % of LED_MAX_BRIGHTNESS
 *
 * Cycle length = LED_COUNT + LED_COMET_LEN - 1 ticks so the tail exits the
 * strip completely before the head re-enters, giving a clean dark gap.
 */

/* Segment brightness table: index 0 = head, last index = tail tip. */
static const uint16_t s_comet_brightness[LED_COMET_LEN] = {
    LED_MAX_BRIGHTNESS,              /* head:    100 % */
    LED_MAX_BRIGHTNESS * 50 / 100,  /* tail -1:  50 % */
    LED_MAX_BRIGHTNESS * 20 / 100,  /* tail -2:  20 % */
    LED_MAX_BRIGHTNESS *  5 / 100,  /* tail -3:   5 % */
};

#define COMET_CYCLE  (LED_COUNT + LED_COMET_LEN - 1)

void effect_comet(PIXEL_HANDLE_T hdl, uint32_t step)
{
    PIXEL_COLOR_T color = {0};

    int head = (int)(step % COMET_CYCLE);

    tdl_pixel_set_single_color_all(hdl, &color);

    for (int seg = 0; seg < LED_COMET_LEN; seg++) {
        int idx = head - seg;
        if (idx < 0)          break;
        if (idx >= LED_COUNT) continue;

        color.red   = 0;
        color.green = s_comet_brightness[seg];
        color.blue  = 0;
        tdl_pixel_set_single_color(hdl, (uint32_t)idx, 1, &color);
    }
    /* No refresh here — led_task calls tdl_pixel_dev_refresh() after overlays */
}

/* ── Shared HSV→RGB helper ──────────────────────────────────────────────
 *
 * Converts a hue (0–359) at full saturation to PIXEL_COLOR_T.
 * Output is scaled to LED_MAX_BRIGHTNESS (not the full 0–1000 range).
 */
static void hsv_to_pixel(uint32_t hue, PIXEL_COLOR_T *c)
{
    uint32_t h      = hue % 360;
    uint32_t region = h / 60;
    uint32_t frac   = (h % 60) * 1000 / 60;
    uint32_t q      = 1000 - frac;
    uint32_t t      = frac;

    uint32_t r = 0, g = 0, b = 0;
    c->cold = 0;
    c->warm = 0;
    switch (region) {
        case 0: r = 1000; g = t;    b = 0;    break;
        case 1: r = q;    g = 1000; b = 0;    break;
        case 2: r = 0;    g = 1000; b = t;    break;
        case 3: r = 0;    g = q;    b = 1000; break;
        case 4: r = t;    g = 0;    b = 1000; break;
        case 5: r = 1000; g = 0;    b = q;    break;
        default: break;
    }
    /* Scale to LED_MAX_BRIGHTNESS */
    c->red   = (uint16_t)(r * LED_MAX_BRIGHTNESS / 1000);
    c->green = (uint16_t)(g * LED_MAX_BRIGHTNESS / 1000);
    c->blue  = (uint16_t)(b * LED_MAX_BRIGHTNESS / 1000);
}

/* ══ effect_breathe ══════════════════════════════════════════════════════
 *
 * All LEDs fade in and out as a white triangle wave.
 * Peak brightness = LED_MAX_BRIGHTNESS.
 */
void effect_breathe(PIXEL_HANDLE_T hdl, uint32_t step)
{
    uint32_t period = LED_BREATHE_PERIOD;
    uint32_t phase  = step % period;
    uint32_t bri;

    if (phase < period / 2) {
        bri = (phase * LED_MAX_BRIGHTNESS) / (period / 2);
    } else {
        bri = ((period - phase) * LED_MAX_BRIGHTNESS) / (period / 2);
    }

    PIXEL_COLOR_T color = {.red = (uint16_t)bri,
                           .green = (uint16_t)bri,
                           .blue  = (uint16_t)bri};
    tdl_pixel_set_single_color_all(hdl, &color);
    /* No refresh here */
}

/* ══ effect_running ══════════════════════════════════════════════════════
 *
 * LED_RUNNING_COUNT coloured comets (red, green, blue) run simultaneously.
 * Reuses the comet tail-brightness table and COMET_CYCLE length.
 */
void effect_running(PIXEL_HANDLE_T hdl, uint32_t step)
{
    PIXEL_COLOR_T color = {0};
    tdl_pixel_set_single_color_all(hdl, &color);

    for (int c = 0; c < LED_RUNNING_COUNT; c++) {
        uint32_t offset = (uint32_t)c * COMET_CYCLE / LED_RUNNING_COUNT;
        int      head   = (int)((step + offset) % COMET_CYCLE);

        for (int seg = 0; seg < LED_COMET_LEN; seg++) {
            int idx = head - seg;
            if (idx < 0)          break;
            if (idx >= LED_COUNT) continue;

            uint16_t bri = s_comet_brightness[seg];
            color.red   = 0;
            color.green = 0;
            color.blue  = 0;
            switch (c % 3) {
                case 0: color.red   = bri; break;
                case 1: color.green = bri; break;
                case 2: color.blue  = bri; break;
            }
            tdl_pixel_set_single_color(hdl, (uint32_t)idx, 1, &color);
        }
    }
    /* No refresh here */
}

/* ══ effect_strobe ═══════════════════════════════════════════════════════
 *
 * Rapid colour-jump strobe.  Cycles through 7 colours at LED_MAX_BRIGHTNESS.
 * One colour lasts 2 ticks (60 ms), dark frame 1 tick.
 */
void effect_strobe(PIXEL_HANDLE_T hdl, uint32_t step)
{
    static const PIXEL_COLOR_T s_colors[7] = {
        {.red = LED_MAX_BRIGHTNESS, .green = 0,                  .blue = 0                 },
        {.red = 0,                  .green = LED_MAX_BRIGHTNESS, .blue = 0                 },
        {.red = 0,                  .green = 0,                  .blue = LED_MAX_BRIGHTNESS},
        {.red = LED_MAX_BRIGHTNESS, .green = LED_MAX_BRIGHTNESS, .blue = 0                 },
        {.red = 0,                  .green = LED_MAX_BRIGHTNESS, .blue = LED_MAX_BRIGHTNESS},
        {.red = LED_MAX_BRIGHTNESS, .green = 0,                  .blue = LED_MAX_BRIGHTNESS},
        {.red = LED_MAX_BRIGHTNESS * 7 / 10, .green = LED_MAX_BRIGHTNESS * 7 / 10,
         .blue = LED_MAX_BRIGHTNESS * 7 / 10},                                /* white     */
    };

    PIXEL_COLOR_T c;
    if ((step % 3) == 2) {
        c.red = 0; c.green = 0; c.blue = 0; c.cold = 0; c.warm = 0;
    } else {
        c = s_colors[(step / 3) % 7];
    }
    tdl_pixel_set_single_color_all(hdl, &c);
    /* No refresh here */
}

/* ══ effect_rainbow ══════════════════════════════════════════════════════
 *
 * Classic WS2812 rainbow: each LED receives a unique hue, pattern rotates.
 */
void effect_rainbow(PIXEL_HANDLE_T hdl, uint32_t step)
{
    uint32_t hue_base = (step * LED_RAINBOW_SPEED) % 360;

    for (int i = 0; i < LED_COUNT; i++) {
        uint32_t     hue = (hue_base + (uint32_t)i * 360 / LED_COUNT) % 360;
        PIXEL_COLOR_T c  = {0};
        hsv_to_pixel(hue, &c);
        tdl_pixel_set_single_color(hdl, (uint32_t)i, 1, &c);
    }
    /* No refresh here */
}

/* ══ effect_gradient ═════════════════════════════════════════════════════
 *
 * All LEDs show the same colour, slowly cycling through the full spectrum.
 */
void effect_gradient(PIXEL_HANDLE_T hdl, uint32_t step)
{
    uint32_t      hue = (step * 2) % 360;
    PIXEL_COLOR_T c   = {0};
    hsv_to_pixel(hue, &c);
    tdl_pixel_set_single_color_all(hdl, &c);
    /* No refresh here */
}

/* ══ effect_meteor ════════════════════════════════════════════════════════
 *
 * 4 coloured meteors fall from the top (index LED_COUNT-1) toward 0.
 * Each meteor has a 6-LED fading tail trailing behind it (at higher indices).
 * Hue rotates each cycle so the colour scheme changes over time.
 */
#define METEOR_COUNT   4
#define METEOR_TAIL    6
#define METEOR_CYCLE   (LED_COUNT + METEOR_TAIL)

static const uint16_t s_meteor_bri[METEOR_TAIL + 1] = {
    /* head  → tail tip */
    (uint16_t)(LED_MAX_BRIGHTNESS),
    (uint16_t)(LED_MAX_BRIGHTNESS * 70 / 100),
    (uint16_t)(LED_MAX_BRIGHTNESS * 40 / 100),
    (uint16_t)(LED_MAX_BRIGHTNESS * 20 / 100),
    (uint16_t)(LED_MAX_BRIGHTNESS *  8 / 100),
    (uint16_t)(LED_MAX_BRIGHTNESS *  2 / 100),
    0,
};

void effect_meteor(PIXEL_HANDLE_T hdl, uint32_t step)
{
    strip_clear_buf(hdl);

    for (int m = 0; m < METEOR_COUNT; m++) {
        uint32_t offset     = (uint32_t)m * METEOR_CYCLE / METEOR_COUNT;
        uint32_t phase      = (step + offset) % METEOR_CYCLE;
        uint32_t cycle_num  = (step + offset) / METEOR_CYCLE;

        /* Head falls from (LED_COUNT-1) downward; tail trails at higher indices */
        int head = (LED_COUNT - 1) - (int)phase;

        uint32_t      hue    = (m * 90u + cycle_num * 47u) % 360u;
        PIXEL_COLOR_T base_c = {0};
        hsv_to_pixel(hue, &base_c);

        for (int t = 0; t <= METEOR_TAIL; t++) {
            int idx = head + t;
            if (idx < 0 || idx >= LED_COUNT) continue;

            uint16_t bri = s_meteor_bri[t];
            PIXEL_COLOR_T c = {
                .red   = (uint16_t)((uint32_t)base_c.red   * bri / LED_MAX_BRIGHTNESS),
                .green = (uint16_t)((uint32_t)base_c.green * bri / LED_MAX_BRIGHTNESS),
                .blue  = (uint16_t)((uint32_t)base_c.blue  * bri / LED_MAX_BRIGHTNESS),
                .cold  = 0,
                .warm  = 0,
            };
            tdl_pixel_set_single_color(hdl, (uint32_t)idx, 1, &c);
        }
    }
    /* No refresh here */
}

/* ══ effect_fireworks ════════════════════════════════════════════════════
 *
 * 3 fireworks at fixed centres along the strip (≈ 1/6, 3/6, 5/6 positions).
 * Each cycle: rocket rises from 0 → centre, then an expanding burst fades.
 * Hue rotates each cycle for colour variety.
 */
#define FW_COUNT       3
#define FW_PERIOD     90   /* total ticks per firework cycle                 */
#define FW_LAUNCH_END 20   /* rocket finishes rising (ticks 0-19)            */
#define FW_FADE_END   75   /* explosion fully gone (ticks 20-74)             */

/* 三个爆点按灯带长度等比摆放（96 灯 → 16 / 48 / 80），
 * 原来写死 {25,75,125} 是按 150 灯算的。 */
static const int s_fw_centers[FW_COUNT] = {
    LED_COUNT / 6, LED_COUNT / 2, LED_COUNT * 5 / 6
};

void effect_fireworks(PIXEL_HANDLE_T hdl, uint32_t step)
{
    strip_clear_buf(hdl);

    for (int f = 0; f < FW_COUNT; f++) {
        uint32_t offset    = (uint32_t)f * FW_PERIOD / FW_COUNT;  /* 0, 30, 60 */
        uint32_t phase     = (step + offset) % FW_PERIOD;
        uint32_t cycle_num = (step + offset) / FW_PERIOD;
        int      center    = s_fw_centers[f];

        uint32_t      hue    = (uint32_t)(f * 120 + cycle_num * 73) % 360u;
        PIXEL_COLOR_T base_c = {0};
        hsv_to_pixel(hue, &base_c);

        if (phase < (uint32_t)FW_LAUNCH_END) {
            /* Rocket: single bright LED rising from 0 toward centre */
            int pos = (int)(phase * (uint32_t)center / (uint32_t)FW_LAUNCH_END);
            if (pos >= 0 && pos < LED_COUNT) {
                tdl_pixel_set_single_color(hdl, (uint32_t)pos, 1, &base_c);
            }
        } else if (phase < (uint32_t)FW_FADE_END) {
            /* Explosion: burst expands from centre, fading over time */
            uint32_t ep   = phase - (uint32_t)FW_LAUNCH_END;
            uint32_t emax = (uint32_t)(FW_FADE_END - FW_LAUNCH_END);

            /* Radius grows toward LED_COUNT/4 */
            int radius = (int)(ep * (uint32_t)(LED_COUNT / 4) / emax);

            /* Overall brightness fades to zero as phase → FW_FADE_END */
            uint16_t fade = (uint16_t)((emax - ep) * LED_MAX_BRIGHTNESS / emax);

            for (int r = 0; r <= radius; r++) {
                /* Inner sparks brighter than outer sparks */
                uint16_t inner = (radius > 0)
                    ? (uint16_t)((uint32_t)(radius - r) * LED_MAX_BRIGHTNESS / (uint32_t)radius)
                    : (uint16_t)LED_MAX_BRIGHTNESS;
                uint16_t bri = (uint16_t)((uint32_t)inner * fade / LED_MAX_BRIGHTNESS);

                PIXEL_COLOR_T fc = {
                    .red   = (uint16_t)((uint32_t)base_c.red   * bri / LED_MAX_BRIGHTNESS),
                    .green = (uint16_t)((uint32_t)base_c.green * bri / LED_MAX_BRIGHTNESS),
                    .blue  = (uint16_t)((uint32_t)base_c.blue  * bri / LED_MAX_BRIGHTNESS),
                    .cold  = 0,
                    .warm  = 0,
                };

                int idx_r = center + r;
                int idx_l = center - r;
                if (idx_r < LED_COUNT)
                    tdl_pixel_set_single_color(hdl, (uint32_t)idx_r, 1, &fc);
                if (idx_l >= 0 && idx_l != idx_r)
                    tdl_pixel_set_single_color(hdl, (uint32_t)idx_l, 1, &fc);
            }
        }
        /* else: dark gap between bursts */
    }
    /* No refresh here */
}

/* ══ effect_white_meteor ══════════════════════════════════════════════════
 *
 * 3 white shooting-star comets fall from LED_COUNT-1 toward LED 0.
 * Each comet has 8 total LEDs: 1 bright head + 7 fading tail segments.
 * The three comets are evenly staggered so all three are always visible.
 */
#define WM_COUNT   3
#define WM_TAIL    7    /* tail length; head + WM_TAIL = 8 LEDs total */
#define WM_CYCLE   (LED_COUNT + WM_TAIL)

static const uint16_t s_wm_bri[WM_TAIL + 1] = {
    (uint16_t)(LED_MAX_BRIGHTNESS),              /* head:   100 % */
    (uint16_t)(LED_MAX_BRIGHTNESS * 70 / 100),  /* tail 1:  70 % */
    (uint16_t)(LED_MAX_BRIGHTNESS * 45 / 100),  /* tail 2:  45 % */
    (uint16_t)(LED_MAX_BRIGHTNESS * 25 / 100),  /* tail 3:  25 % */
    (uint16_t)(LED_MAX_BRIGHTNESS * 12 / 100),  /* tail 4:  12 % */
    (uint16_t)(LED_MAX_BRIGHTNESS *  5 / 100),  /* tail 5:   5 % */
    (uint16_t)(LED_MAX_BRIGHTNESS *  2 / 100),  /* tail 6:   2 % */
    0,                                           /* tail 7:   0 % */
};

void effect_white_meteor(PIXEL_HANDLE_T hdl, uint32_t step)
{
    strip_clear_buf(hdl);

    for (int m = 0; m < WM_COUNT; m++) {
        uint32_t offset = (uint32_t)m * WM_CYCLE / WM_COUNT;
        uint32_t phase  = (step + offset) % WM_CYCLE;

        int head = (LED_COUNT - 1) - (int)phase;

        for (int t = 0; t <= WM_TAIL; t++) {
            int idx = head + t;   /* tail trails at higher indices */
            if (idx < 0 || idx >= LED_COUNT) continue;

            uint16_t      bri = s_wm_bri[t];
            PIXEL_COLOR_T c   = {
                .red   = bri,
                .green = bri,
                .blue  = bri,
                .cold  = 0,
                .warm  = 0,
            };
            tdl_pixel_set_single_color(hdl, (uint32_t)idx, 1, &c);
        }
    }
    /* No refresh here */
}

/* ══ effect_static ═══════════════════════════════════════════════════════
 *
 * Renders a fixed per-LED colour buffer.
 * Set colours via effect_static_set() before or after switching to this
 * effect — led_task re-renders the buffer every tick.
 */
static PIXEL_COLOR_T s_static_buf[LED_COUNT];   /* zero-init by C runtime */

void effect_static_clear(void)
{
    for (int i = 0; i < LED_COUNT; i++) {
        s_static_buf[i].red = s_static_buf[i].green = s_static_buf[i].blue = 0;
        s_static_buf[i].cold = s_static_buf[i].warm = 0;
    }
}

void effect_static_set(int idx, uint16_t r, uint16_t g, uint16_t b)
{
    if (idx < 0) {
        for (int i = 0; i < LED_COUNT; i++) {
            s_static_buf[i].red = r; s_static_buf[i].green = g;
            s_static_buf[i].blue = b;
            s_static_buf[i].cold = s_static_buf[i].warm = 0;
        }
    } else if (idx < LED_COUNT) {
        s_static_buf[idx].red = r; s_static_buf[idx].green = g;
        s_static_buf[idx].blue = b;
        s_static_buf[idx].cold = s_static_buf[idx].warm = 0;
    }
}

void effect_static(PIXEL_HANDLE_T hdl, uint32_t step)
{
    (void)step;
    for (int i = 0; i < LED_COUNT; i++) {
        tdl_pixel_set_single_color(hdl, (uint32_t)i, 1, &s_static_buf[i]);
    }
    /* No refresh here */
}
