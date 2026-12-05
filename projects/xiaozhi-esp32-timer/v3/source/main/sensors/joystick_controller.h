#ifndef JOYSTICK_CONTROLLER_H
#define JOYSTICK_CONTROLLER_H

#include <cstdint>
#include <functional>

#include <driver/gpio.h>
#include <esp_adc/adc_oneshot.h>
#include <esp_err.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

// 摇杆动作
enum class JoyAction {
    kNone,
    kPress,        // 下压短按
    kLongPress,    // 下压长按
    kUp,
    kDown,
    kLeft,
    kRight,
};

// 摇杆控制器：独立任务轮询 ADC 与按键，做去抖和动作识别。
//
// 设计要点（避免阻塞主任务与看门狗）：
//  * 独立 FreeRTOS 任务，20ms 周期 vTaskDelay 让出 CPU
//  * 所有事件通过回调抛出，回调里只做轻量操作
//  * ADC 读失败不 abort（对比原来运行期 ESP_ERROR_CHECK 的致命问题）
class JoystickController {
public:
    struct Config {
        gpio_num_t sw_gpio = GPIO_NUM_NC;
        adc_unit_t adc_unit = ADC_UNIT_1;
        adc_channel_t x_channel = ADC_CHANNEL_0;
        adc_channel_t y_channel = ADC_CHANNEL_1;
        // 死区：偏离中位超过该值才认为有方向。
        // 默认 600（约满量程 15%），比之前 1200 灵敏一倍。
        int deadzone = 600;
        int center = -1;          // -1 = 启动时自动校准中位
        int long_press_ms = 800;
    };

    using ActionCallback = std::function<void(JoyAction)>;
    using PressCallback = std::function<void(bool pressed)>;

    JoystickController() = default;
    ~JoystickController();

    JoystickController(const JoystickController&) = delete;
    JoystickController& operator=(const JoystickController&) = delete;

    // 初始化 ADC 与按键 GPIO，失败返回错误码（不 abort）
    esp_err_t Initialize(const Config& cfg);

    // 注册动作回调
    void OnAction(ActionCallback cb) { action_cb_ = std::move(cb); }

    // 启动/停止轮询任务
    void Start();
    void Stop();

    // 读取当前原始值（供 MCP 工具使用，非阻塞）
    esp_err_t ReadRaw(int& x, int& y, bool& pressed);

private:
    static void TaskEntry(void* arg);
    void TaskLoop();
    // 单次采样，读失败返回 false
    bool Sample(int& x, int& y, bool& pressed);

    Config cfg_;
    adc_oneshot_unit_handle_t adc_ = nullptr;
    TaskHandle_t task_ = nullptr;
    volatile bool running_ = false;

    ActionCallback action_cb_;

    // 方向去抖状态
    JoyAction last_dir_ = JoyAction::kNone;
    int stable_ticks_ = 0;

    // 按键状态
    bool btn_down_ = false;
    bool long_fired_ = false;
    int64_t btn_down_since_us_ = 0;
    // 去抖计数（连续采样数）
    int press_ticks_ = 0;
    int release_ticks_ = 0;

    // 自动校准：启动时静止采样求中位
    int calib_center_x_ = 2048;
    int calib_center_y_ = 2048;
    // 运行中观测到的极值（用于诊断摇杆实际行程是否够大）
    int min_x_ = 4095, max_x_ = 0, min_y_ = 4095, max_y_ = 0;
    void Calibrate();
};

#endif  // JOYSTICK_CONTROLLER_H
