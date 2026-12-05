#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

#include <driver/gpio.h>

#define AUDIO_INPUT_SAMPLE_RATE  16000
// 输出采样率由 24000 改为 16000：
// 24kHz 在某些 I2S 分频下不是标准主时钟整数分频点，会造成位时钟抖动，
// 表现为沙沙底噪。16kHz 是标准率，分频无误差。
// 服务器音频流为 24kHz，会自动经 esp_ae_rate_cvt 重采样到 16kHz。
#define AUDIO_OUTPUT_SAMPLE_RATE 16000

// 如果使用 Duplex I2S 模式，请注释下面一行
#define AUDIO_I2S_METHOD_SIMPLEX

#ifdef AUDIO_I2S_METHOD_SIMPLEX

#define AUDIO_I2S_MIC_GPIO_WS   GPIO_NUM_4
#define AUDIO_I2S_MIC_GPIO_SCK  GPIO_NUM_5 
#define AUDIO_I2S_MIC_GPIO_DIN  GPIO_NUM_6
#define AUDIO_I2S_SPK_GPIO_DOUT GPIO_NUM_7
#define AUDIO_I2S_SPK_GPIO_BCLK GPIO_NUM_12
#define AUDIO_I2S_SPK_GPIO_LRCK GPIO_NUM_13

#else

#define AUDIO_I2S_GPIO_WS GPIO_NUM_5
#define AUDIO_I2S_GPIO_BCLK GPIO_NUM_4
#define AUDIO_I2S_GPIO_DIN  GPIO_NUM_6
#define AUDIO_I2S_GPIO_DOUT GPIO_NUM_7

#endif 


#define BUILTIN_LED_GPIO        GPIO_NUM_48
#define BOOT_BUTTON_GPIO        GPIO_NUM_0
#define TOUCH_BUTTON_GPIO       GPIO_NUM_47
#define VOLUME_UP_BUTTON_GPIO   GPIO_NUM_40
#define VOLUME_DOWN_BUTTON_GPIO GPIO_NUM_39

#define DISPLAY_SDA_PIN GPIO_NUM_8
#define DISPLAY_SCL_PIN GPIO_NUM_9
#define DISPLAY_WIDTH   128

#define DISPLAY_HEIGHT 64

#define DISPLAY_MIRROR_X true
#define DISPLAY_MIRROR_Y true


// A MCP Test: Control a lamp
#define LAMP_GPIO GPIO_NUM_18
// --- 自定义外设引脚 ---
#define JOY_X_GPIO GPIO_NUM_1
#define JOY_Y_GPIO GPIO_NUM_2
#define JOY_SW_GPIO GPIO_NUM_3

#define ULTRA_TRIG_GPIO GPIO_NUM_10
#define ULTRA_ECHO_GPIO GPIO_NUM_11

// 温湿度传感器 DHT11（单总线，蓝色格栅 3 针模块）
// 接线：VCC→3.3V  DATA→GPIO21  GND→GND
// 数据脚需要 4.7k~10k 上拉到 3.3V（多数模块板载已有）
#define SENSOR_DHT11_GPIO GPIO_NUM_21
// --------------------------
#endif // _BOARD_CONFIG_H_
