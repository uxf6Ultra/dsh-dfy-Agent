#include "sensors/sht3x_sensor.h"

#include <esp_log.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#define TAG "Sht3x"

// SHT3x 命令（16 位）
static constexpr uint16_t kCmdSoftReset = 0x30A2;
static constexpr uint16_t kCmdMeasureHighRep = 0x2C06;  // 单次测量，高重复性，时钟拉伸使能

Sht3xSensor::Sht3xSensor(i2c_master_bus_handle_t i2c_bus, uint8_t address)
    : bus_(i2c_bus), address_(address) {
    if (bus_ == nullptr) {
        ESP_LOGW(TAG, "I2C bus is null, sensor disabled");
        return;
    }

    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address_,
        .scl_speed_hz = 100 * 1000,  // SHT3x 稳定工作在 100k
        .scl_wait_us = 0,
        .flags = {.disable_ack_check = 0},
    };

    esp_err_t err = i2c_master_bus_add_device(bus_, &cfg, &dev_);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to add device 0x%02X: %s", address_, esp_err_to_name(err));
        dev_ = nullptr;
        return;
    }

    // 软复位。上电时传感器可能处于测量态，复位后进入 idle。
    err = SendCommand(kCmdSoftReset);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "No SHT3x at 0x%02X (%s)", address_, esp_err_to_name(err));
        i2c_master_bus_rm_device(dev_);
        dev_ = nullptr;
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(10));

    present_ = true;
    ESP_LOGI(TAG, "SHT3x detected at 0x%02X", address_);
}

Sht3xSensor::~Sht3xSensor() {
    if (dev_ != nullptr) {
        i2c_master_bus_rm_device(dev_);
        dev_ = nullptr;
    }
}

esp_err_t Sht3xSensor::SendCommand(uint16_t cmd) {
    if (dev_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t buf[2] = {static_cast<uint8_t>(cmd >> 8), static_cast<uint8_t>(cmd & 0xFF)};
    return i2c_master_transmit(dev_, buf, sizeof(buf), 100);
}

esp_err_t Sht3xSensor::ReadWithCrc(uint8_t* out, size_t len) {
    if (dev_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    return i2c_master_receive(dev_, out, len, 100);
}

uint8_t Sht3xSensor::Crc8(const uint8_t* data, size_t len) {
    uint8_t crc = 0xFF;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x80) ? static_cast<uint8_t>((crc << 1) ^ 0x31)
                               : static_cast<uint8_t>(crc << 1);
        }
    }
    return crc;
}

esp_err_t Sht3xSensor::Read(float& celsius, float& humidity) {
    if (!present_ || dev_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = SendCommand(kCmdMeasureHighRep);
    if (err != ESP_OK) {
        return err;
    }

    // 高重复性测量约 15 ms，留足余量
    vTaskDelay(pdMS_TO_TICKS(20));

    // 6 字节：温度高/低/CRC + 湿度高/低/CRC
    uint8_t data[6] = {0};
    err = ReadWithCrc(data, sizeof(data));
    if (err != ESP_OK) {
        return err;
    }

    if (Crc8(data, 2) != data[2] || Crc8(data + 3, 2) != data[5]) {
        ESP_LOGW(TAG, "CRC mismatch, discarding sample");
        return ESP_ERR_INVALID_CRC;
    }

    uint16_t raw_t = (static_cast<uint16_t>(data[0]) << 8) | data[1];
    uint16_t raw_h = (static_cast<uint16_t>(data[3]) << 8) | data[4];

    // 数据手册给出的换算公式
    celsius = -45.0f + 175.0f * (static_cast<float>(raw_t) / 65535.0f);
    humidity = 100.0f * (static_cast<float>(raw_h) / 65535.0f);

    return ESP_OK;
}
