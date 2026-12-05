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
#include "sensors/sht3x_sensor.h"
#include "sensors/sensor_display.h"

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

// ================= 新增：摇杆和超声波驱动 =================
adc_oneshot_unit_handle_t adc1_handle; // 新增 ADC 句柄

void InitUserSensors() {
    // 1. 初始化新版 ADC1
    adc_oneshot_unit_init_cfg_t init_config1 = {
        .unit_id = ADC_UNIT_1,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&init_config1, &adc1_handle));

    // 2. 配置摇杆的 X 和 Y 轴引脚 (GPIO 1 和 GPIO 2 对应 ADC1 的通道 0 和 1)
    adc_oneshot_chan_cfg_t config = {
        .atten = ADC_ATTEN_DB_12, // v6.1 中 11dB 已更名为 12dB
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc1_handle, ADC_CHANNEL_0, &config)); // GPIO 1
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc1_handle, ADC_CHANNEL_1, &config)); // GPIO 2
    
    // 3. 摇杆按键初始化
    gpio_set_direction((gpio_num_t)JOY_SW_GPIO, GPIO_MODE_INPUT);
    gpio_pullup_en((gpio_num_t)JOY_SW_GPIO);

    // 4. 超声波引脚初始化
    gpio_set_direction((gpio_num_t)ULTRA_TRIG_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_direction((gpio_num_t)ULTRA_ECHO_GPIO, GPIO_MODE_INPUT);
}

int GetUltrasonicDistance() {
    gpio_set_level((gpio_num_t)ULTRA_TRIG_GPIO, 0);
    esp_rom_delay_us(2);
    gpio_set_level((gpio_num_t)ULTRA_TRIG_GPIO, 1);
    esp_rom_delay_us(10);
    gpio_set_level((gpio_num_t)ULTRA_TRIG_GPIO, 0);

    int64_t start_wait = esp_timer_get_time();
    while (gpio_get_level((gpio_num_t)ULTRA_ECHO_GPIO) == 0) {
        if (esp_timer_get_time() - start_wait > 30000) return -1;
    }
    
    int64_t start_pulse = esp_timer_get_time();
    while (gpio_get_level((gpio_num_t)ULTRA_ECHO_GPIO) == 1) {
        if (esp_timer_get_time() - start_pulse > 30000) return -1;
    }
    int64_t end_pulse = esp_timer_get_time();
    
    return (end_pulse - start_pulse) * 0.0343 / 2;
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
    std::unique_ptr<Sht3xSensor> sensor_;  // 温湿度传感器（挂在屏幕 I2C 总线上）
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

        // 2. 初始化摇杆和超声波
        InitUserSensors();

        // 3. 注册 MCP 工具
        auto& mcp_server = McpServer::GetInstance();
        
        mcp_server.AddTool("self.joystick.get_position", "获取摇杆X/Y轴数值(0-4095)和按键是否按下", PropertyList(),
            [](const PropertyList&) -> ReturnValue {
                                int x = 0, y = 0;
                ESP_ERROR_CHECK(adc_oneshot_read(adc1_handle, ADC_CHANNEL_0, &x));
                ESP_ERROR_CHECK(adc_oneshot_read(adc1_handle, ADC_CHANNEL_1, &y));
                bool pressed = (gpio_get_level((gpio_num_t)JOY_SW_GPIO) == 0);
                char buf[64];
                snprintf(buf, sizeof(buf), "{\"x\":%d, \"y\":%d, \"pressed\":%s}", x, y, pressed ? "true" : "false");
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

    // 温湿度传感器：SHT30/SHT31/SHT35，与 OLED 共用 I2C（SDA=8, SCL=9）
    void InitializeSensor() {
        sensor_ = std::make_unique<Sht3xSensor>(display_i2c_bus_, Sht3xSensor::kAddrDefault);
        if (!sensor_->IsPresent()) {
            // 换一个地址再试（ADDR 引脚接 VDD 时是 0x45）
            sensor_ = std::make_unique<Sht3xSensor>(display_i2c_bus_, Sht3xSensor::kAddrAlt);
        }
        if (!sensor_->IsPresent()) {
            ESP_LOGW(TAG, "No temperature/humidity sensor found, feature disabled");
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

        ESP_LOGI(TAG, "Temperature/humidity sensor ready");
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

    // 供 Application 初始化时挂接屏幕显示
    virtual void* GetEnvSensor() override {
        return sensor_ ? sensor_.get() : nullptr;
    }
};

DECLARE_BOARD(CompactWifiBoard);