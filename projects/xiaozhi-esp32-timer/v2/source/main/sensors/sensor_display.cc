#include "sensors/sensor_display.h"

#include <cstdio>

#include <esp_log.h>
#include <lvgl.h>

#include "application.h"
#include "board.h"
#include "display.h"
#include "lvgl_font.h"
#include "sensors/sht3x_sensor.h"

#define TAG "SensorDisplay"

// 刷新间隔：5 秒。SHT3x 转换慢、I2C 与 OLED 共总线，
// 过频会拖累刷屏；5 秒对温湿度完全够用。
static constexpr int64_t kRefreshIntervalUs = 5 * 1000 * 1000;

void SensorDisplay::CreateLabels() {
    // 不往 container_/content_ 里塞，而是直接挂在活动屏幕上做绝对定位，
    // 这样不会改变既有 flex 布局的任何行为。
    lv_obj_t* screen = lv_screen_active();
    if (screen == nullptr) {
        ESP_LOGW(TAG, "No active screen");
        return;
    }

    auto display = Board::GetInstance().GetDisplay();
    auto text_font = display != nullptr && display->GetTheme() != nullptr
                         ? display->GetTheme()->GetTextFont()
                         : nullptr;
    const lv_font_t* font = text_font != nullptr ? text_font->font() : nullptr;

    // 温度：y 48-56
    lv_obj_t* t = lv_label_create(screen);
    lv_label_set_text(t, "--.-C");
    if (font != nullptr) {
        lv_obj_set_style_text_font(t, font, 0);
    }
    lv_obj_set_style_text_color(t, lv_color_black(), 0);
    lv_obj_align(t, LV_ALIGN_BOTTOM_RIGHT, -2, -16);

    // 湿度：y 56-64，贴底
    lv_obj_t* h = lv_label_create(screen);
    lv_label_set_text(h, "--.-%");
    if (font != nullptr) {
        lv_obj_set_style_text_font(h, font, 0);
    }
    lv_obj_set_style_text_color(h, lv_color_black(), 0);
    lv_obj_align(h, LV_ALIGN_BOTTOM_RIGHT, -2, 0);

    temp_label_ = t;
    humi_label_ = h;
}

void SensorDisplay::UpdateLabels(float celsius, float humidity) {
    if (temp_label_ == nullptr || humi_label_ == nullptr) {
        return;
    }
    char buf[16];

    // 只用 ASCII：内嵌 14px 字体含 ° 与 %，但为避免编码差异用 C 表示度
    snprintf(buf, sizeof(buf), "%.1fC", static_cast<double>(celsius));
    lv_label_set_text(static_cast<lv_obj_t*>(temp_label_), buf);

    snprintf(buf, sizeof(buf), "%.0f%%", static_cast<double>(humidity));
    lv_label_set_text(static_cast<lv_obj_t*>(humi_label_), buf);
}

void SensorDisplay::Initialize(Sht3xSensor* sensor) {
    sensor_ = sensor;
    if (sensor_ == nullptr || !sensor_->IsPresent()) {
        ESP_LOGI(TAG, "No sensor, display disabled");
        return;
    }

    // SetupUI 必须已完成，否则 LVGL 对象不可用
    auto display = Board::GetInstance().GetDisplay();
    if (display == nullptr || !display->IsSetupUICalled()) {
        ESP_LOGW(TAG, "Display UI not ready, sensor display skipped");
        return;
    }

    CreateLabels();

    esp_timer_create_args_t args = {
        .callback =
            [](void* arg) {
                auto self = static_cast<SensorDisplay*>(arg);
                // 切回主任务再动 LVGL
                Application::GetInstance().Schedule([self]() { self->Refresh(); });
            },
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "sensor_display",
        .skip_unhandled_events = true,
    };
    ESP_ERROR_CHECK(esp_timer_create(&args, &timer_));

    active_ = true;
    Refresh();
    SetAutoRefresh(true);
    ESP_LOGI(TAG, "Sensor display active (bottom-right)");
}

void SensorDisplay::SetAutoRefresh(bool enabled) {
    if (timer_ == nullptr) {
        return;
    }
    if (enabled && !auto_refresh_) {
        ESP_ERROR_CHECK(esp_timer_start_periodic(timer_, kRefreshIntervalUs));
        auto_refresh_ = true;
    } else if (!enabled && auto_refresh_) {
        ESP_ERROR_CHECK(esp_timer_stop(timer_));
        auto_refresh_ = false;
    }
}

void SensorDisplay::Refresh() {
    if (!active_ || sensor_ == nullptr) {
        return;
    }
    float celsius = 0.0f;
    float humidity = 0.0f;
    if (sensor_->Read(celsius, humidity) != ESP_OK) {
        return;  // 读失败保留上次显示，不闪烁
    }
    UpdateLabels(celsius, humidity);
}
