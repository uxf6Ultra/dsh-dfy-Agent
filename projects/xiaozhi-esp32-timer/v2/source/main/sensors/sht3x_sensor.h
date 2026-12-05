#ifndef SHT3X_SENSOR_H
#define SHT3X_SENSOR_H

#include <cstdint>
#include <cstddef>

#include <driver/i2c_master.h>
#include <esp_err.h>

// SHT30 / SHT31 / SHT35 温湿度传感器（Sensirion），I2C 接口。
//
// 兼容性：SHT30、SHT31、SHT35 命令与寄存器完全一致，仅精度不同。
// 默认地址 0x44（ADDR 接 GND），ADDR 接 VDD 时为 0x45。
class Sht3xSensor {
public:
    static constexpr uint8_t kAddrDefault = 0x44;
    static constexpr uint8_t kAddrAlt = 0x45;

    // i2c_bus 由调用方创建（通常与 OLED 共用同一条总线）。
    // 构造时尝试注册设备并做一次软复位，失败则 IsPresent() 返回 false。
    Sht3xSensor(i2c_master_bus_handle_t i2c_bus, uint8_t address = kAddrDefault);
    ~Sht3xSensor();

    Sht3xSensor(const Sht3xSensor&) = delete;
    Sht3xSensor& operator=(const Sht3xSensor&) = delete;

    // 传感器是否在线（构造时探测结果）
    bool IsPresent() const { return present_; }

    // 读一次温湿度。单次测量 + 高重复性，约 15 ms。
    // 成功时写入 celsius 与 humidity(%RH)，返回 ESP_OK。
    esp_err_t Read(float& celsius, float& humidity);

private:
    // CRC-8（多项式 0x31，初值 0xFF），SHT3x 数据校验
    static uint8_t Crc8(const uint8_t* data, size_t len);

    esp_err_t SendCommand(uint16_t cmd);
    esp_err_t ReadWithCrc(uint8_t* out, size_t len);

    i2c_master_bus_handle_t bus_ = nullptr;
    i2c_master_dev_handle_t dev_ = nullptr;
    uint8_t address_ = kAddrDefault;
    bool present_ = false;
};

#endif  // SHT3X_SENSOR_H
