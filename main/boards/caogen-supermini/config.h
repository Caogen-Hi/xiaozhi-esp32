#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

#include <driver/gpio.h>

// INMP441 and MAX98357A share one I2S bus (BCLK/WS). Both directions must use
// the same sample rate, so input and output are fixed at 16 kHz.
#define AUDIO_INPUT_SAMPLE_RATE  16000
#define AUDIO_OUTPUT_SAMPLE_RATE 16000

#define AUDIO_I2S_GPIO_WS   GPIO_NUM_13
#define AUDIO_I2S_GPIO_BCLK GPIO_NUM_12
#define AUDIO_I2S_GPIO_DIN  GPIO_NUM_3
#define AUDIO_I2S_GPIO_DOUT GPIO_NUM_11

#define BOOT_BUTTON_GPIO  GPIO_NUM_0
#define TOUCH_BUTTON_GPIO GPIO_NUM_2
#define BUILTIN_LED_GPIO  GPIO_NUM_48

// Pins of the board-layer controllers (touch, IR and servos).
#define IR_LEFT_GPIO     GPIO_NUM_5
#define IR_RIGHT_GPIO    GPIO_NUM_4
#define IR_ACTIVE_LEVEL  1
#define SERVO_YAW_GPIO   GPIO_NUM_7
#define SERVO_PITCH_GPIO GPIO_NUM_6

// SH1106 128x64 on I2C.
#define DISPLAY_SDA_PIN GPIO_NUM_8
#define DISPLAY_SCL_PIN GPIO_NUM_9
#define DISPLAY_WIDTH   128

#if CONFIG_OLED_SH1106_128X64
#define DISPLAY_HEIGHT 64
#define SH1106
#else
#error "Caogen SuperMini uses an SH1106 128x64 OLED"
#endif

#define DISPLAY_MIRROR_X false
#define DISPLAY_MIRROR_Y false

#endif // _BOARD_CONFIG_H_
