#ifndef SENSOR_DISPLAY_H
#define SENSOR_DISPLAY_H

#include <cstdint>
#include <string>

#include <esp_timer.h>

class Sht3xSensor;

// 在 OLED 右下角显示温湿度，不干扰现有 UI。
//
// 布局依据（128x64 屏实测）：
//   top_bar_    : y  0-16  网络/静音/电池图标
//   status_bar_ : y  0-16  时钟/通知（与 top_bar 重叠）
//   content_    : y 16-64
//     content_left_  : x 0-32   表情（30px 图标 + pad_top 8）
//     content_right_ : x 32-128 聊天文字（pad_top 14）
//
// 右下角 x 64-128 / y 48-64 是空闲区：表情在左、聊天在中上，均不冲突。
// 温度与湿度分两行堆叠，单行 5 字符，14px 粗体。
class SensorDisplay {
public:
    static SensorDisplay& GetInstance() {
        static SensorDisplay instance;
        return instance;
    }

    SensorDisplay(const SensorDisplay&) = delete;
    SensorDisplay& operator=(const SensorDisplay&) = delete;

    // 传入已探测成功的传感器；传 nullptr 表示不启用显示。
    // 应在 Display::SetupUI() 之后调用（需要 LVGL 对象已创建）。
    void Initialize(Sht3xSensor* sensor);

    // 是否已成功挂接显示
    bool IsActive() const { return active_; }

    // 立即刷新一次（读传感器 + 更新 label）
    void Refresh();

    // 启停周期刷新（内部 5 秒一次，避免频繁占 I2C 总线）
    void SetAutoRefresh(bool enabled);

private:
    SensorDisplay() = default;
    ~SensorDisplay() = default;

    void CreateLabels();
    void UpdateLabels(float celsius, float humidity);

    Sht3xSensor* sensor_ = nullptr;
    esp_timer_handle_t timer_ = nullptr;
    bool active_ = false;
    bool auto_refresh_ = false;

    // LVGL 对象（只在显示任务/主任务里访问）
    void* temp_label_ = nullptr;
    void* humi_label_ = nullptr;
};

#endif  // SENSOR_DISPLAY_H
