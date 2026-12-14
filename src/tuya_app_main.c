/**
 * @file tuya_app_main.c
 * @brief 灯带消消乐 - TuyaOS 应用入口
 *
 * 硬件
 * ────
 *   WS2812B 96 灯灯带：5V / GND / DIN→P4（SPI1 MOSI）
 *   四键手柄：红 K3→P44，绿 K2→P45，黄 K1→P46，暂停→P43
 *
 *   展品版：手柄上第 4 个键（P43）原本空置，现在接成专用暂停键。
 *
 * 按键采集
 * ────────
 *   模块输出由它自己的上拉电阻决定，所以引脚配成「浮空输入」，
 *   上电时读一次当前电平作为空闲基准，之后与基准不同即视为按下。
 *   这样模块正接（按下为低）或反接（按下为高）都能正常工作。
 */

#include "tuya_iot.h"
#include "tal_api.h"
#include "tal_log.h"
#include "tal_thread.h"
#include "tal_mutex.h"
#include "tal_system.h"
#include "tkl_gpio.h"

#include "led_strip.h"
#include "led_config.h"
#include "game_mode.h"
#include "sound_fx.h"
#include "board_com_api.h"

/* ── 按键引脚 ───────────────────────────────────────────────────────────*/
#define GAME_BTN_RED     44
#define GAME_BTN_GREEN   45
#define GAME_BTN_YELLOW  46
#define GAME_BTN_PAUSE   43      /* 手柄第 4 个键：专用暂停 / 继续 */

/* ── 按键扫描任务 ───────────────────────────────────────────────────────*/
#define BTN_NUM              4
#define BTN_TASK_NAME        "btn_task"
#define BTN_TASK_PRI         THREAD_PRIO_4
#define BTN_TASK_STACK       2048
#define BTN_SCAN_MS          20
#define BTN_DEBOUNCE_TICKS   3      /* 3 × 20 ms = 60 ms 消抖 */

typedef struct {
    TUYA_GPIO_NUM_E   pin;
    TUYA_GPIO_LEVEL_E idle;      /* 上电时读到的空闲电平 */
    uint8_t           stable;    /* 消抖后的按下状态       */
    uint8_t           cnt;       /* 连续相同读数计数       */
    BULLET_COLOR_E    color;
} game_btn_t;

static game_btn_t s_btns[BTN_NUM] = {
    { .pin = (TUYA_GPIO_NUM_E)GAME_BTN_RED,    .color = COLOR_RED    },
    { .pin = (TUYA_GPIO_NUM_E)GAME_BTN_GREEN,  .color = COLOR_GREEN  },
    { .pin = (TUYA_GPIO_NUM_E)GAME_BTN_YELLOW, .color = COLOR_YELLOW },
    { .pin = (TUYA_GPIO_NUM_E)GAME_BTN_PAUSE,  .color = COLOR_NONE   },  /* 不发弹，只切暂停 */
};

static MUTEX_HANDLE s_game_mutex = NULL;

/* ── 按下处理 ───────────────────────────────────────────────────────────*/
static void button_press(BULLET_COLOR_E color)
{
    int vol_step = 0;           /* 0 = 不动音量，±1 = 减少/加大一档 */

    tal_mutex_lock(s_game_mutex);

    if (color == COLOR_NONE) {
        /* P43 专用暂停键：单击直接切换，不用长按，也不参与发射和音量。
         * 待机（未开局）时忽略 —— 那时本来就没在玩，切暂停只会让待机画面
         * 停住，反而像死机。 */
        if (game_mode_is_active()) {
            game_mode_set_paused(game_mode_is_paused() ? 0 : 1);
            PR_NOTICE("game: %s by P43", game_mode_is_paused() ? "PAUSED" : "RESUMED");
        }
    } else if (!game_mode_is_active()) {
        /* 未开局：任意颜色键开局，并切到游戏渲染 */
        led_strip_set_effect(LED_EFFECT_GAME);
        game_mode_start();
        PR_NOTICE("game: start by btn color=%d", (int)color);
    } else if (game_mode_is_paused()) {
        /* 暂停中：红加音量、黄减音量，绿色不动作。
         * 这块板子没有屏幕，音量只能靠听，所以一按就有一声提示音。 */
        if (color == COLOR_RED) {
            vol_step = 1;
        } else if (color == COLOR_YELLOW) {
            vol_step = -1;
        }
    } else {
        game_fire(color);
    }

    tal_mutex_unlock(s_game_mutex);

    /* 音频调用放到锁外：sound_fx 内部只改一个变量，但保持这个习惯，
     * 避免以后有人在这个函数里加阻塞调用又把渲染线程卡住。 */
    if (vol_step != 0) {
        sound_fx_volume_step(vol_step);
        PR_NOTICE("btn: volume step=%d lvl=%d", vol_step, sound_fx_volume_level());
    }
}

/* ── 暂停入口 ───────────────────────────────────────────────────────────
 *
 * 展品版有两个入口，互为备份：
 *
 *   P43 单击          首选。展台上观众多、讲解员随时要停画面，必须一键到位，
 *                     不能要求两只手同时按。
 *   红 + 黄 同时按住  保留。给没有 P43 手柄的旧套件（三键模块）用，
 *                     也是 P43 线接触不良时的兜底。
 *
 * 组合键的判定要点（顺序很重要）：
 *   1. 先各键消抖，只更新状态，不执行动作；
 *   2. 再判定组合。这样「同时按下」时，先完成消抖的那个键不会先发射一颗
 *      子弹再被判定成组合 —— 人手两指按下通常差几十毫秒，而消抖窗口是
 *      60 ms，等第一个键消抖完成时第二个键基本已经按住了；
 *   3. 组合按住期间直接 return，任何单键都不响应；
 *   4. 闩锁到完全松手才复位，避免按住不放反复切换暂停状态。
 *
 * 暂停态下三个颜色键的分工：
 *   红单击   音量 +1 档      黄单击   音量 -1 档
 *   红 + 黄  继续游戏        绿单击   无动作
 *   （P43 单击同样是继续游戏）
 *
 * 调音量是「暂停态专属」的动作。放在这里而不是常驻，是因为游戏中红/黄
 * 还是发射键，不能改；而暂停时游戏不需要发射，正好空出来给音量。
 */
#define BTN_IDX_RED       0
#define BTN_IDX_YELLOW    2
#define COMBO_CONFIRM_TICKS  2      /* 2 × 20 ms = 40 ms */

/* 暂停态下红/黄单击是调音量，而「红+黄」是恢复游戏，两者共用同样的物理
 * 动作，靠时间差区分。所以单击要先压几帧，等组合的判定窗口过去：
 *
 *   两指按下总会有几十毫秒先后差。如果先到的键立刻执行，就会「先调一档
 *   音量、再被判定成组合」，用户恢复游戏时会莫名其妙发现自己音量变了。
 *
 * 6 帧 = 120 ms，比组合确认的 40 ms 宽出一截，能容下两指 80 ms 的差异。
 * 暂停状态下本来就没有即时性要求，这点延迟感觉不出来。 */
#define BTN_SINGLE_GUARD_TICKS   6

static uint8_t s_combo_cnt     = 0;
static uint8_t s_combo_latched = 0;
static uint8_t s_hold_cnt[BTN_NUM] = {0};   /* 各键挂起待执行的次数 */
static uint8_t s_hold_wait     = 0;

static void button_toggle_pause(void)
{
    tal_mutex_lock(s_game_mutex);

    if (game_mode_is_active()) {
        uint8_t now = game_mode_is_paused() ? 0 : 1;
        game_mode_set_paused(now);
        PR_NOTICE("game: %s", now ? "PAUSED" : "RESUMED");
    }

    tal_mutex_unlock(s_game_mutex);
}

/* ── 按键初始化：浮空输入 + 记录空闲电平 ────────────────────────────────*/
static void buttons_init(void)
{
    TUYA_GPIO_BASE_CFG_T cfg = {
        .mode        = TUYA_GPIO_FLOATING,
        .direct      = TUYA_GPIO_INPUT,
        .level       = TUYA_GPIO_LEVEL_LOW,
        .status_keep = TUYA_GPIO_STATUS_NOT_KEEP,
        .drive_cap   = TUYA_GPIO_DRIVE_CAP_0,
    };

    for (int i = 0; i < BTN_NUM; i++) {
        OPERATE_RET rt = tkl_gpio_init(s_btns[i].pin, &cfg);

        TUYA_GPIO_LEVEL_E lv = TUYA_GPIO_LEVEL_LOW;
        tkl_gpio_read(s_btns[i].pin, &lv);

        s_btns[i].idle   = lv;
        s_btns[i].stable = 0;
        s_btns[i].cnt    = 0;

        /* 串口日志：idle=1 说明按键模块是反接的（按下变高） */
        PR_NOTICE("btn P%d init rt=%d idle_level=%d",
                  (int)s_btns[i].pin, rt, (int)lv);
    }
}

/* ── 按键扫描 ───────────────────────────────────────────────────────────*/
static void buttons_scan(void)
{
    uint8_t newly_pressed = 0;      /* bit i: 本帧该键刚从松开变为按下 */

    /* 1) 逐键消抖，只更新状态，先不执行任何动作 */
    for (int i = 0; i < BTN_NUM; i++) {
        TUYA_GPIO_LEVEL_E lv = TUYA_GPIO_LEVEL_LOW;

        if (tkl_gpio_read(s_btns[i].pin, &lv) != OPRT_OK) {
            continue;
        }

        uint8_t pressed = (lv != s_btns[i].idle) ? 1 : 0;

        if (pressed == s_btns[i].stable) {
            s_btns[i].cnt = 0;
            continue;
        }

        if (++s_btns[i].cnt < BTN_DEBOUNCE_TICKS) {
            continue;
        }

        s_btns[i].cnt    = 0;
        s_btns[i].stable = pressed;

        if (pressed) {
            newly_pressed |= (uint8_t)(1u << i);
        }
    }

    /* 2) 组合键优先：红 + 黄 同时按住 → 暂停/继续 */
    uint8_t combo_now = (s_btns[BTN_IDX_RED].stable &&
                         s_btns[BTN_IDX_YELLOW].stable) ? 1 : 0;

    if (combo_now) {
        if (!s_combo_latched && ++s_combo_cnt >= COMBO_CONFIRM_TICKS) {
            s_combo_latched = 1;
            s_combo_cnt     = 0;
            button_toggle_pause();
        }
        /* 组合成立：把还在等判定的单击直接丢弃，恢复游戏不该顺带改音量 */
        for (int i = 0; i < BTN_NUM; i++) {
            s_hold_cnt[i] = 0;
        }
        s_hold_wait = 0;
        return;             /* 组合按住期间不响应任何单键 */
    }

    s_combo_latched = 0;
    s_combo_cnt     = 0;

    /* 3) 暂停态下的红/黄先挂起，等组合判定窗口过去（见 BTN_SINGLE_GUARD_TICKS）
     *
     * 用「次数」而不是「标志位」：想从第 8 档连按到第 10 档时，两下之间的
     * 间隔可能短于挂起窗口，按标志位只会记一次，中间那一档就丢了。 */
    if (newly_pressed && game_mode_is_paused()) {
        uint8_t vol_keys = (uint8_t)((1u << BTN_IDX_RED) | (1u << BTN_IDX_YELLOW));
        uint8_t hit      = (uint8_t)(newly_pressed & vol_keys);

        if (hit) {
            for (int i = 0; i < BTN_NUM; i++) {
                if ((hit & (1u << i)) && s_hold_cnt[i] < 8) {
                    s_hold_cnt[i]++;
                }
            }
            s_hold_wait   = BTN_SINGLE_GUARD_TICKS;
            newly_pressed = (uint8_t)(newly_pressed & ~hit);
        }
    }

    /* 4) 单键动作 */
    for (int i = 0; i < BTN_NUM; i++) {
        if (newly_pressed & (1u << i)) {
            button_press(s_btns[i].color);
        }
    }

    /* 5) 挂起的调音量按键到点执行（每帧减一，归零那一帧按次数全部执行） */
    if (s_hold_wait > 0) {
        if (--s_hold_wait == 0) {
            for (int i = 0; i < BTN_NUM; i++) {
                while (s_hold_cnt[i] > 0) {
                    s_hold_cnt[i]--;
                    button_press(s_btns[i].color);
                }
            }
        }
    }
}

static void btn_task(void *arg)
{
    (void)arg;

    for (;;) {
        tal_system_sleep(BTN_SCAN_MS);
        buttons_scan();
    }
}

/* ── 板级硬件注册 ───────────────────────────────────────────────────────
 *
 * 这版 SDK 的 main() 直接调用 tuya_app_main()，没有经过 tuya_iot_init()，
 * 所以板级外设（音频 codec / 板载按键 / 指示灯）必须由应用自己注册。
 * 不调 board_register_hardware()，音频 codec 就不会注册，
 * ai_audio_player_init() 拿不到设备 —— 表现就是完全没有音效。
 *
 * CORE 板级注册占用的引脚：用户按键 GPIO29、指示灯 GPIO9、喇叭使能 GPIO39，
 * 和我们用的色键 P44/P45/P46、灯带 SPI1 MOSI(P4) 都不冲突。
 * （1.0.0 曾按 TUYA_T5AI_BOARD 编译，对应 P12/P1/P28；2026-11-12 已切
 *  TUYA_T5AI_CORE，脚位与实物一致。板级注册函数实际为空，codec 由
 *  sound_fx.c 自行注册，详见该文件注释。）
 */
static void board_hw_register(void)
{
    OPERATE_RET ret = board_register_hardware();
    if (ret != OPRT_OK) {
        PR_WARN("board_register_hardware failed: %d", ret);
    } else {
        PR_NOTICE("board hardware registered");
    }
}

/* ── 应用入口 ───────────────────────────────────────────────────────────*/
void tuya_app_main(void)
{
    PR_NOTICE("LED tile matching (96 LED / R-G-Y) starting...");

    /* 0. 板级外设注册（音频 codec 靠它注册，否则没声音） */
    board_hw_register();

    /* 1. 灯带 */
    OPERATE_RET ret = led_strip_init();
    if (ret != OPRT_OK) {
        PR_ERR("LED strip init failed: %d", ret);
        return;
    }

    /* 2. 互斥量 */
    ret = tal_mutex_create_init(&s_game_mutex);
    if (ret != OPRT_OK) {
        PR_ERR("Mutex create failed: %d", ret);
        return;
    }

    /* 3. 游戏状态 */
    game_mode_init();

    /* 4. 按键 */
    buttons_init();

    /* 5. 灯带动画任务 */
    ret = led_strip_start();
    if (ret != OPRT_OK) {
        PR_ERR("LED strip start failed: %d", ret);
        return;
    }

    /* 6. 按键扫描任务 */
    THREAD_HANDLE btn_thread = NULL;
    THREAD_CFG_T  btn_cfg    = {
        .stackDepth = BTN_TASK_STACK,
        .priority   = BTN_TASK_PRI,
        .thrdname   = BTN_TASK_NAME,
    };
    ret = tal_thread_create_and_start(&btn_thread, NULL, NULL,
                                      btn_task, NULL, &btn_cfg);
    if (ret != OPRT_OK) {
        PR_ERR("Button task start failed: %d", ret);
        return;
    }

    /* 7. 待机效果 */
    led_strip_set_effect(LED_EFFECT_RAINBOW);

    /* 8. 音效任务（音频初始化在任务内完成，卡住也不影响游戏） */
    sound_fx_init();

    PR_NOTICE("LED tile matching initialized (%d LEDs)", LED_COUNT);
}
