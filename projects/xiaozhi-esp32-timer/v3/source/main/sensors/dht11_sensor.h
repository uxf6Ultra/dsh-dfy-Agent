#ifndef DHT11_SENSOR_H
#define DHT11_SENSOR_H

#include <cstdint>

#include <driver/gpio.h>
#include <esp_err.h>
#include <freertos/FreeRTOS.h>

// DHT11 温湿度传感器（单总线，蓝色格栅 3 针模块）。
//
// 协议：主机拉低 ≥18ms 起始 → 释放 → 传感器响应 80us 低 + 80us 高
//   → 40 bit（50us 低 + 26~28us 高=0 / 70us 高=1）
//   5 字节：湿度整数 + 湿度小数 + 温度整数 + 温度小数 + 校验和
//
// 实现方式：纯 GPIO 位操作 + 临界区，不用 RMT。
//   RMT 方案会把 GPIO 交还给 RMT 外设，而 DHT11 起始信号又需要手动
//   把该脚切成输出，两者冲突会导致 "channel not in enable state"。
//
// DHT11 采样率上限约 1Hz，两次读取间隔需 ≥2 秒。
class Dht11Sensor {
public:
    explicit Dht11Sensor(gpio_num_t gpio_num);
    ~Dht11Sensor();

    Dht11Sensor(const Dht11Sensor&) = delete;
    Dht11Sensor& operator=(const Dht11Sensor&) = delete;

    // 配置数据脚（上拉开漏 + 输入）。DHT11 无地址概念，
    // 只要能初始化就算可用；真实连通性在第一次 Read 时验证。
    esp_err_t Initialize();

    bool IsPresent() const { return ready_; }

    // 读一次温湿度。内部保证两次读取间隔 ≥2 秒且阶段连续失败后自动退避。
    esp_err_t Read(float& celsius, float& humidity);

    // 连续失败次数（供上层判断是否该停止轮询）
    int consecutive_failures() const { return consecutive_failures_; }

private:
    // 等待引脚变为指定电平，超时返回 false
    bool WaitForLevel(int level, int timeout_us) const;

    gpio_num_t pin_ = GPIO_NUM_NC;
    bool ready_ = false;
    int consecutive_failures_ = 0;
    int64_t last_read_us_ = 0;

    portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
};

#endif  // DHT11_SENSOR_H
