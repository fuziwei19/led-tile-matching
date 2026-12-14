# 课程固件板型切换说明（1.0.0 → 1.0.1）

**日期**：2026-11-12
**范围**：仅课程版 `led-tile-matching`（96 灯 / 红绿黄三键），不含展厅展品版 0702LED
**结论**：把工程板型从 `TUYA_T5AI_BOARD` 正式切换为 `TUYA_T5AI_CORE`，与实物一致。**游戏规则、灯数、按键、音效、音量调节全部不变。**

---

## 一、为什么要切

三张实物照片确认板型：

| 证据 | 内容 |
|---|---|
| 包装盒 | `T5AI-CORE DevKit`，`Build Next generation AIoT Hardware with TuyaOpen` |
| 背面丝印 | `T5AI-CORE_0101`，`SPK+ / SPK-` 焊盘，外接喇叭红黑线焊在此处 |
| 正面 | `USER-P29` 用户按键、麦克风圆孔、拨动开关（ON/OFF）、PWR/CHG 指示灯 |

即 SDK 里的 **TUYA_T5AI_CORE**，不是 `TUYA_T5AI_BOARD`。但工程 `app_default.config` 一直写着 `CONFIG_BOARD_CHOICE_TUYA_T5AI_BOARD=y`，而源码里的功放脚早就按 CORE 写成了 P39 —— 属于「源码按 CORE、配置按 BOARD」的错位。

这块板两种板型的关键差异：

| 项目 | TUYA_T5AI_BOARD | **TUYA_T5AI_CORE（实物）** |
|---|---|---|
| 功放使能 | P28 | **P39** |
| 板载用户键 | P12 | **P29** |
| 板载指示灯 | P1 | **P9** |

之前「接好喇叭却没声音」的根因之一就是这个错位，当时在 `sound_fx.c` 里把功放脚硬改到 P39 才出声，但工程配置一直没同步。

---

## 二、改了哪些文件

工程路径：`C:\Users\Administrator\TuyaOpenIDE\projects\led-tile-matching\`

| 文件 | 改动 |
|---|---|
| `source/embedded/app_default.config` | `CONFIG_BOARD_CHOICE_TUYA_T5AI_BOARD=y` → `CONFIG_BOARD_CHOICE_TUYA_T5AI_CORE=y`；版本 `1.0.0` → `1.0.1`；加板型注释 |
| `source/embedded/config/T5AI_BOARD.config` | 同步改内容，并**重命名为 `T5AI_CORE.config`** |
| `source/embedded/src/sound_fx.c` | ① 补板型对齐说明；② codec 自注册注释改为同时覆盖 CORE/BOARD 板级文件；③ 探活到「板级已抢先注册 codec」时打一条 WARN 日志（防御，正常不会触发） |
| `source/embedded/src/tuya_app_main.c` | 板级注册引脚注释由 P12/P1/P28 更新为 P29/P9/P39 |
| `.tuyaopen/project.json` | 版本号对齐 `1.0.1` |

**没有改的**：
- 游戏规则、灯数（96）、按键扫描、音效合成、音量档位、`SND_CHUNK_SAMPLES=640`、`SND_SPK_EN_GPIO=P39` —— 一个字节的逻辑都没动。
- SDK 全局文件没动（见「遗留事项」）。
- 原固件 `led-tile-matching_QIO_1.0.0.bin` 保留原样，MD5 复核仍是 `094cd5b3a413d2bb5f5c727bd38992c6`。

**备份**：`C:\Users\Administrator\TuyaOpenIDE\projects\led-tile-matching\_backup_before_CORE\`
含 `app_default.config.BOARD.bak`、`config/T5AI_BOARD.config.bak`、`tuya_app_main.c.bak`、`sound_fx.c.bak`。把这四个文件拷回原位、并把 `config/T5AI_CORE.config` 改回 `T5AI_BOARD.config`，即可完整回退到 1.0.0。

---

## 三、为什么玩法和声音不会变

这点要说清楚，否则容易误以为「切板型 = 大改」：

1. **课程工程本来就自己管全部硬件**。灯带走 SPI1 MOSI(P4)，色键是外接的 P44/P45/P46，功放使能由 `sound_fx.c` 自己 `tkl_gpio_init(P39)` 拉高，音频 codec 也是 `sound_fx.c` 自己 `tdd_audio_register("audio_codec", cfg)` 注册的。
2. **板级注册函数实际是空的**。`tuya_t5ai_board.c` / `tuya_t5ai_core.c` 的 `__board_register_audio()` 整段包在 `#if defined(AUDIO_CODEC_NAME)` 里，而板级编译单元没有 include `tuya_kconfig.h`，该宏不可见 → 函数体被预处理器清空。所以 `board_register_hardware()` 当前不产生实际注册。
3. 切 CORE 后板级库换成了 `TUYA_T5AI_CORE`（功放 P39 / 按键 P29 / 指示灯 P9），**恰好与源码里的硬编码一致**，属于对齐而非改动。P29/P9 与色键 P44/45/46、灯带 P4 均不冲突。

### 一个需要注意的差异：AEC 被打开了

- CORE 的 `Kconfig` 有 `select ENABLE_AUDIO_AEC`，是强选，工程里写的 `CONFIG_ENABLE_AUDIO_AEC=n` 压不住。编译后 `using.config` 里是 **`CONFIG_ENABLE_AUDIO_AEC=y`**（1.0.0 是 `not set`）。
- **对当前固件无影响**：`sound_fx.c` 注册的 codec 用 `aec_enable = 0`，`tkl_ai_init()` 收到 `config.enable = 0`，仍然走纯播放路径；AEC 只影响 AI 对话的音频回调，课程工程没有启动 AI 对话。
- **反而是好事**：后续做 AI 语音版（ASR/TTS 双通道）正需要 AEC=y，这一步等于提前铺垫。
- CORE 板级文件里 `cfg.aec_enable = 1` 是硬编码，若将来 SDK 变化让板级 codec 抢先注册成功，纯播放可能受影响。`sound_codec_register()` 的 find 探活已加 WARN 日志，串口一眼可查。

---

## 四、编译验证

已完成，结果见文末「交付信息」。实际核对项：

- CMake 参数 `-DTOS_PROJECT_BOARD=TUYA_T5AI_CORE`
- `using.config`：`CONFIG_PROJECT_VERSION="1.0.1"`、`CONFIG_BOARD_CHOICE="TUYA_T5AI_CORE"`、`CONFIG_BOARD_CHOICE_TUYA_T5AI_CORE=y`
- 生成的 `tuya_kconfig.h`：`#define BOARD_CHOICE "TUYA_T5AI_CORE"`、`#define BOARD_CHOICE_TUYA_T5AI_CORE 1`
- **AP 核 `app.nm`**：`__board_register_audio` / `board_register_hardware` 两个符号都来自 `boards/T5AI/TUYA_T5AI_CORE/tuya_t5ai_core.c`，符号表里没有 `tuya_t5ai_board.c` —— 链接的确是 CORE 板级库
- **AP 核 `app.elf`**：新增的 `sound: codec already registered by board` 日志、`LED tile matching (96 LED / R-G-Y) starting`、`audio_codec` 均存在 —— 应用与音频链路完整
- 源码改动仅为注释 + 一条日志，无逻辑变更；固件比 1.0.0 大 128 字节

> 注意：**不要拿 `strings` / `grep` 去 QIO 镜像里核对字符串**。打包日志显示 app 分区经过 compress + encrypt，镜像里的明文字符串计数不可靠（这次 `audio_codec`、`1.0.1` 在 QIO 里都搜不到，但在 AP ELF 里完好）。要验证内容请用 `dist/<版本>/debug/bk7258_ap/app.elf`、`app.nm`、`app.map`。

> 构建前必须删除 `.build/cache/using.cmake` 与 `.build/include/tuya_kconfig.h`。这两个是从 `using.config` 派生的，CMake 用 `if(NOT EXISTS)` 保护，**不删会拿旧 BOARD 配置编出旧板型固件**。

### 命令行构建的环境坑（本次踩到，可复用）

平台层打包用 `platform/T5AI/tools/bash/bin/bash.exe` 调 `python` 跑 `armino` 脚本。这个定制 shell 的路径风格是 **`/cygdrive/c/...`**。若按常规写 `export PATH="C:/…/.venv/Scripts:$PATH"`，盘符里的冒号会被当成 PATH 分隔符，路径被切成 `C` + `/Users/…` 而失效，`python` 就落到 WorkBuddy 自带的 Python 3.13。

3.13 会连着报两个错：先缺 `click`，补上后又缺 `distutils`（自 3.12 起弃用、3.13 已移除）。表现为 ninja 777/778 全部通过，最后一步 `build_example_exe` 才失败，很有迷惑性：

```
ModuleNotFoundError: No module named 'click'
ModuleNotFoundError: No module named 'distutils'
make[1]: *** [build_main.mk:128: bk7258_ap] Error 1
```

正确做法：**不要靠 Git Bash 的 PATH 前置**（Windows 进程与 bash 之间的格式转换会把前置项弄丢），改用 Windows 原生环境（PowerShell）启动整个构建，让所有子进程继承同一份标准 PATH：

```powershell
$S = "C:\Users\Administrator\TuyaOpenIDE\TuyaOpenSDK"
$env:PATH = "$S\.venv\Scripts;" + $env:PATH
$env:OPEN_SDK_ROOT = $S
$env:PYTHONPATH = "$S\.venv\Lib\site-packages"
Set-Location "C:\Users\Administrator\TuyaOpenIDE\projects\led-tile-matching\source\embedded"
& "$S\.venv\Scripts\python.exe" "$S\tos.py" build
```

实测结论：只加 `PYTHONPATH` 能解决 `click`，但 `distutils` 仍缺；Git Bash 里 `export PATH=/cygdrive/c/…` 也没能让子 make 用上 3.12。只有 Windows 原生环境设 PATH 后，`bash -c` 里 `command -v python3` 才稳定指向 venv 3.12。`armino` 脚本用的是 **`python3`**（不是 `python`），venv 里两者都有。

在 TuyaOpen IDE 里点 Build 不受影响，IDE 会自己准备环境；只有脱离 IDE 手动跑 `tos.py build` 才需要这些设置。

---

## 五、遗留事项（供后续 AI 版参考）

1. **SDK 里有历史改动**：`boards/T5AI/TUYA_T5AI_BOARD/Kconfig` 中的 `select ENABLE_AUDIO_AEC` 曾为修 1.0.0 无声问题被手工注释掉。这次切 CORE 后本工程不再依赖它，故未改动 SDK。但它是全局文件，会影响 `TUYA_T5AI_BOARD_LCD_3.5_CAMERA` 等其他 BOARD 系列工程（这些工程需要 AEC 做语音对讲）。**若后续用 BOARD 系列板型跑 AI 版，记得恢复这一行。**
2. **展品版 0702LED 本来就是 CORE**（`app_default.config` 与 `config/T5AI_CORE.config` 均为 `CONFIG_BOARD_CHOICE_TUYA_T5AI_CORE=y`），不需要跟着改。
3. **1.0.1 尚未烧录验证**。建议在开课前用一台样机烧录，确认三声自检音、灯带点亮、三色按键、暂停态红/黄调音量都正常；玩法与 1.0.0 一致，重点只看「声音还在不在」。
4. 课程两份 docx（教学方案 / 教学卡）与 A3 接线图仍是旧版口径，这次板型切换不涉及文档内容，但之前提到的「喇叭选配 / 按键 4 根线」冲突仍未同步。

---

## 六、交付信息

| 项 | 值 |
|---|---|
| 固件 | `led-tile-matching_QIO_1.0.1_CORE.bin` |
| 版本 | **1.0.1**（板型对齐，玩法与 1.0.0 一致） |
| 板型 | `TUYA_T5AI_CORE` |
| 大小 | 3,612,672 字节（1.0.0 为 3,612,544，+128 B） |
| MD5 | `617c954ea873aa0183653006b7197839` |
| 构建 | `BUILD SUCCESS`，耗时约 31 分钟（切板型触发全量重编） |
| 主交付路径 | `C:\工作\客户\17 龙岗6S店展区规划和课程开发 261019\灯带消消乐课程开发\led-tile-matching_QIO_1.0.1_CORE.bin` |
| 副本 | `C:\Users\Administrator\Downloads\灯带消消乐\led-tile-matching_QIO_1.0.1_CORE.bin` |
| 构建源产物 | `…\projects\led-tile-matching\source\embedded\dist\led-tile-matching_1.0.1\` |
| 构建日志 | `…\source\embedded\build_CORE_20261112.log`（UTF-16 编码） |
| 回退 | 原 1.0.0 固件两处均在，MD5 `094cd5b3a413d2bb5f5c727bd38992c6` 未变 |

**状态：已编译验证，未烧录。** 建议开课前用一台样机烧录，确认三声自检音、96 灯点亮、红/绿/黄三键、暂停态红 +1 / 黄 −1 调音量都正常；玩法与 1.0.0 相同，重点只看「声音还在不在」。
