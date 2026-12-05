# 小智 ESP32 固件 · v2（新增温湿度传感器）

> 在 v1（计时/倒计时/闹钟）基础上，新增 **SHT3x 温湿度传感器**支持。
> 备份时间：2026-12-05

---

## 本次新增

### 1. 传感器驱动（从零实现，项目原本没有）

SHT30 / SHT31 / SHT35 都兼容，I2C 接口，**与 OLED 共用同一条总线**（SDA=8, SCL=9）。

| 特性 | 说明 |
|---|---|
| 地址 | 0x44（默认）/ 0x45（ADDR 接 VDD，自动探测） |
| 命令 | 软复位 `0x30A2`、高重复性单次测量 `0x2C06` |
| 校验 | CRC-8（多项式 0x31，初值 0xFF），校验失败丢弃样本 |
| 换算 | `T = -45 + 175 × raw/65535`，`RH = 100 × raw/65535` |

### 2. 屏幕显示（右下角，不干扰现有 UI）

```
┌────────────────────────────┐
│ 📶        🔊 🔋            │ ← top_bar  y0-16
│                            │
│   🤖     你好，我是小智      │ ← 表情 + 聊天  y16-48
│                        23.5C│ ← 温度  y48-56
│                         65% │ ← 湿度  y56-64
└────────────────────────────┘
```

**为什么选右下角**：实测 128×64 布局后，左下角只剩 10px（14px 字体放不下），
右下角 y48-64 正好在聊天文字下方，是最安全的空位。

- 两个 label **直接挂在活动屏幕**上绝对定位，不往 `container_`/`content_` 里塞
- 因此**完全不改变既有 flex 布局行为**
- 刷新间隔 5 秒（I2C 与 OLED 共总线，过频会拖累刷屏）
- 读失败时**保留上次数值**，不闪烁
- 待机时显示，对话时也显示（因为在右下角不挡字）

### 3. 语音查询

新增 MCP 工具 `self.sensor.get_temperature_humidity`：

> 「现在多少度」「室内湿度多少」「热不热」

返回 `{"temperature":23.5,"humidity":65.0}`。

---

## 目录结构

```
v2/
├── firmware/                    可直接烧录
├── source/
│   ├── main/sensors/            ← 本次新增
│   │   ├── sht3x_sensor.h/.cc   传感器驱动
│   │   └── sensor_display.h/.cc 屏幕显示
│   ├── main/timer/              计时引擎（v1）
│   └── main/boards/bread-compact-wifi-uxf/
├── patches/                     对原文件的改动
└── docs/README.md
```

## 烧录

```powershell
cd firmware
python -m esptool --chip esp32s3 -b 460800 --before default-reset --after hard-reset ^
  write-flash --flash-mode dio --flash-size 16MB --flash-freq 80m ^
  0x0 bootloader.bin 0x8000 partition-table.bin 0xd000 ota_data_initial.bin ^
  0x20000 xiaozhi.bin 0x800000 generated_assets.bin
```

---

## 硬件接线

SHT3x 与 OLED 并行挂在同一条 I2C：

| SHT3x 引脚 | 接到 |
|---|---|
| VCC | 3.3V |
| GND | GND |
| SDA | GPIO8（与 OLED 共用） |
| SCL | GPIO9（与 OLED 共用） |
| ADDR | GND（地址 0x44）或 VCC（0x45） |

> 需要 4.7kΩ 上拉电阻到 3.3V（SDA、SCL 各一个）。部分模块板载已有上拉。

**没接传感器也不会出问题**：驱动探测失败会打印
`No temperature/humidity sensor found, feature disabled`，功能自动关闭，其他一切正常。

---

## 改动清单（相对 v1）

| 文件 | 改动 |
|---|---|
| `main/sensors/*` | 新增 4 个文件 |
| `main/boards/common/board.h` | 新增 `virtual void* GetEnvSensor() { return nullptr; }` |
| `main/boards/bread-compact-wifi-uxf/compact_wifi_board.cc` | include、成员 `sensor_`、`InitializeSensor()`、`GetEnvSensor()`、MCP 工具 |
| `main/application.cc` | include + 3 行挂接显示 |
| `main/CMakeLists.txt` | 2 个源文件 + `sensors` 包含目录 |

**设计原则不变**：`GetEnvSensor()` 在基类默认返回 `nullptr`，其他所有板型完全不受影响。

---

## 编译状态

- `idf.py build` 通过，**零告警**
- 固件 2537 KB，分区剩余 37%
- 已验证固件内含：`self.sensor.get_temperature_humidity`、`Sht3x`、`SensorDisplay`

## 待验证

- **未在真机测试**（无传感器硬件时功能自动降级，不会崩）
- 接上传感器后看串口应出现：`SHT3x detected at 0x44` 和 `Sensor display active (bottom-right)`
