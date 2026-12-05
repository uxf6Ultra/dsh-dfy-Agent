# 小智 ESP32 固件 · 计时/倒计时/闹钟改造 v1

> 本目录是**可直接烧录的固件备份** + 完整源码改动记录。
> 备份时间：2026-12-05

---

## 这是什么

在开源小智 AI（xiaozhi-esp32）固件基础上，新增了**计时器 / 倒计时 / 闹钟**功能，并为硬件创建了**独立板型 ID** 防止官方 OTA 覆盖。

| 项 | 值 |
|---|---|
| 目标芯片 | ESP32-S3 |
| 原板型 | `bread-compact-wifi`（面包板 + SSD1306 128×64 OLED） |
| 新板型 | `bread-compact-wifi-uxf`（manufacturer: `uxf6Ultra`） |
| ESP-IDF | v6.1 |
| 固件大小 | 2533 KB（app 分区剩余 37%） |
| 编译状态 | 通过，零告警 |

---

## 目录结构

```
v1/
├── firmware/                    可直接烧录的固件
│   ├── xiaozhi.bin              ← 主程序（0x20000）
│   ├── bootloader.bin           ← 引导（0x0）
│   ├── partition-table.bin      ← 分区表（0x8000）
│   ├── ota_data_initial.bin     ← OTA 数据（0xd000）
│   ├── generated_assets.bin     ← 资源包（0x800000）
│   └── flasher_args.json        ← 烧录参数
├── source/                      新增/改动源码
│   ├── main/timer/              计时引擎（全新）
│   ├── main/assets/             闹钟语音
│   └── main/boards/bread-compact-wifi-uxf/   独立板型
├── patches/                     对原文件的改动（标准 unified diff）
│   ├── application.cc.patch
│   ├── CMakeLists.txt.patch
│   ├── Kconfig.projbuild.patch
│   └── sdkconfig.patch
└── docs/
    └── README.md                本文件
```

---

## 怎么烧录

### 方式一：整包烧录（推荐，备份的就是这套）

```powershell
cd <本目录>\firmware

python -m esptool --chip esp32s3 -b 460800 --before default-reset --after hard-reset ^
  write-flash --flash-mode dio --flash-size 16MB --flash-freq 80m ^
  0x0 bootloader.bin ^
  0x8000 partition-table.bin ^
  0xd000 ota_data_initial.bin ^
  0x20000 xiaozhi.bin ^
  0x800000 generated_assets.bin
```

### 方式二：用 flasher_args.json

```powershell
python -m esptool --chip esp32s3 -b 460800 write-flash "@flasher_args.json"
```

> 烧录前确认串口，`-p COM8`（按实际修改）。

---

## 功能一览

### 七个语音工具（MCP）

| 工具 | 说法示例 |
|---|---|
| `self.timer.start_countdown` | 「定个5分钟闹钟」「倒计时十分钟」 |
| `self.timer.start_stopwatch` | 「帮我计时」「看看用了多久」 |
| `self.timer.set_alarm` | 「每天8点叫我」「明天7点提醒我」 |
| `self.timer.list` | 「还剩多久」「我的闹钟几点」 |
| `self.timer.cancel` | 「取消闹钟」「全部取消」 |
| `self.timer.pause` | 「暂停计时」 |
| `self.timer.resume` | 「继续」 |

### 到点行为

- **响铃**：播放嵌入固件的中文语音（轻快马林巴旋律 + 「时间到了」）
- **屏幕**：弹出 `TIME UP`
- **节奏**：每 3 秒一次，最多 20 次或 60 秒
- **断网照响**（铃声在固件里，不依赖网络）
- **可打断**：说唤醒词/按 BOOT 键立即 `ResetDecoder()` 静音

### 屏幕显示

待机时时钟与倒计时**合并一行**显示，互不遮挡：

```
12:34  05:23
 ↑      ↑
时钟   倒计时
```

| 场景 | 显示 |
|---|---|
| 待机无计时器 | `12:34` |
| 待机有倒计时 | `12:34  05:23` |
| 暂停 | `12:34  \|\| 05:23` |
| 响铃 | `12:34  TIME UP` |
| 对话中 | 完全不碰屏幕 |

### 防 OTA 覆盖

固件上报 `board.type = bread-compact-wifi-uxf`，官方服务器不再认为是标准面包板，**不会推送覆盖固件**。

> ⚠️ OTA 同时负责下发服务器地址与时间同步。若换板型后连不上服务器，需在 `menuconfig` 配置 `CONFIG_OTA_URL` 指向自己的后台。

---

## 恢复源码改动的方法

原版 xiaozhi-esp32 上依次应用补丁：

```powershell
cd <xiaozhi-esp32 根目录>
git apply <本目录>\patches\application.cc.patch
git apply <本目录>\patches\CMakeLists.txt.patch
git apply <本目录>\patches\Kconfig.projbuild.patch
git apply <本目录>\patches\sdkconfig.patch

# 复制新增源码
Copy-Item <本目录>\source\main\timer                main\timer -Recurse
Copy-Item <本目录>\source\main\boards\bread-compact-wifi-uxf  main\boards\ -Recurse
Copy-Item <本目录>\source\main\assets\timer_alarm.ogg  main\assets\common\

idf.py build
```

---

## 本次改动清单

### 新增（纯新增，不影响原有逻辑）

| 文件 | 作用 |
|---|---|
| `main/timer/timer_manager.h` / `.cc` | 计时引擎 + MCP 工具注册 |
| `main/assets/common/timer_alarm.ogg` | 闹钟语音（旋律+人声，3.3 秒） |
| `main/boards/bread-compact-wifi-uxf/` | 独立板型（复用原硬件代码） |

### 修改（共 ~20 行）

| 文件 | 改动 |
|---|---|
| `main/application.cc` | 1 个 `#include` + 1 行 `TimerManager::GetInstance().Initialize();` |
| `main/CMakeLists.txt` | 加源文件、`timer` 包含目录、新板型分支 |
| `main/Kconfig.projbuild` | 新增板型选项 + OLED choice 的 `depends on` 加新板型 |
| `sdkconfig` | 板型切换 + 保持 OLED 128×64 |

### 设计原则：不影响原有功能

- 唯一接线点是 `Initialize()` 里多一行
- 不调用 `SetEmotion()`（避免覆盖 OLED 表情）
- 倒计时只在待机态占用状态栏，对话中完全不碰屏幕
- 响铃前检查设备状态，说话/聆听时不抢音频
- 取消后调用官方 `UpdateStatusBar(true)` 交还显示权

---

## 已知修复记录

| 问题 | 状态 | 说明 |
|---|---|---|
| 闹钟响铃无法打断 | 已修 | 原来是清错队列（清了上行队列），改为 `ResetDecoder()` 清播放队列 |
| 倒计时遮挡时钟 | 已修 | 两者共用 `status_label_`，改为合并一行显示 |
| 秒表压过倒计时 | 已修 | 负数比较逻辑错误，改为倒计时优先 |
| OLED 配置丢失 | 已修 | 新板型未加入 OLED choice 的 `depends on`，导致屏幕类型回退 |

---

## 后续可做

1. **烧录实测**（本备份尚未在硬件上验证）
2. **OTA 服务器地址**（换板型后可能需要手动配置）
3. **换铃音**：改 `main/assets/common/timer_alarm.ogg`，要求 Ogg Opus / 48kHz / 单声道 / 1-5 秒
