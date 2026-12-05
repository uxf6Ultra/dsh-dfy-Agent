#ifndef SENSOR_DISPLAY_H
#define SENSOR_DISPLAY_H

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include <esp_err.h>
#include <esp_timer.h>

class LvglFont;

// 在 OLED 右下角显示温湿度，不干扰现有 UI。
//
// 布局依据（128x64 屏实测）：
//   top_bar_    : y  0-16  网络/静音/电池图标
//   status_bar_ : y  0-16  时钟/通知（与 top_bar 重叠）
//   content_    : y 16-64
//     content_left_  : x 0-32   表情（30px 图标 + pad_top 8）
//     content_right_ : x 32-128 聊天文字（pad_top 14 → 文字约占 y30-48）
//
// 右下角 y 48-64 正好在聊天文字下方，是唯一不重叠的空位；
// 左下角被表情占满只剩 10px，14px 字体放不下。
class SensorDisplay {
public:
    using ReadFn = std::function<esp_err_t(float& celsius, float& humidity)>;

    static SensorDisplay& GetInstance() {
        static SensorDisplay instance;
        return instance;
    }

    SensorDisplay(const SensorDisplay&) = delete;
    SensorDisplay& operator=(const SensorDisplay&) = delete;

    // 传入读取回调（不绑定具体传感器型号）。
    // 应在 Display::SetupUI() 之后调用。
    void Initialize(ReadFn reader);

    bool IsActive() const { return active_; }

    // 立即刷新一次
    void Refresh();

    // 启停周期刷新（5 秒一次）
    void SetAutoRefresh(bool enabled);

private:
    SensorDisplay() = default;
    ~SensorDisplay() = default;

    void CreateLabels();
    void UpdateLabels(float celsius, float humidity);

    ReadFn reader_;
    esp_timer_handle_t timer_ = nullptr;
    bool active_ = false;
    bool auto_refresh_ = false;
    // 连续读取失败次数，超过阈值就停止轮询
    int fail_streak_ = 0;
    static constexpr int kMaxFailStreak = 6;

    void* temp_label_ = nullptr;
    void* humi_label_ = nullptr;
    // 必须长期持有：LVGL 内部只保存裸指针，字体被提前释放会导致崩溃
    std::shared_ptr<LvglFont> font_holder_;
};

#endif  // SENSOR_DISPLAY_H
