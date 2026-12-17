# 灯带消消乐 · AI 对话版 v1.2.0（Tuya T5AI-CORE）

> 仓库根目录是**离线版 v1.1.0**（烧完即玩，不联网、不接 AI）。
> 本目录是 **AI 对话版 v1.2.0**：在离线版基础上接入涂鸦 AI Agent，**暂停时喊「你好涂鸦」即可联网对话**，还能用对话直接改游戏难度和规则。

- 固件版本：v1.2.0（AI 对话版）
- 开发板：T5AI-CORE DevKit（T5-E1，板面丝印 `T5AI-CORE_0101`）
- SDK：TuyaOpen（TuyaOS 3.x 平台，`tos.py` 构建）
- 灯带：5V WS2812 96 灯 / 1 米
- 硬件接线：**与离线版完全一致**，见下方

---

## 一、两版对比

| | 离线版 v1.1.0（仓库根） | AI 对话版 v1.2.0（本目录） |
|---|---|---|
| 固件（QIO） | 3.6 MB | 4.3 MB |
| 需要联网 | 否 | **是**（WiFi 配网 + 授权码 + 涂鸦云） |
| 语音 | 无 | 唤醒词「你好涂鸦」+ 联网对话 |
| 对话改规则 | 无 | **可以**（难度 / 预设 / 控制 / 灯效） |
| 唤醒词何时可用 | — | **仅暂停态**；游戏进行中喊词不打断 |
| 上手成本 | 烧完就玩 | 烧录 → 写授权码 → 配网 → 联网 |

**推荐**：展厅/课堂先用离线版兜底（不依赖网络），联网环境用本版做 AI 互动。

---

## 二、硬件与接线

| 部件 | 接线 |
|---|---|
| 灯带 5V / GND | 板子 5V / GND |
| 灯带 DIN | **P4**（SPI1 MOSI） |
| 按键 K3 红 | **P44** |
| 按键 K2 绿 | **P45** |
| 按键 K1 黄 | **P46** |
| 喇叭 | 板载 `+`/`-` 2pin 座，**无源喇叭** 4Ω/8Ω |

灯带 DIN 一端是 LED 0（玩家发射位），安装时**接头朝下、尾巴朝上**，否则画面上下颠倒。

> 功放使能脚：核心板为 **P39**（标准 T5AI-BOARD 才是 P28），详见仓库根 `docs/改动说明-CORE板型.md`。

---

## 三、玩法与按键

| 状态 | 红 P44 | 绿 P45 | 黄 P46 | 红+黄 |
|---|---|---|---|---|
| 未开局 | 开局 | 开局 | 开局 | — |
| 游戏中 | 发射红色子弹 | 发射绿色子弹 | 发射黄色子弹 | 暂停 |
| 暂停中 | 音量 +1 档 | **进入 AI 对话** | 音量 −1 档 | 继续 |

**AI 交互入口有两个，互为兜底**：

1. **喊「你好涂鸦」** —— 仅在暂停态生效
2. **按绿键 P45** —— 物理兜底，不依赖唤醒词引擎

游戏进行中喊唤醒词**完全无反应**（不打断游戏、不暂停）——这是刻意设计，防止误唤醒。

同色三连消除、连续消除加命、9 连触发紫色激光、8 条命通关。完整规则见 `docs/游戏规则与玩法.md`。

---

## 四、AI 对话能做什么

设备把游戏注册成 **MCP 硬件技能**，云端大模型可以通过 6 个工具直接操控板子：

| MCP 工具 | 作用 |
|---|---|
| `game_rule_get` | 读取当前规则（生命数、难度、预设） |
| `game_rule_set` | 逐项修改规则参数 |
| `game_preset_apply` | 套用难度预设 |
| `game_control` | 开局 / 暂停 / 继续 |
| `game_status_get` | 读取局内状态（分数、连击、是否暂停） |
| `game_strip_effect` | 控制灯带特效（跑马灯、颜色、呼吸等） |

### 难度预设

| 预设 | 适用场景 |
|---|---|
| `easy` | 四年级 / 首次上手 |
| `normal` | 课程版默认值 |
| `hard` | 高年级 / 挑战 |
| `demo` | 展厅自动演示 |

规则改动**下一帧即生效**，不用重启游戏。

---

## 五、编译

### ⚠️ 必须先打 SDK 补丁，否则会被 OOM 打死

`TuyaOpenSDK/platform/T5AI/build_example.py` 第 165 行原本是 `cmd += " -j"`（裸 `-j` = 无限并行）。
make 会同时拉起 3 个 ninja，峰值 20~30 个并发 gcc；16GB 机器上内存被打爆，gcc 被批量杀死。

**症状极具误导性**：编译失败块里**一行 `error:` 都没有**，退出码 `4294967295`（-1），单个文件编译耗时 200+ 秒 —— 看起来像代码错误，其实是 OOM。

**改法**：

```python
# build_example.py:165
cmd += " -j2"     # 原为 " -j"
```

改完编译时间从 60+ 分钟回到 **34 分钟**，零失败。

> 附带：`TuyaOpenSDK/platform/T5AI/t5_os/build.sh` 第 241 行的 `-j` 也建议一并改 `-j2`（另一条构建路径）。
>
> 注意：**命令行上的 `-j` 优先于 `MAKEFLAGS`**，在环境变量里设 `MAKEFLAGS=-j2` 是无效的，必须改脚本。

### 编译

把本目录按 TuyaOpen 应用目录组织（`CMakeLists.txt` / `app_default.config` / `src/`）放回工程位置后：

```bash
cd <工程>/source/embedded
tos.py build
```

产物在 `dist/led-tile-matching-ai_<版本>/`，出 QIO / UA / UG 三个变体。

### 关于 PID

`CONFIG_TUYA_PRODUCT_ID`（app_default.config）、`Kconfig`、`src/ai_dialog_bridge.c` 三处是同一个产品 ID
（`ytqunkrsa49iwtrx`）。**产品 ID 是公开标识，不是密钥**，因此保留原值以保证「源码 ↔ 固件 ↔ 授权码」三者同产品
（不同产品会导致鉴权失败、连不上云）。如需完全脱敏，替换这 3 处即可。

**授权码（uuid + authkey）不在本仓库**，需向产品管理员领取，按下方流程写入设备。

---

## 六、烧录 + 授权 + 配网

### 端口

| 端口 | 用途 | 波特率 |
|---|---|---|
| COM53 / COM11 | 烧录 + 写授权码 | 921600（烧录）/ authorize 用默认 |
| COM52 / COM13 | 运行日志 | 460800 8N1 |

> CH34x 芯片的 COM 号取决于插的是哪个 USB 口，**以 `tyutool_cli list-ports` 实际枚举为准**。
> 写码**必须用烧录口**，用日志口会读到乱码并报 `invalid UUID/AuthKey characters`（看着像码格式错，其实是口选错了）。

### 烧录

```bash
tyutool_cli.exe --plain write -p COM53 -d T5AI -b 921600 \
  -f firmware/led-tile-matching-ai_QIO_1.2.0.bin
```

> 偶发 `Flash FAILED: serial I/O: 拒绝访问 (os error 5)` 是**擦除过程中 USB 重枚举导致串口句柄失效**，不是固件问题——重新插板子再跑一次即可。

### 写授权码

```bash
tyutool_cli.exe --plain authorize -p COM53 -d T5AI --uuid <UUID> --authkey <AUTHKEY>
```

- 授权码**不编译进 bin**，运行时从设备 KV 读；换固件版本不需要重新授权。
- **QIO 烧录不覆盖 KV** —— 烧完固件再写一次会看到 `Device already has matching credentials — write skipped`，这是**成功**，表示设备已持有同组码。
- 不传 `--uuid/--authkey` 就是**只读**回读当前授权状态。

### 配网

智能生活 App + 2.4 GHz WiFi。启动日志确认以下两行即表示联网成功：

```
WAKEUP_info:nihaotuya-...      ← 唤醒词模型已加载
EVENT_WIFI_STA_CONNECTED      ← WiFi 已连接
```

---

## 七、v1.2.0 修掉了什么

### 问题一：开机后要按两次键才能开局

**根因**：`game_mode.c` 的 `game_reset()` 首次开局时使用的文件级静态快照 `g_rule` 还是全零
→ `lives_init = 0` → 首帧判负 → `game_task` 刚创建就退出。按键分发本身没问题，是「这一局被瞬间判负然后自己退出了」。

**修复**：`game_reset()` 开头补 `g_rule = *game_rule_profile_get();`；并加固兜底——关键字段任一为 0 时
自动 `game_rule_profile_apply_preset("normal")` 重新取快照。新增诊断打印
`game_mode_start: lives=%d win=%d spawn=%d fall=%d`，串口看到 `lives=3 …` 即代表规则正确加载。

### 问题二：暂停态喊「你好涂鸦」进不了对话

**根因**（对照 SDK 源码逐条核对）：唤醒词引擎本身是好的（日志每次都有 `KWS HIT word=1 allow=1`），
失败在**识别之后的模式跳转**——旧实现把「切模式 + 合成按键」写在 KWS 回调（检测线程上下文）里，
`ai_audio_input_reset()` 会在回调线程里把正在喂数的 AEC→VAD→KWS 链拆掉重建，状态请求被冲掉，实际停在 IDLE。

**修复**：语音进对话改走**串行分派器**——KWS 命中回调只置标志 `s_voice_req = 1`，
独立任务 `voice_dsp`（50 ms 轮询）串行执行「切 WAKEUP 模式 → 最多 3 次尝试进 LISTEN，每 100 ms 轮询状态」，
成功打 `dispatch: entered LISTEN`；另外加了**模式自愈**（暂停态发现当前模式不是 WAKEUP 就自动切回来）
和「唤醒开启失败不再放弃」的处理。

完整技术细节见 `docs/修复说明_1.2.0.md`，改动前的原始文件在 `docs/原始备份/`，可直接 diff / 回滚。

---

## 八、目录结构

```
ai/
├── CMakeLists.txt                 # 应用构建脚本
├── Kconfig                        # 工程 Kconfig（含 PRODUCT_ID）
├── app_default.config             # 工程配置（版本号 1.2.0 / AI 组件开关 / AEC 关闭）
├── config/T5AI_CORE.config        # 核心板配置
├── src/
│   ├── tuya_app_main.c            # 入口、按键扫描、任务编排
│   ├── ai_dialog_bridge.c/.h      # ★ AI 桥接层：授权 → IoT → 配网 → 对话 → MCP
│   ├── game_audio_arbiter.c/.h    # 游戏音效 / AI 音频的仲裁（谁占用麦克风与喇叭）
│   ├── game_mcp_tools.c/.h        # ★ 把游戏注册为 MCP 硬件技能（6 个工具）
│   ├── game_rule_profile.c/.h     # ★ 规则参数与难度预设（可被对话修改）
│   ├── game_mode.c/.h             # 游戏状态机与判定
│   ├── game_sounds*.c             # 各音效音频数据
│   ├── led_strip.c/.h             # WS2812 驱动与动画任务
│   ├── led_effects.c/.h           # 各种灯效
│   ├── led_config.h               # 灯数 / 亮度 / 时序等硬件参数
│   ├── hw_event.c/.h              # 按键事件
│   └── sound_fx.c/.h              # 音效播放
├── docs/
│   ├── 修复说明_1.2.0.md          # ★ 两处修复的完整根因与改法
│   ├── 游戏规则与玩法.md
│   └── 原始备份/                  # 1.2.0 修复前的 ai_dialog_bridge.c / game_mode.c
└── firmware/
    ├── led-tile-matching-ai_QIO_1.2.0.bin   # ★ 烧录用这个
    ├── led-tile-matching-ai_UA_1.2.0.bin
    └── led-tile-matching-ai_UG_1.2.0.bin
```

---

## 九、已知限制

- **唤醒词只在暂停态可用**，这是刻意设计（游戏进行中不能被喊词打断）。
- 唤醒词引擎依赖 T5AI 的 VAD 门控，部分板子/固件组合下可能不灵；**绿键 P45 是物理兜底**，不依赖唤醒词。
- 联网对话需要：授权码 + WiFi + 设备在涂鸦平台完成绑定。
- `CONFIG_ENABLE_AUDIO_AEC=n`（AEC 回声消除关闭），外放声音大时可能串进麦克风。
- 固件里的 PID 与授权码必须**同属一个产品**，否则烧了也上不了云。
