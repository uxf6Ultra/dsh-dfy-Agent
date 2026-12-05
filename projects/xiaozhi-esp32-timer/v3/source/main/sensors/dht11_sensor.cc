#include "sensors/dht11_sensor.h"

#include <esp_log.h>
#include <esp_rom_sys.h>
#include <esp_timer.h>

#define TAG "Dht11"

// DHT11 两次采样最小间隔（datasheet 建议 ≥1s，保守取 2s）
static constexpr int64_t kMinIntervalUs = 2LL * 1000 * 1000;

Dht11Sensor::Dht11Sensor(gpio_num_t gpio_num) : pin_(gpio_num) {}

Dht11Sensor::~Dht11Sensor() = default;

esp_err_t Dht11Sensor::Initialize() {
    if (pin_ == GPIO_NUM_NC) {
        return ESP_ERR_INVALID_ARG;
    }

    // 空闲态是输入 + 上拉。DHT11 靠外部上拉（4.7k~10k）把总线拉到高。
    gpio_config_t cfg = {};
    cfg.pin_bit_mask = 1ULL << static_cast<uint32_t>(pin_);
    cfg.mode = GPIO_MODE_INPUT;
    cfg.pull_up_en = GPIO_PULLUP_ENABLE;
    cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    cfg.intr_type = GPIO_INTR_DISABLE;
    esp_err_t err = gpio_config(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "gpio_config failed: %s", esp_err_to_name(err));
        return err;
    }

    ready_ = true;
    ESP_LOGI(TAG, "DHT11 ready on GPIO%d", static_cast<int>(pin_));
    return ESP_OK;
}

bool Dht11Sensor::WaitForLevel(int level, int timeout_us) const {
    int waited = 0;
    while (gpio_get_level(pin_) != level) {
        if (waited >= timeout_us) {
            return false;
        }
        esp_rom_delay_us(1);
        ++waited;
    }
    return true;
}

esp_err_t Dht11Sensor::Read(float& celsius, float& humidity) {
    if (!ready_) {
        return ESP_ERR_INVALID_STATE;
    }

    // 限制采样率
    int64_t now = esp_timer_get_time();
    if (last_read_us_ != 0 && now - last_read_us_ < kMinIntervalUs) {
        vTaskDelay(pdMS_TO_TICKS((kMinIntervalUs - (now - last_read_us_)) / 1000));
    }
    last_read_us_ = esp_timer_get_time();

    uint8_t data[5] = {0};

    // ── 阶段 1：起始信号 ──
    // 20ms 拉低不能放在临界区：关中断 20ms 会触发看门狗复位。
    gpio_set_direction(pin_, GPIO_MODE_OUTPUT);
    gpio_set_level(pin_, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    // 释放总线：切回输入并【保持上拉】，让外部上拉把线拉到高。
    // 若此处不使能上拉，引脚悬空会导致电平漂移、时序判读失败。
    gpio_set_level(pin_, 1);
    gpio_set_direction(pin_, GPIO_MODE_INPUT);
    gpio_pullup_en(pin_);
    esp_rom_delay_us(30);

    // ── 阶段 2：跳过传感器应答信号 ──
    // DHT11 应答 = 80us 低 + 80us 高，之后才是 40 bit 数据。
    // 若跳过这步，应答的 80us 高电平会被误判为第一个 bit(1)，
    // 导致整个 40 bit 错位一位、校验必然失败 ——
    // 这正是"偶尔能读、大多时候读不到"的根因。
    bool ok = true;
    const char* fail_reason = nullptr;
    int bits_read = 0;
    taskENTER_CRITICAL(&mux_);
    if (!WaitForLevel(0, 200)) {  // 等传感器拉低（开始应答）
        ok = false;
        fail_reason = "no ACK low";
    } else if (!WaitForLevel(1, 200)) {  // 等应答低结束
        ok = false;
        fail_reason = "ACK low too long";
    } else if (!WaitForLevel(0, 200)) {  // 等应答高结束
        ok = false;
        fail_reason = "ACK high too long";
    }
    taskEXIT_CRITICAL(&mux_);

    if (!ok) {
        // 只在首次失败时打印，避免刷屏；便于定位是握手就失败
        if (consecutive_failures_ == 0) {
            ESP_LOGW(TAG, "Handshake failed: %s (check wiring/pull-up on GPIO%d)",
                     fail_reason, static_cast<int>(pin_));
        }
        ++consecutive_failures_;
        return ESP_ERR_TIMEOUT;
    }

    // ── 阶段 3：读 40 bit ──
    // 此时总线处于低电平（第 1 bit 的 50us 低开始）。
    // 每个 bit 单独进出临界区，把关中断粒度压到 <1ms，避免丢 WiFi 中断。
    for (int i = 0; i < 40 && ok; ++i, ++bits_read) {
        int bit = 0;
        taskENTER_CRITICAL(&mux_);
        // 等本 bit 的 50us 低电平结束
        if (!WaitForLevel(1, 100)) {
            ok = false;
        } else {
            // 高电平 26~28us = 0，70us = 1；延时 40us 后采样
            esp_rom_delay_us(40);
            bit = gpio_get_level(pin_) ? 1 : 0;
            if (bit == 1 && !WaitForLevel(0, 100)) {
                ok = false;
            }
        }
        taskEXIT_CRITICAL(&mux_);

        data[i / 8] = static_cast<uint8_t>((data[i / 8] << 1) | (bit & 1));
    }

    if (!ok) {
        if (consecutive_failures_ == 0) {
            ESP_LOGW(TAG, "Bit read failed at bit %d", bits_read);
        }
        ++consecutive_failures_;
        return ESP_ERR_TIMEOUT;
    }

    // 5) 校验
    uint8_t sum = static_cast<uint8_t>(data[0] + data[1] + data[2] + data[3]);
    if (sum != data[4]) {
        ESP_LOGD(TAG, "Checksum mismatch: %02X vs %02X", sum, data[4]);
        ++consecutive_failures_;
        return ESP_ERR_INVALID_CRC;
    }

    // DHT11 小数位恒为 0，整数即为实际值
    humidity = static_cast<float>(data[0]);
    celsius = static_cast<float>(data[2]);

    if (humidity > 100.0f || celsius > 60.0f || celsius < -20.0f) {
        ESP_LOGW(TAG, "Out of range: %.0fC %.0f%%", static_cast<double>(celsius),
                 static_cast<double>(humidity));
        ++consecutive_failures_;
        return ESP_ERR_INVALID_RESPONSE;
    }

    consecutive_failures_ = 0;
    return ESP_OK;
}
