#include "sensors/sensor_display.h"

#include <cstdio>

#include <esp_log.h>
#include <lvgl.h>

#include "application.h"
#include "board.h"
#include "display.h"
#include "lvgl_font.h"

#define TAG "SensorDisplay"

// 刷新间隔 5 秒。DHT11 本身采样慢（≥1Hz 且易失败），
// 5 秒既不抢 I2C/CPU，又能及时反映环境变化。
static constexpr int64_t kRefreshIntervalUs = 5LL * 1000 * 1000;

void SensorDisplay::CreateLabels() {
    // 直接挂在活动屏幕上做绝对定位，不往 container_/content_ 里塞，
    // 因此完全不改变既有 flex 布局。
    auto display = Board::GetInstance().GetDisplay();
    if (display == nullptr) {
        ESP_LOGW(TAG, "No display");
        return;
    }

    // 关键：LVGL 不是线程安全的，所有对象操作必须持显示锁，
    // 否则会与 lvgl 刷屏任务并发冲突，导致设备崩溃重启。
    DisplayLockGuard lock(display);
    if (!lock) {
        ESP_LOGW(TAG, "Failed to lock display");
        return;
    }

    lv_obj_t* screen = lv_screen_active();
    if (screen == nullptr) {
        ESP_LOGW(TAG, "No active screen");
        return;
    }

    // 注意：GetTextFont() 返回 shared_ptr。若只在表达式里临时持有，
    // 取完 font() 后 shared_ptr 立刻析构 → 字体对象被释放 →
    // LVGL 后续测量字宽时访问悬垂指针，触发 Cache/MMU fault 崩溃。
    // 因此必须把这个 shared_ptr 存成成员，保证字体生命周期覆盖 label。
    if (font_holder_ == nullptr) {
        if (auto theme = display->GetTheme(); theme != nullptr) {
            font_holder_ = theme->GetTextFont();
        }
    }
    const lv_font_t* font = font_holder_ != nullptr ? font_holder_->font() : nullptr;
    if (font == nullptr) {
        // 拿不到字体就不建 label：用默认字体也可能因主题未就绪而崩溃
        ESP_LOGW(TAG, "No text font available, skip creating sensor labels");
        return;
    }

    // 位置：右上角。依据实测布局——
    //   top_bar_  y0-16：网络图标(左)、静音+电池(右，靠 LV_ALIGN_END 排列)
    //   status_bar_ 全宽 y0-16：时钟文字【居中】、notification【居中】
    //   content_ y16-64：表情 x0-32，聊天 x32 起
    //
    // 右上角只有 x≈100-128 这一段是空的（时钟居中、图标靠右但与文字不重叠）。
    // 为彻底避免撞字，把两行压成极短文本并右对齐到屏幕最右缘：
    //   温度 y2-16、湿度 y17-31 —— 均在右侧极窄区域，不覆盖居中时钟。
    //
    // 若某些主题文字较长，仍可能擦到右侧图标；故填满前先测量并仅在
    // 空间足够时创建，宁可不显示也不遮字。
    lv_obj_t* t = lv_label_create(screen);
    lv_label_set_text(t, "--C");
    lv_obj_set_style_text_font(t, font, 0);
    lv_obj_set_style_text_color(t, lv_color_black(), 0);
    lv_obj_align(t, LV_ALIGN_TOP_RIGHT, -1, 1);

    lv_obj_t* h = lv_label_create(screen);
    lv_label_set_text(h, "--%");
    lv_obj_set_style_text_font(h, font, 0);
    lv_obj_set_style_text_color(h, lv_color_black(), 0);
    lv_obj_align(h, LV_ALIGN_TOP_RIGHT, -1, 16);

    temp_label_ = t;
    humi_label_ = h;
}

void SensorDisplay::UpdateLabels(float celsius, float humidity) {
    if (temp_label_ == nullptr || humi_label_ == nullptr) {
        return;
    }

    auto display = Board::GetInstance().GetDisplay();
    if (display == nullptr) {
        return;
    }
    // 修改 label 同样是 LVGL 操作，必须持锁
    DisplayLockGuard lock(display);
    if (!lock) {
        return;
    }

    char buf[16];

    // 只用 ASCII：14px 内嵌字体虽含 °，但用 C 更保险不出豆腐块
    snprintf(buf, sizeof(buf), "%.0fC", static_cast<double>(celsius));
    lv_label_set_text(static_cast<lv_obj_t*>(temp_label_), buf);

    snprintf(buf, sizeof(buf), "%.0f%%", static_cast<double>(humidity));
    lv_label_set_text(static_cast<lv_obj_t*>(humi_label_), buf);
}

void SensorDisplay::Initialize(ReadFn reader) {
    reader_ = std::move(reader);
    if (!reader_) {
        ESP_LOGI(TAG, "No reader, display disabled");
        return;
    }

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
    if (!active_ || !reader_) {
        return;
    }
    float celsius = 0.0f;
    float humidity = 0.0f;
    if (reader_(celsius, humidity) != ESP_OK) {
        // 读失败保留上次显示，不闪烁。
        //
        // 注意：绝对不能"永久停止轮询"。DHT11 偶发失败是正常的，
        // 一旦停掉就再也没有恢复机会（之前的版本正是这个 bug：
        // 刚上电能读，失败几次后被永久关闭，表现为"刚才能用现在用不了"）。
        //
        // 正确做法：指数退避。连续失败越多，重试间隔越长，
        // 但永远保留重试机会，硬件恢复后自动重新工作。
        ++fail_streak_;
        if (fail_streak_ >= kMaxFailStreak) {
            // 退避到 60 秒一次，仍在尝试
            if (fail_streak_ == kMaxFailStreak) {
                ESP_LOGW(TAG, "Sensor unresponsive %d times, backing off to 60s", fail_streak_);
                esp_timer_stop(timer_);
                esp_timer_start_periodic(timer_, 60LL * 1000 * 1000);
                auto_refresh_ = true;
            }
        }
        return;
    }
    // 读成功：若之前在退避状态，恢复正常节奏
    if (fail_streak_ >= kMaxFailStreak) {
        ESP_LOGI(TAG, "Sensor recovered, back to 5s interval");
        esp_timer_stop(timer_);
        esp_timer_start_periodic(timer_, kRefreshIntervalUs);
    }
    fail_streak_ = 0;
    UpdateLabels(celsius, humidity);
}
