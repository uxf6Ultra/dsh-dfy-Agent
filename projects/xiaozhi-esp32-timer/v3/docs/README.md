# 小智 ESP32 固件 · v3（音频噪音修复 + 摇杆控制 + DHT11）

> 在 v2 基础上：**修复音频沙沙声**、**摇杆真实可用**、**传感器改用 DHT11**。
> 备份时间：2026-12-05

---

## 本版核心修复

### 🔴 音频沙沙声（本项目最关键的修复）

**现象**：小智说话、摇杆播报时持续有沙沙声/电流声，音量调小噪音也随之减小（证明是信号问题，非电源底噪）。

**根因**：`AUDIO_OUTPUT_SAMPLE_RATE` 原为 **24000 Hz**。24kHz 在 ESP32-S3 的 I2S 主时钟分频下不是整数分频点，产生**位时钟抖动**，表现为宽带沙沙底噪。

**修复**（`config.h` 一行）：
```c
#define AUDIO_OUTPUT_SAMPLE_RATE 16000   // 原 24000
```

**实测结果**：沙沙声**几乎完全消失**。

> 服务器音频流为 24kHz，会自动经 `esp_ae_rate_cvt` 重采样到 16kHz。
> 代价：高频响应上限降至 8kHz，音乐性略降，人声完全够用。

### 🔴 摇杆完全重构（原来不可用）

**原问题**：
- 死区 1200 过大，摇杆实际偏移只有 700~2200，推到底也触发不了
- 按键无去抖，一次按压被识别成十几次（实测 9 秒切换 20+ 次）
- 运行期 `ESP_ERROR_CHECK(adc_oneshot_read(...))`，读失败直接 abort 重启

**新实现**（`joystick_controller.h/.cc`）：
- **独立 FreeRTOS 任务**，20ms 周期，`vTaskDelay` 让出 CPU
- **启动自动校准中位**（16 次采样求均值），不再假设 2048
- **死区降至 600**，灵敏一倍
- **按键 60ms 去抖**（连续 3 拍稳定）
- ADC 读失败返回 `ESP_ERR`，绝不 abort

### 🔴 温湿度改用 DHT11

v2 错误地按 SHT3x（I2C 四针）实现，实际硬件是 **DHT11（单总线三针）**。

**新实现**（`dht11_sensor.h/.cc`）：
- 纯 GPIO 位操作（不用 RMT —— RMT 会接管 GPIO 导致 `channel not in enable state`）
- 起始信号 20ms 拉低**放在临界区外**（临界区内关中断 20ms 会触发看门狗复位）
- 40 bit 逐位进出临界区，关中断粒度 <1ms
- 严格跳过 80us+80us 应答信号（否则 40bit 整体错位一位、校验必失败）
- CRC 校验 + 数值范围检查
- 连续失败退避到 60s，**永不永久停止**（v2 的 bug：失败 6 次后永久关闭，导致"刚才能用现在不能用"）

---

## 摇杆功能映射

| 动作 | 功能 | 屏幕 | 声音 |
|---|---|---|---|
| **上推** | 超声波测距 | `35 cm` | 播报数字 |
| **下推** | 温湿度一起报 | `15C 31%` | 播报数字 |
| **左推** | 只报温度 | `15C` | 播报数字 |
| **右推** | 只报湿度 | `31%` | 播报数字 |
| **下压** | 开关 GPIO18 灯 | `Lamp ON/OFF` | 无 |
| **长按** | 强制关灯 | `Lamp OFF` | 无 |

**语音方案说明**：无法让小智用自然语言回答，原因：
- 服务器明确拒绝：`ERROR: Detect is only for wake words, do not send long texts`
- 离线 ESP-TTS 需 2.8MB 音色库，app 分区仅剩 1.49MB
- 服务器 TTS 需要先上传录音，摇杆无麦克风输入

**最终方案**：播放项目已内置的 `OGG_0`~`OGG_9` 数字音（每个 1.4KB），逐位拼接。

---

## 温湿度显示

位置：**右上角**，两行紧凑文本（`15C` / `31%`），右对齐 x=127。
避开居中时钟与下方聊天文字，5 秒刷新一次。

---

## 目录结构

```
v3/
├── firmware/              可直接烧录（2542 KB）
├── source/
│   ├── main/sensors/      ← 摇杆 + DHT11 + 显示
│   ├── main/timer/        计时引擎
│   └── main/boards/bread-compact-wifi-uxf/
├── patches/               对原文件的改动
├── docs/README.md
└── CHECKSUMS.md
```

## 烧录

```powershell
cd firmware
python -m esptool --chip esp32s3 -b 460800 --before default-reset --after hard-reset ^
  write-flash --flash-mode dio --flash-size 16MB --flash-freq 80m ^
  0x0 bootloader.bin 0x8000 partition-table.bin 0xd000 ota_data_initial.bin ^
  0x20000 xiaozhi.bin 0x800000 generated_assets.bin
```

## 硬件接线

| 外设 | 连接 |
|---|---|
| DHT11 | DATA→GPIO21、VCC→3.3V、GND→GND（**需 4.7k 上拉**） |
| 超声波 | TRIG→GPIO10、ECHO→GPIO11 |
| 摇杆 | X→GPIO1、Y→GPIO2、SW→GPIO3 |
| 灯 | GPIO18 |

---

## 改动清单（相对 v2）

| 文件 | 改动 |
|---|---|
| `config.h` | **采样率 24000→16000**（噪音修复）+ DHT11 引脚定义 |
| `sensors/dht11_sensor.*` | 新增，替换 SHT3x |
| `sensors/joystick_controller.*` | 新增，摇杆完整实现 |
| `sensors/sensor_display.*` | 改回调接口 + 右上角定位 + 字体生命周期修复 |
| `boards/common/board.h` | `GetEnvSensor()` → `GetEnvReader()` 类型安全 |
| `compact_wifi_board.cc` | 摇杆绑定、灯控制、语音播报 |
| `application.cc` | 传感器显示挂接 |

## 已修复的历史 bug

| # | Bug | 症状 |
|---|---|---|
| 1 | 字体 `shared_ptr` 悬垂 | `lv_font_get_glyph_width` MMU fault，**无限重启** |
| 2 | 临界区内关中断 20ms | 看门狗复位 |
| 3 | RMT 抢占 GPIO | `channel not in enable state` |
| 4 | DHT11 应答未跳过 | 40bit 错位，校验必失败 |
| 5 | 失败后永久停轮询 | "刚才能用现在不能用" |
| 6 | 摇杆无去抖 | 一次按压触发十几次 |
| 7 | 摇杆死区过大 | 推到底也无反应 |
| 8 | 运行期 `ESP_ERROR_CHECK` | 外设异常即 abort 重启 |
| 9 | `PlaySound` 不更新解码采样率 | 48k 铃声被 24k 解码，音调错误 |
| 10 | **24kHz I2S 时钟抖动** | **沙沙声/电流声（本版主修）** |

## 编译状态

- `idf.py build` 通过，**零告警**
- 固件 2542 KB，分区剩余 37%
