/**
 * @file servo_controller.h
 * @brief 舵机控制模块头文件
 * 
 * 本文件定义了舵机控制模块的接口，用于控制水平和垂直舵机的运动
 */

#pragma once

#include <driver/ledc.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <algorithm>
#include "driver/gpio.h"

// ---- SuperMini 硬件适配（原版常量在作者 board_config.h 中）----
#define SERVO_HORIZONTAL_PIN GPIO_NUM_7   // 水平/yaw 舵机
#define SERVO_VERTICAL_PIN   GPIO_NUM_6   // 垂直/pitch 舵机
#define SERVO_CENTER_X 90
#define SERVO_CENTER_Y 90
#define SERVO_MIN_X (SERVO_CENTER_X - 40)
#define SERVO_MAX_X (SERVO_CENTER_X + 40)
#define SERVO_MIN_Y (SERVO_CENTER_Y - 20)
#define SERVO_MAX_Y (SERVO_CENTER_Y + 20)
#define SERVO_STEP 1
#define SERVO_DELAY 10
#define SERVO_MIN_PULSEWIDTH 500
#define SERVO_MAX_PULSEWIDTH 2500
#define LEDC_TIMER_BIT_WIDTH LEDC_TIMER_14_BIT
#define LEDC_TIMER LEDC_TIMER_0
#define LEDC_MODE LEDC_LOW_SPEED_MODE
#define LEDC_FREQUENCY 50
#define SERVO_CHANNEL_COUNT 2
static const ledc_channel_t servo_channels[SERVO_CHANNEL_COUNT] = { LEDC_CHANNEL_0, LEDC_CHANNEL_1 };
static const uint8_t servo_pins[SERVO_CHANNEL_COUNT] = { SERVO_HORIZONTAL_PIN, SERVO_VERTICAL_PIN };

// 定义舵机偏移量，用于HeadRoll等函数
#define SERVO_OFFSET_X 40
#define SERVO_OFFSET_Y 25

/**
 * @class ServoController
 * @brief 舵机控制类，负责管理和控制舵机的运动
 */
class ServoController {
public:
    /**
     * @brief 构造函数
     */
    ServoController();
    
    /**
     * @brief 析构函数
     */
    ~ServoController();
    
    /**
     * @brief 初始化舵机控制器
     */
    void Initialize();
    
    /**
     * @brief 设置舵机角度
     * @param channel 舵机通道 (0:水平, 1:垂直)
     * @param angle 角度 (0-180)
     */
    void SetServoAngle(int channel, int angle);
    
    /**
     * @brief 移动头部
     * @param x_offset X轴偏移量
     * @param y_offset Y轴偏移量
     * @param servo_delay 舵机移动延迟
     */
    void HeadMove(int x_offset, int y_offset, int servo_delay = SERVO_DELAY);
    
    /**
     * @brief 头部向上移动
     * @param offset 偏移量
     */
    void HeadUp(int offset = 20);
    
    /**
     * @brief 头部向下移动
     * @param offset 偏移量
     */
    void HeadDown(int offset = 20);
    
    /**
     * @brief 头部向左移动
     * @param offset 偏移量
     */
    void HeadLeft(int offset = 20);
    
    /**
     * @brief 头部向右移动
     * @param offset 偏移量
     */
    void HeadRight(int offset = 20);
    
    /**
     * @brief 头部居中
     * @param servo_delay 舵机移动延迟
     */
    void HeadCenter(int servo_delay = SERVO_DELAY);
    
    /**
     * @brief 头部点头
     * @param servo_delay 舵机移动延迟
     */
    void HeadNod(int servo_delay = 1);
    
    /**
     * @brief 头部摇头
     * @param servo_delay 舵机移动延迟
     */
    void HeadShake(int servo_delay = 1);
    
    /**
     * @brief 头部转圈
     * @param servo_delay 舵机移动延迟
     */
    void HeadRoll(int servo_delay = SERVO_DELAY);
    
    /**
     * @brief 获取当前水平角度
     * @return 水平角度
     */
    int GetCurrentXAngle() const { return current_x_angle_; }
    
    /**
     * @brief 获取当前垂直角度
     * @return 垂直角度
     */
    int GetCurrentYAngle() const { return current_y_angle_; }

private:
    // 舵机角度
    int current_x_angle_ = SERVO_CENTER_X;
    int current_y_angle_ = SERVO_CENTER_Y;
};
