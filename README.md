# 灯带消消乐（Tuya T5AI-CORE）

基于 Tuya T5 开发板的实体灯带互动游戏：96 颗 WS2812 灯带当战场，红/绿/黄三个按键发射同色子弹，底部同色三连即消除。

## 本仓库包含两个版本

| 目录 | 版本 | 说明 |
|---|---|---|
| **仓库根** | **v1.1.0 离线版** | 全部逻辑与音效在板端本地运行，**不依赖网络、不接 AI 语音**，上电即可玩。 |
| **[`ai/`](ai/)** | **v1.2.0 AI 对话版** | 接入涂鸦 AI Agent：暂停时喊「你好涂鸦」即可联网对话，还能用对话改游戏难度和规则。 |

两版**硬件接线完全相同**，可共用同一块板子、同一根灯带。展厅/课堂建议用离线版兜底（不依赖网络），联网环境用 AI 版做互动。

> 下面的内容默认描述**离线版**。AI 版的接线/玩法/编译/烧录/授权/修复说明见 [`ai/README.md`](ai/README.md)。

- 开发板：T5AI-CORE DevKit（T5-E1，板面丝印 `T5AI-CORE_0101`，按键标 `USER-P29`）
- SDK：TuyaOpen（TuyaOS 3.x 平台，`tos.py` 构建）
- 灯带：5V WS2812 96 灯 / 1 米

## 硬件与接线

| 部件 | 接线 |
|---|---|
| 灯带 5V / GND | 板子 5V / GND |
| 灯带 DIN | **P4**（SPI1 MOSI） |
| 按键 K3 红 | **P44** |
| 按键 K2 绿 | **P45** |
| 按键 K1 黄 | **P46** |
| 喇叭 | 板载 `+`/`-` 2pin 座，**无源喇叭** 4Ω/8Ω |

灯带 DIN 一端是 LED 0（玩家发射位），安装时**接头朝下、尾巴朝上**，否则画面上下颠倒。

> 功放使能脚：核心板为 **P39**（标准 T5AI-BOARD 才是 P28），详见 `docs/改动说明-CORE板型.md`。

## 玩法

| 状态 | 红 | 绿 | 黄 | 红+黄 |
|---|---|---|---|---|
| 未开局 | 开局 | 开局 | 开局 | — |
| 游戏中 | 发射红色子弹 | 发射绿色子弹 | 发射黄色子弹 | 暂停 |
| 暂停中 | 音量 +1 档 | — | 音量 −1 档 | 继续 |

同色三连消除、连续消除加命、9 连触发紫色激光、8 条命通关。完整规则见 `docs/游戏规则与玩法.md`。

## 编译与烧录

工程按 TuyaOpen 应用目录组织（`CMakeLists.txt` / `app_default.config` / `src/`），放回 TuyaOpen 工作区后：

```bash
# 在 TuyaOpen 工程根目录
tos.py build
```

烧录使用 `tyutool_cli`（或 TuyaOpenIDE 一键下载）。首次运行需授权码，按 Tuya 开发者平台的预登记流程处理。

已编译固件：`firmware/led-tile-matching_QIO_1.1.0.bin`。

## 目录结构

```
.
├── CMakeLists.txt              # 应用构建脚本
├── app_default.config          # 工程配置（板型 / SPI / WS2812 / 音频 AEC）
├── config/T5AI_CORE.config     # 核心板配置
├── src/
│   ├── tuya_app_main.c         # 入口、任务编排
│   ├── game_mode.c/.h          # 游戏状态机与判定
│   ├── led_strip.c/.h          # WS2812 驱动与动画任务
│   ├── led_effects.c/.h        # 各种灯效
│   ├── led_config.h            # 灯数 / 亮度 / 时序等硬件参数
│   ├── hw_event.c/.h           # 按键事件
│   └── sound_fx.c, game_sounds*.c  # 音效播放与音频数据
├── ai/                         # ★ AI 对话版 v1.2.0（独立完整工程 + 固件 + 修复说明）
├── docs/                       # 改动说明、玩法规则
└── firmware/                   # 预编译固件
```

## 适配自己的硬件

只改 `src/led_config.h`：

- `LED_COUNT`：灯珠实际数量（本套材料 96）
- `LED_SPI_PORT`：数据线所在 SPI 口（默认 SPI1 → P4）
- `LED_MAX_BRIGHTNESS`：默认 50/1000（约 5%）。96 颗全白满载约 5.7A，会拉垮 USB 口，演示最高建议 100

## 来源与改动

灯带消消乐的原始开源工程：[gitee.com/Dre2025/led-tile-matching](https://gitee.com/Dre2025/led-tile-matching)。
本仓库为面向 T5AI-CORE 核心板与红绿黄按键的适配版本，主要改动（灯数 150→96、第三色蓝→黄、核心板功放脚 P39、暂停/音量、音效直通底层等）记录在 `docs/改动说明-CORE板型.md`。
