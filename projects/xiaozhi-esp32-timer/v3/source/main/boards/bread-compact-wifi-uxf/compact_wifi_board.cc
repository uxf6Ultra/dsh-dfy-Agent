#include "wifi_board.h"
#include "codecs/no_audio_codec.h"
#include "display/oled_display.h"
#include "system_reset.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "mcp_server.h"
#include "lamp_controller.h"
#include "led/single_led.h"
#include "assets/lang_config.h"
#include "sensors/dht11_sensor.h"
#include "sensors/sensor_display.h"
#include "sensors/joystick_controller.h"

#include <esp_log.h>
#include <driver/i2c_master.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>

// --- 新增的头文件 ---
#include <esp_timer.h>
#include <esp_adc/adc_oneshot.h>
#include <esp_rom_sys.h>
#include <driver/ledc.h>  // 新增：用于控制 RGB 的 PWM
// --------------------

#ifdef SH1106
#include <esp_lcd_panel_sh1106.h>
#endif

#define TAG "CompactWifiBoard"

// ================= 摇杆和超声波驱动 =================
// 注意：初始化失败只记录日志并返回错误，绝不用 ESP_ERROR_CHECK，
// 否则外设缺失会直接 abort 导致设备无限重启。

void InitUltrasonicPins() {
    gpio_config_t trig = {};
    trig.pin_bit_mask = 1ULL << static_cast<uint32_t>(ULTRA_TRIG_GPIO);
    trig.mode = GPIO_MODE_OUTPUT;
    trig.pull_up_en = GPIO_PULLUP_DISABLE;
    trig.pull_down_en = GPIO_PULLDOWN_DISABLE;
    trig.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&trig);

    gpio_config_t echo = {};
    echo.pin_bit_mask = 1ULL << static_cast<uint32_t>(ULTRA_ECHO_GPIO);
    echo.mode = GPIO_MODE_INPUT;
    echo.pull_up_en = GPIO_PULLUP_DISABLE;
    echo.pull_down_en = GPIO_PULLDOWN_ENABLE;  // ECHO 悬空时拉到低，避免忙等
    echo.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&echo);

    gpio_set_level((gpio_num_t)ULTRA_TRIG_GPIO, 0);
}

int GetUltrasonicDistance() {
    gpio_set_level((gpio_num_t)ULTRA_TRIG_GPIO, 0);
    esp_rom_delay_us(2);
    gpio_set_level((gpio_num_t)ULTRA_TRIG_GPIO, 1);
    esp_rom_delay_us(10);
    gpio_set_level((gpio_num_t)ULTRA_TRIG_GPIO, 0);

    // 忙等会让出调度：每轮检查后 vTaskDelay(1)，避免饿死看门狗任务。
    // 超时从 30ms 收紧到 25ms（HC-SR04 最大测距约 25ms 回波）。
    int64_t start_wait = esp_timer_get_time();
    while (gpio_get_level((gpio_num_t)ULTRA_ECHO_GPIO) == 0) {
        if (esp_timer_get_time() - start_wait > 25000) return -1;
        vTaskDelay(1);  // 让出 CPU，防 WDT
    }

    int64_t start_pulse = esp_timer_get_time();
    while (gpio_get_level((gpio_num_t)ULTRA_ECHO_GPIO) == 1) {
        if (esp_timer_get_time() - start_pulse > 25000) return -1;
        esp_rom_delay_us(10);  // 高电平期间保持高精度，但总时长 <25ms
    }
    int64_t end_pulse = esp_timer_get_time();

    int64_t us = end_pulse - start_pulse;
    if (us <= 0) return -1;
    return static_cast<int>(us * 0.0343 / 2);
}

// ================= 新增：外接 RGB 灯类 =================
class CustomRgbLed : public Led {
public:
    CustomRgbLed() {
        ledc_timer_config_t timer_conf = {
            .speed_mode = LEDC_LOW_SPEED_MODE,
            .duty_resolution = LEDC_TIMER_8_BIT,
            .timer_num = LEDC_TIMER_0,
            .freq_hz = 5000,
            .clk_cfg = LEDC_AUTO_CLK
        };
        ledc_timer_config(&timer_conf);

        ledc_channel_config_t ch_r = { .gpio_num = 15, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = LEDC_CHANNEL_0, .intr_type = LEDC_INTR_DISABLE, .timer_sel = LEDC_TIMER_0, .duty = 0, .hpoint = 0 };
        ledc_channel_config(&ch_r);
        
        ledc_channel_config_t ch_g = { .gpio_num = 16, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = LEDC_CHANNEL_1, .intr_type = LEDC_INTR_DISABLE, .timer_sel = LEDC_TIMER_0, .duty = 0, .hpoint = 0 };
        ledc_channel_config(&ch_g);
        
        ledc_channel_config_t ch_b = { .gpio_num = 17, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = LEDC_CHANNEL_2, .intr_type = LEDC_INTR_DISABLE, .timer_sel = LEDC_TIMER_0, .duty = 0, .hpoint = 0 };
        ledc_channel_config(&ch_b);
    }

    void SetColor(uint8_t r, uint8_t g, uint8_t b) {
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, r);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, g);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1);
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_2, b);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_2);
    }

    virtual void OnStateChanged() override {
        auto state = Application::GetInstance().GetDeviceState();
        switch (state) {
            case kDeviceStateIdle:       SetColor(0, 255, 0); break;   // 待机：绿色
            case kDeviceStateListening:  SetColor(0, 0, 255); break;   // 聆听：蓝色
            case kDeviceStateSpeaking:   SetColor(128, 0, 128); break; // 说话：紫色
            case kDeviceStateConnecting: SetColor(255, 255, 0); break; // 配网/连接：黄色
            default:                     SetColor(0, 0, 0); break;     // 关闭
        }
    }
};
// ======================================================


class CompactWifiBoard : public WifiBoard {
private:
    i2c_master_bus_handle_t display_i2c_bus_;
    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    Display* display_ = nullptr;
    std::unique_ptr<Dht11Sensor> sensor_;  // DHT11 温湿度传感器（单总线，GPIO21）
    std::unique_ptr<JoystickController> joystick_;
    LampController* lamp_ = nullptr;       // GPIO18 灯，由摇杆下压控制
    bool lamp_on_ = false;
    Button boot_button_;
    Button touch_button_;
    Button volume_up_button_;
    Button volume_down_button_;

    void InitializeDisplayI2c() {
        i2c_master_bus_config_t bus_config = {
            .i2c_port = (i2c_port_t)0,
            .sda_io_num = DISPLAY_SDA_PIN,
            .scl_io_num = DISPLAY_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags = {
                .enable_internal_pullup = 1,
            },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&bus_config, &display_i2c_bus_));
    }

    void InitializeSsd1306Display() {
        esp_lcd_panel_io_i2c_config_t io_config = {
            .dev_addr = 0x3C,
            .scl_speed_hz = 400 * 1000,
            .control_phase_bytes = 1,
            .dc_bit_offset = 6,
            .lcd_cmd_bits = 8,
            .lcd_param_bits = 8,
            .on_color_trans_done = nullptr,
            .user_ctx = nullptr,
            .flags = {
                .dc_low_on_data = 0,
                .disable_control_phase = 0,
            },
        };

        ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(display_i2c_bus_, &io_config, &panel_io_));
        ESP_LOGI(TAG, "Install SSD1306 driver");
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = GPIO_NUM_NC;
        panel_config.bits_per_pixel = 1;

        esp_lcd_panel_ssd1306_config_t ssd1306_config = {
            .height = static_cast<uint8_t>(DISPLAY_HEIGHT),
        };
        panel_config.vendor_config = &ssd1306_config;

#ifdef SH1106
        ESP_ERROR_CHECK(esp_lcd_new_panel_sh1106(panel_io_, &panel_config, &panel_));
#else
        ESP_ERROR_CHECK(esp_lcd_new_panel_ssd1306(panel_io_, &panel_config, &panel_));
#endif
        ESP_LOGI(TAG, "SSD1306 driver installed");

        ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_));
        if (esp_lcd_panel_init(panel_) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize display");
            display_ = new NoDisplay();
            return;
        }
        ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel_, false));
        ESP_LOGI(TAG, "Turning display on");
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));

        display_ = new OledDisplay(panel_io_, panel_, DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            app.ToggleChatState();
        });
        touch_button_.OnPressDown([this]() {
            Application::GetInstance().StartListening();
        });
        touch_button_.OnPressUp([this]() {
            Application::GetInstance().StopListening();
        });

        volume_up_button_.OnClick([this]() {
            auto codec = GetAudioCodec();
            auto volume = codec->output_volume() + 10;
            if (volume > 100) {
                volume = 100;
            }
            codec->SetOutputVolume(volume);
            GetDisplay()->ShowNotification(Lang::Strings::VOLUME + std::to_string(volume));
        });

        volume_up_button_.OnLongPress([this]() {
            GetAudioCodec()->SetOutputVolume(100);
            GetDisplay()->ShowNotification(Lang::Strings::MAX_VOLUME);
        });

        volume_down_button_.OnClick([this]() {
            auto codec = GetAudioCodec();
            auto volume = codec->output_volume() - 10;
            if (volume < 0) {
                volume = 0;
            }
            codec->SetOutputVolume(volume);
            GetDisplay()->ShowNotification(Lang::Strings::VOLUME + std::to_string(volume));
        });

        volume_down_button_.OnLongPress([this]() {
            GetAudioCodec()->SetOutputVolume(0);
            GetDisplay()->ShowNotification(Lang::Strings::MUTED);
        });
    }

    void InitializeTools() {
        static LampController lamp(LAMP_GPIO);
        lamp_ = &lamp;
    }

    // ── 摇杆：下压开关灯，方向键做快捷播报 ──
    void InitializeJoystick() {
        joystick_ = std::make_unique<JoystickController>();

        JoystickController::Config cfg;
        cfg.sw_gpio = (gpio_num_t)JOY_SW_GPIO;
        cfg.adc_unit = ADC_UNIT_1;
        // GPIO1 = ADC1_CH0，GPIO2 = ADC1_CH1
        cfg.x_channel = ADC_CHANNEL_0;
        cfg.y_channel = ADC_CHANNEL_1;
        cfg.deadzone = 600;   // 比原来 1200 灵敏一倍，配合自动校准
        cfg.center = -1;      // -1 = 启动时自动校准中位
        cfg.long_press_ms = 800;

        if (joystick_->Initialize(cfg) != ESP_OK) {
            ESP_LOGW(TAG, "Joystick init failed, feature disabled");
            joystick_.reset();
            return;
        }

        joystick_->OnAction([this](JoyAction action) {
            // 回调运行在摇杆任务里，不能直接碰 LVGL / 音频，
            // 统一切回主任务执行。
            Application::GetInstance().Schedule([this, action]() { HandleJoyAction(action); });
        });

        joystick_->Start();
        ESP_LOGI(TAG, "Joystick ready: press=lamp toggle, up/down/left/right=report");
    }

    // 在主任务中执行摇杆动作
    void HandleJoyAction(JoyAction action) {
        auto display = GetDisplay();
        switch (action) {
            case JoyAction::kPress: {
                // 下压：翻转 GPIO18 灯
                if (lamp_ == nullptr) {
                    break;
                }
                lamp_on_ = !lamp_on_;
                gpio_set_level((gpio_num_t)LAMP_GPIO, lamp_on_ ? 1 : 0);
                char buf[24];
                snprintf(buf, sizeof(buf), "Lamp %s", lamp_on_ ? "ON" : "OFF");
                display->ShowNotification(buf, 1500);
                ESP_LOGI(TAG, "Joystick press -> lamp %s", lamp_on_ ? "on" : "off");
                // 不用 AskAi：服务器拒绝 listen/detect 发长文本
                break;
            }
            case JoyAction::kLongPress: {
                // 长按：强制关灯
                lamp_on_ = false;
                gpio_set_level((gpio_num_t)LAMP_GPIO, 0);
                display->ShowNotification("Lamp OFF", 1500);
                ESP_LOGI(TAG, "Joystick long press -> lamp off");
                break;
            }
            case JoyAction::kUp: {
                // 上推：超声波测距
                ReportDistance();
                break;
            }
            case JoyAction::kDown: {
                // 下推：温湿度汇报
                ReportTemperatureHumidity();
                break;
            }
            case JoyAction::kLeft: {
                // 左推：仅温度
                ReportTemperature();
                break;
            }
            case JoyAction::kRight: {
                // 右推：仅湿度
                ReportHumidity();
                break;
            }
            case JoyAction::kNone:
                break;
        }
    }

    // ── 本地语音播报 ──
    // 用项目已内置的 OGG_0~OGG_9 数字音逐位播放。
    // 这是当前唯一可行方案：
    //   * 离线 ESP-TTS 需 2.8MB 音色库，app 分区仅剩 1.49MB → 放不下
    //   * 服务器 TTS 明确拒绝：ERROR: Detect is only for wake words
    void PlayDigits(int value) {
        if (value < 0) {
            return;
        }
        auto& audio = Application::GetInstance().GetAudioService();
        for (char ch : std::to_string(value)) {
            auto sound = DigitSound(ch);
            if (!sound.empty()) {
                audio.PlaySound(sound);
            }
        }
    }

    static std::string_view DigitSound(char ch) {
        switch (ch) {
            case '0': return Lang::Sounds::OGG_0;
            case '1': return Lang::Sounds::OGG_1;
            case '2': return Lang::Sounds::OGG_2;
            case '3': return Lang::Sounds::OGG_3;
            case '4': return Lang::Sounds::OGG_4;
            case '5': return Lang::Sounds::OGG_5;
            case '6': return Lang::Sounds::OGG_6;
            case '7': return Lang::Sounds::OGG_7;
            case '8': return Lang::Sounds::OGG_8;
            case '9': return Lang::Sounds::OGG_9;
            default: return {};
        }
    }

    // ── 上推：超声波测距 ──
    void ReportDistance() {
        auto display = GetDisplay();
        int dist = GetUltrasonicDistance();
        if (dist < 0) {
            display->ShowNotification("No echo", 2000);
            ESP_LOGW(TAG, "Ultrasonic: no echo");
            return;
        }
        char buf[32];
        snprintf(buf, sizeof(buf), "%d cm", dist);
        display->ShowNotification(buf, 2500);
        display->SetChatMessage("assistant", buf);
        ESP_LOGI(TAG, "Ultrasonic: %d cm", dist);
        // 语音：把数字念出来（厘米）
        PlayDigits(dist);
    }

    // ── 下推：温湿度一起报 ──
    void ReportTemperatureHumidity() {
        auto display = GetDisplay();
        float c = 0.0f;
        float h = 0.0f;
        if (!sensor_ || sensor_->Read(c, h) != ESP_OK) {
            display->ShowNotification("Sensor error", 2000);
            ESP_LOGW(TAG, "DHT11 read failed");
            return;
        }
        char buf[24];
        snprintf(buf, sizeof(buf), "%.0fC %.0f%%", static_cast<double>(c), static_cast<double>(h));
        display->ShowNotification(buf, 2500);
        display->SetChatMessage("assistant", buf);
        ESP_LOGI(TAG, "Temp/Humi: %.0f C %.0f %%", static_cast<double>(c), static_cast<double>(h));
        PlayDigits(static_cast<int>(c));
        PlayDigits(static_cast<int>(h));
    }

    // ── 左推：只报温度 ──
    void ReportTemperature() {
        auto display = GetDisplay();
        float c = 0.0f;
        float h = 0.0f;
        if (!sensor_ || sensor_->Read(c, h) != ESP_OK) {
            display->ShowNotification("Sensor error", 2000);
            ESP_LOGW(TAG, "DHT11 read failed");
            return;
        }
        char buf[16];
        snprintf(buf, sizeof(buf), "%.0fC", static_cast<double>(c));
        display->ShowNotification(buf, 2500);
        display->SetChatMessage("assistant", buf);
        ESP_LOGI(TAG, "Temp: %.0f C", static_cast<double>(c));
        PlayDigits(static_cast<int>(c));
    }

    // ── 右推：只报湿度 ──
    void ReportHumidity() {
        auto display = GetDisplay();
        float c = 0.0f;
        float h = 0.0f;
        if (!sensor_ || sensor_->Read(c, h) != ESP_OK) {
            display->ShowNotification("Sensor error", 2000);
            ESP_LOGW(TAG, "DHT11 read failed");
            return;
        }
        char buf[16];
        snprintf(buf, sizeof(buf), "%.0f%%", static_cast<double>(h));
        display->ShowNotification(buf, 2500);
        display->SetChatMessage("assistant", buf);
        ESP_LOGI(TAG, "Humi: %.0f %%", static_cast<double>(h));
        PlayDigits(static_cast<int>(h));
    }

public:
    CompactWifiBoard() :
        boot_button_(BOOT_BUTTON_GPIO),
        touch_button_(TOUCH_BUTTON_GPIO),
        volume_up_button_(VOLUME_UP_BUTTON_GPIO),
        volume_down_button_(VOLUME_DOWN_BUTTON_GPIO) {
        
        // 1. 初始化屏幕、按键和灯
        InitializeDisplayI2c();
        InitializeSsd1306Display();
        InitializeButtons();
        InitializeTools();

        // 2. 初始化超声波引脚与摇杆控制器
        InitUltrasonicPins();
        InitializeJoystick();

        // 3. 注册 MCP 工具
        auto& mcp_server = McpServer::GetInstance();
        
        mcp_server.AddTool("self.joystick.get_position",
            "获取摇杆X/Y轴数值(0-4095)和按键是否按下。用于判断摇杆当前姿态。",
            PropertyList(),
            [this](const PropertyList&) -> ToolResult {
                int x = 0, y = 0;
                bool pressed = false;
                // 用 ReadRaw 而非 ESP_ERROR_CHECK：运行期读失败不能 abort 重启
                if (!joystick_ || joystick_->ReadRaw(x, y, pressed) != ESP_OK) {
                    return std::unexpected("Joystick not available");
                }
                char buf[64];
                snprintf(buf, sizeof(buf), "{\"x\":%d,\"y\":%d,\"pressed\":%s}", x, y,
                         pressed ? "true" : "false");
                return std::string(buf);
            });

        mcp_server.AddTool("self.ultrasonic.get_distance", "获取前方障碍物的距离(厘米)", PropertyList(),
            [](const PropertyList&) -> ReturnValue {
                int dist = GetUltrasonicDistance();
                if (dist < 0) return std::string("测量超时");
                char buf[32];
                snprintf(buf, sizeof(buf), "%d cm", dist);
                return std::string(buf);
            });

        // 4. 初始化温湿度传感器（复用屏幕的 I2C 总线）
        InitializeSensor();
    }

    // 温湿度传感器：DHT11（单总线，蓝色格栅 3 针模块）
    // 数据脚接 GPIO21（本板空闲），VCC=3.3V，GND=GND
    void InitializeSensor() {
        sensor_ = std::make_unique<Dht11Sensor>(SENSOR_DHT11_GPIO);
        if (sensor_->Initialize() != ESP_OK) {
            ESP_LOGW(TAG, "DHT11 init failed, sensor feature disabled");
            sensor_.reset();
            return;
        }

        auto& mcp_server = McpServer::GetInstance();
        mcp_server.AddTool(
            "self.sensor.get_temperature_humidity",
            "获取当前环境的温度和湿度。用户问「现在多少度」「室内湿度多少」「热不热」时使用。\n"
            "Return: JSON，含 temperature(摄氏度) 与 humidity(百分比)。",
            PropertyList(), [this](const PropertyList&) -> ToolResult {
                float celsius = 0.0f;
                float humidity = 0.0f;
                if (!sensor_ || sensor_->Read(celsius, humidity) != ESP_OK) {
                    return std::unexpected("Sensor read failed");
                }
                char buf[96];
                snprintf(buf, sizeof(buf),
                         "{\"temperature\":%.1f,\"humidity\":%.1f}", static_cast<double>(celsius),
                         static_cast<double>(humidity));
                return std::string(buf);
            });

        ESP_LOGI(TAG, "DHT11 temperature/humidity sensor ready");
    }

    // ================= 修改：使用我们自己的 RGB 灯 =================
    virtual Led* GetLed() override {
        static CustomRgbLed led;  // 替换了原来的 SingleLed
        return &led;
    }

    virtual AudioCodec* GetAudioCodec() override {
#ifdef AUDIO_I2S_METHOD_SIMPLEX
        static NoAudioCodecSimplex audio_codec(AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_SPK_GPIO_BCLK, AUDIO_I2S_SPK_GPIO_LRCK, AUDIO_I2S_SPK_GPIO_DOUT, AUDIO_I2S_MIC_GPIO_SCK, AUDIO_I2S_MIC_GPIO_WS, AUDIO_I2S_MIC_GPIO_DIN);
#else
        static NoAudioCodecDuplex audio_codec(AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN);
#endif
        return &audio_codec;
    }

    virtual Display* GetDisplay() override {
        return display_;
    }

    // 供 Application 挂接温湿度显示：返回类型安全的读取回调
    virtual std::function<esp_err_t(float&, float&)> GetEnvReader() override {
        if (!sensor_) {
            return nullptr;
        }
        return [this](float& c, float& h) { return sensor_->Read(c, h); };
    }};

DECLARE_BOARD(CompactWifiBoard);