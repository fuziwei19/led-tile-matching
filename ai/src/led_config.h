/**
 * @file led_config.h
 * @brief WS2812 LED strip — hardware and tuning parameters.
 *
 * This is the ONLY file that needs editing when adapting the LED module
 * to different hardware (different pin, LED count, timing, etc.).
 * All other led/ files read their constants from here.
 */

#ifndef __LED_CONFIG_H__
#define __LED_CONFIG_H__

/* ── Hardware ───────────────────────────────────────────────────────────
 *
 * SPI port that drives the WS2812 data line.
 *
 * On Tuya T5AI / BK7258:
 *   SPI1 MOSI = GPIO_4 = board label P4  (see spi_ll.h: SPI1_LL_MOSI_PIN)
 *   SPI0 MOSI = GPIO_16 / GPIO_46
 *
 * To move the data line to a different pin, change LED_SPI_PORT to the
 * SPI port whose default MOSI pin matches the desired GPIO.
 */
#define LED_SPI_PORT          TUYA_SPI_NUM_1

/* Total number of WS2812 LEDs wired in the strip.
 *
 * 本套材料用的是「5V 2812 黑板滴胶 96 灯 - 1 米」灯带 → 96 颗。
 * 原版默认 150，直接烧原厂固件会出现：下落子弹在 LED 149 出生（看不见），
 * 要等 4~5 秒才“凭空”出现在可见区域顶部，节奏全乱。
 * 换灯带后务必改成实际灯珠数（数一遍接头到尾巴的灯珠个数）。 */
#define LED_COUNT             96

/* Physical byte order on the WS2812 data wire.
 * WS2812 expects GRB (Green byte first, then Red, then Blue).
 * The driver reorders outgoing bytes automatically. */
#define LED_COLOR_ORDER       GRB_ORDER

/* Color value range used when setting pixel brightness.
 * 1000  →  values 0–1000 represent 0–100 % brightness. */
#define LED_COLOR_RESOLUTION  1000

/* ── Animation timing ───────────────────────────────────────────────────
 *
 * Milliseconds between animation ticks.
 * 30 ms ≈ 33 fps — smooth for most effects, low CPU load.
 */
#define LED_STEP_MS           30

/* ── Effect parameters ──────────────────────────────────────────────────
 *
 * LED_COMET_LEN: number of LEDs in the comet (head + tail segments).
 * Increase for a longer tail; must be ≥ 1.
 */
#define LED_COMET_LEN         4

/* Breathe effect: steps for one full dim→bright→dim cycle.
 * 60 steps × 30 ms = 1.8 s per breath. */
#define LED_BREATHE_PERIOD   60

/* Rainbow effect: hue degrees advanced per animation tick.
 * 3 °/tick × 30 ms = ~4 s for a full 360° sweep. */
#define LED_RAINBOW_SPEED     3

/* Running-lights effect: number of coloured comets in flight simultaneously. */
#define LED_RUNNING_COUNT     3

/* Scene mode: milliseconds before cycling to the next ambient effect. */
#define LED_SCENE_CYCLE_MS 5000

/* Maximum per-channel brightness (0–LED_COLOR_RESOLUTION).
 * 50 / 1000 = 5 % — reduces eye strain on battery-powered hardware. */
#define LED_MAX_BRIGHTNESS  50

/* ── RTOS task ──────────────────────────────────────────────────────────
 *
 * The animation runs in a dedicated low-priority background thread.
 * Increase LED_TASK_STACK_SIZE if a complex effect causes stack overflow.
 */
#define LED_TASK_STACK_SIZE   4096
#define LED_TASK_PRIORITY     THREAD_PRIO_4
#define LED_TASK_NAME         "led_task"

#endif /* __LED_CONFIG_H__ */
