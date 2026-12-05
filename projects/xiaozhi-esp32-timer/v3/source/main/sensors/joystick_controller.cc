#include "sensors/joystick_controller.h"

#include <esp_log.h>
#include <esp_timer.h>

#include <cmath>

#define TAG "Joystick"

static constexpr int kPollIntervalMs = 20;
// 方向需要连续稳定这么多拍才触发，避免抖动弹跳
static constexpr int kStableTicksNeeded = 3;
// 触发一次方向后，回到中位才允许再次触发
static constexpr int kBounceGuardTicks = 2;

JoystickController::~JoystickController() {
    Stop();
    if (adc_ != nullptr) {
        adc_oneshot_del_unit(adc_);
        adc_ = nullptr;
    }
}

esp_err_t JoystickController::Initialize(const Config& cfg) {
    cfg_ = cfg;

    // 按键：输入 + 上拉（摇杆按下接地）
    if (cfg_.sw_gpio != GPIO_NUM_NC) {
        gpio_config_t io = {};
        io.pin_bit_mask = 1ULL << static_cast<uint32_t>(cfg_.sw_gpio);
        io.mode = GPIO_MODE_INPUT;
        io.pull_up_en = GPIO_PULLUP_ENABLE;
        io.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io.intr_type = GPIO_INTR_DISABLE;
        esp_err_t err = gpio_config(&io);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "gpio_config failed: %s", esp_err_to_name(err));
            return err;
        }
    }

    // ADC
    adc_oneshot_unit_init_cfg_t unit_cfg = {};
    unit_cfg.unit_id = cfg_.adc_unit;
    esp_err_t err = adc_oneshot_new_unit(&unit_cfg, &adc_);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "adc_oneshot_new_unit failed: %s", esp_err_to_name(err));
        return err;
    }

    adc_oneshot_chan_cfg_t chan_cfg = {};
    chan_cfg.atten = ADC_ATTEN_DB_12;
    chan_cfg.bitwidth = ADC_BITWIDTH_DEFAULT;

    err = adc_oneshot_config_channel(adc_, cfg_.x_channel, &chan_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "config X channel failed: %s", esp_err_to_name(err));
        return err;
    }
    err = adc_oneshot_config_channel(adc_, cfg_.y_channel, &chan_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "config Y channel failed: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "Joystick ready (SW=GPIO%d)", static_cast<int>(cfg_.sw_gpio));
    return ESP_OK;
}

void JoystickController::Start() {
    if (task_ != nullptr) {
        return;
    }
    running_ = true;
    BaseType_t ret = xTaskCreate(TaskEntry, "joystick", 3072, this, 3, &task_);
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create task");
        running_ = false;
        task_ = nullptr;
    }
}

void JoystickController::Stop() {
    running_ = false;
    if (task_ != nullptr) {
        // 等任务自行退出
        vTaskDelay(pdMS_TO_TICKS(kPollIntervalMs * 2));
        task_ = nullptr;
    }
}

void JoystickController::TaskEntry(void* arg) {
    auto* self = static_cast<JoystickController*>(arg);
    self->TaskLoop();
    self->task_ = nullptr;
    vTaskDelete(nullptr);
}

bool JoystickController::Sample(int& x, int& y, bool& pressed) {
    if (adc_ == nullptr) {
        return false;
    }
    // 注意：这里不能 ESP_ERROR_CHECK，读失败只返回 false
    int xv = 0;
    int yv = 0;
    if (adc_oneshot_read(adc_, cfg_.x_channel, &xv) != ESP_OK) {
        return false;
    }
    if (adc_oneshot_read(adc_, cfg_.y_channel, &yv) != ESP_OK) {
        return false;
    }
    x = xv;
    y = yv;
    pressed = (cfg_.sw_gpio != GPIO_NUM_NC) && (gpio_get_level(cfg_.sw_gpio) == 0);
    return true;
}

esp_err_t JoystickController::ReadRaw(int& x, int& y, bool& pressed) {
    if (adc_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    int xv = 0;
    int yv = 0;
    if (adc_oneshot_read(adc_, cfg_.x_channel, &xv) != ESP_OK) {
        return ESP_FAIL;
    }
    if (adc_oneshot_read(adc_, cfg_.y_channel, &yv) != ESP_OK) {
        return ESP_FAIL;
    }
    x = xv;
    y = yv;
    pressed = (cfg_.sw_gpio != GPIO_NUM_NC) && (gpio_get_level(cfg_.sw_gpio) == 0);
    return ESP_OK;
}

void JoystickController::Calibrate() {
    // 启动时摇杆应处于静止居中，采样取平均作为中位。
    // 这样即使摇杆原点不在 2048（机械/ADC 偏差），也能正确定位中心。
    constexpr int kSamples = 16;
    int64_t sx = 0;
    int64_t sy = 0;
    int n = 0;
    for (int i = 0; i < kSamples; ++i) {
        int x = 0;
        int y = 0;
        bool pressed = false;
        if (Sample(x, y, pressed)) {
            sx += x;
            sy += y;
            ++n;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (n > 0) {
        calib_center_x_ = static_cast<int>(sx / n);
        calib_center_y_ = static_cast<int>(sy / n);
    }
    ESP_LOGI(TAG, "Calibrated center: X=%d Y=%d (deadzone=%d)", calib_center_x_,
             calib_center_y_, cfg_.deadzone);
}

void JoystickController::TaskLoop() {
    ESP_LOGI(TAG, "Joystick task started");

    // 先校准中位
    if (cfg_.center < 0) {
        Calibrate();
    } else {
        calib_center_x_ = cfg_.center;
        calib_center_y_ = cfg_.center;
    }

    while (running_) {
        int x = 0;
        int y = 0;
        bool pressed = false;

        if (!Sample(x, y, pressed)) {
            vTaskDelay(pdMS_TO_TICKS(kPollIntervalMs));
            continue;
        }

        const int64_t now_us = esp_timer_get_time();

        // ── 按键处理（带去抖）──
        // 实测日志：不滤波时机械抖动会把一次按压识别成十几次，
        // 表现为灯疯狂闪烁。用连续采样计数去抖，60ms 稳定才算数。
        constexpr int kDebounce = 3;  // 20ms × 3 = 60ms

        if (pressed) {
            ++press_ticks_;
            release_ticks_ = 0;
        } else {
            ++release_ticks_;
            press_ticks_ = 0;
        }

        if (!btn_down_ && press_ticks_ >= kDebounce) {
            btn_down_ = true;
            long_fired_ = false;
            btn_down_since_us_ = now_us;
        } else if (btn_down_ && release_ticks_ >= kDebounce) {
            btn_down_ = false;
            if (!long_fired_ && action_cb_) {
                action_cb_(JoyAction::kPress);
            }
            long_fired_ = false;
        }

        // 长按：按住不放超过阈值
        if (btn_down_ && !long_fired_ &&
            (now_us - btn_down_since_us_) >= (int64_t)cfg_.long_press_ms * 1000) {
            long_fired_ = true;
            if (action_cb_) {
                action_cb_(JoyAction::kLongPress);
            }
        }

        // ── 方向处理（用校准中位，取偏离更大的一轴）──
        const int dx = x - calib_center_x_;
        const int dy = y - calib_center_y_;

        // 记录极值，便于诊断摇杆实际行程（推到底能到多大）
        if (x < min_x_) min_x_ = x;
        if (x > max_x_) max_x_ = x;
        if (y < min_y_) min_y_ = y;
        if (y > max_y_) max_y_ = y;

        JoyAction dir = JoyAction::kNone;

        if (std::abs(dx) > cfg_.deadzone || std::abs(dy) > cfg_.deadzone) {
            if (std::abs(dx) >= std::abs(dy)) {
                dir = (dx > 0) ? JoyAction::kLeft : JoyAction::kRight;
            } else {
                dir = (dy > 0) ? JoyAction::kDown : JoyAction::kUp;
            }
        }

        // 去抖：同方向连续稳定才触发
        if (dir == last_dir_) {
            if (dir != JoyAction::kNone && stable_ticks_ < kStableTicksNeeded) {
                ++stable_ticks_;
                if (stable_ticks_ == kStableTicksNeeded && action_cb_) {
                    ESP_LOGI(TAG, "Direction triggered: dx=%d dy=%d", dx, dy);
                    action_cb_(dir);
                }
            }
        } else {
            last_dir_ = dir;
            stable_ticks_ = 0;
        }

        vTaskDelay(pdMS_TO_TICKS(kPollIntervalMs));
    }

    ESP_LOGI(TAG, "Joystick task stopped");
}
