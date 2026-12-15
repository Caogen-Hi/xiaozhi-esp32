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

// 赛博太白 DeskEmoji 原版控制器（emoji_controller / emotion_response_controller / servo_controller）
#include "emoji_controller.h"
#include "emotion_response_controller.h"
#include "servo_controller.h"

#include <esp_log.h>
#include <driver/i2c_master.h>
#include <driver/gpio.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <string.h>
#include <stdlib.h>
#include <string>

#ifdef SH1106
#include <esp_lcd_panel_sh1106.h>
#endif

#define TAG "CompactWifiBoard"

// 红外避障模块（左右各一个）：实测静息=低电平(0)，检测到遮挡=高电平(1)
#define IR_LEFT_GPIO    GPIO_NUM_5
#define IR_RIGHT_GPIO   GPIO_NUM_4
#define IR_ACTIVE_LEVEL 1

// 全局桥接指针：application.cc 的回复文字/情绪回调、红外任务都通过它们调用
static ServoController* g_servo = nullptr;
static EmojiController* g_emoji = nullptr;
static EmotionResponseController* g_emotion = nullptr;

class CompactWifiBoard : public WifiBoard {
private:
    i2c_master_bus_handle_t display_i2c_bus_;
    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    Display* display_ = nullptr;
    Button boot_button_;
    Button touch_button_;
    Button volume_up_button_;
    Button volume_down_button_;

    // 太白原版表情/舵机/情感响应控制器
    ServoController* servo_controller_ = nullptr;
    EmojiController* emoji_controller_ = nullptr;
    EmotionResponseController* emotion_controller_ = nullptr;

    bool is_emoji_mode_ = false;
    lv_obj_t* chat_screen_ = nullptr;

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
        // SSD1306 / SH1106 config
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

        ESP_LOGI(TAG, "Install OLED driver");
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
        ESP_LOGI(TAG, "OLED driver installed");

        // Reset the display
        ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_));
        if (esp_lcd_panel_init(panel_) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize display");
            display_ = new NoDisplay();
            return;
        }
        ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel_, false));

        // Set the display to on
        ESP_LOGI(TAG, "Turning display on");
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));

        display_ = new OledDisplay(panel_io_, panel_, DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
    }

    // 在 对话界面 <-> 大眼睛表情屏 之间切换（触摸短按触发；长按 BOOT 为备用入口）
    void ToggleEmojiMode() {
        if (!emoji_controller_ || !display_) {
            return;
        }
        is_emoji_mode_ = !is_emoji_mode_;
        if (is_emoji_mode_) {
            {
                DisplayLockGuard lock(display_);
                if (chat_screen_ == nullptr) {
                    chat_screen_ = lv_screen_active();
                }
                lv_obj_t* emoji_screen = emoji_controller_->GetEmojiScreen();
                if (emoji_screen == nullptr) {
                    emoji_screen = emoji_controller_->CreateEmojiScreen();
                }
                if (emoji_screen != nullptr) {
                    lv_screen_load(emoji_screen);
                }
            }
            emoji_controller_->SetRandomAnimationEnabled(true);
            emoji_controller_->StartBlinkTimer();
            emoji_controller_->EyeCenter();
            if (servo_controller_) {
                servo_controller_->HeadCenter();
            }
            ESP_LOGI(TAG, "进入表情模式");
        } else {
            emoji_controller_->SetRandomAnimationEnabled(false);
            emoji_controller_->StopBlinkTimer();
            emoji_controller_->ClearAnimationQueue();
            {
                DisplayLockGuard lock(display_);
                if (chat_screen_ != nullptr) {
                    lv_screen_load(chat_screen_);
                }
                emoji_controller_->CleanupEmojiScreen();
            }
            if (servo_controller_) {
                servo_controller_->HeadCenter();
            }
            ESP_LOGI(TAG, "回到对话模式");
        }
    }

    // 红外避障引脚配置：必须显式设为输入并开内部上拉，否则引脚浮空读到 0，
    // 会被误判成"一直有人挡在前面"。
    void InitializeIrSensors() {
        gpio_config_t io_conf = {};
        io_conf.pin_bit_mask = (1ULL << IR_LEFT_GPIO) | (1ULL << IR_RIGHT_GPIO);
        io_conf.mode = GPIO_MODE_INPUT;
        io_conf.pull_up_en = GPIO_PULLUP_ENABLE;
        io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io_conf.intr_type = GPIO_INTR_DISABLE;
        gpio_config(&io_conf);
        ESP_LOGI(TAG, "IR sensors init: left(GP%d)=%d right(GP%d)=%d",
                 IR_LEFT_GPIO, gpio_get_level(IR_LEFT_GPIO),
                 IR_RIGHT_GPIO, gpio_get_level(IR_RIGHT_GPIO));
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            ESP_LOGW(TAG, "BTN_BOOT click -> ToggleChatState");
            app.ToggleChatState();
        });
        // 长按 BOOT 保留为表情模式备用手动入口（主入口已改为触摸短按）
        boot_button_.OnLongPress([this]() {
            ToggleEmojiMode();
        });

        // 触摸（TTP223, GP2 高有效）走 StartTouchTask() 自己轮询滤波：
        //   短按 0.5~1.2 秒松开 -> 切大眼睛表情屏；按住 >=1.2 秒 -> 手动聆听/打断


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

    // 物联网初始化，逐步迁移到 MCP 协议
    void InitializeTools() {
        static LampController lamp(LAMP_GPIO);
    }

    // 抗干扰触摸检测：每 10ms 采一次 GP2
    //   噪声毛刺 50~450ms          -> 忽略
    //   短按 500~1200ms 后松开      -> 切换 对话界面 <-> 大眼睛表情屏
    //   按住 >=1200ms               -> 手动聆听 / 说话中打断
    void StartTouchTask() {
        xTaskCreate([](void* arg) {
            CompactWifiBoard* self = static_cast<CompactWifiBoard*>(arg);
            const int SAMPLE_MS = 10;
            const int SHORT_MIN_MS = 500;
            const int LONG_MS = 1200;
            const int REARM_MS = 200;
            int high_ms = 0, low_ms = 0;
            bool long_fired = false;
            // TTP223 上电自校准期间会输出约 0.8s 高电平，开机 1.5 秒内的读数直接丢弃
            const TickType_t touch_ready_at = xTaskGetTickCount() + pdMS_TO_TICKS(1500);
            while (xTaskGetTickCount() < touch_ready_at) {
                vTaskDelay(pdMS_TO_TICKS(50));
            }
            while (true) {
                int g = gpio_get_level(GPIO_NUM_2);
                if (g) {
                    low_ms = 0;
                    high_ms += SAMPLE_MS;
                    if (high_ms >= LONG_MS && !long_fired) {
                        long_fired = true;
                        if (Application::GetInstance().GetDeviceState() != kDeviceStateStarting) {
                            ESP_LOGW(TAG, "TOUCH long press (%dms) -> 手动聆听/打断", high_ms);
                            Application::GetInstance().ToggleChatState();
                        }
                    }
                } else {
                    if (!long_fired && high_ms >= SHORT_MIN_MS) {
                        if (Application::GetInstance().GetDeviceState() != kDeviceStateStarting) {
                            ESP_LOGW(TAG, "TOUCH click (%dms) -> 切换表情模式", high_ms);
                            self->ToggleEmojiMode();
                        }
                    }
                    high_ms = 0;
                    if (long_fired) {
                        low_ms += SAMPLE_MS;
                        if (low_ms >= REARM_MS) {
                            long_fired = false;
                        }
                    }
                }
                vTaskDelay(pdMS_TO_TICKS(SAMPLE_MS));
            }
        }, "touch_filter", 6144, this, 5, nullptr);
    }

    // 红外避障（GP5 左 / GP4 右）
    //   上电后先等 3 秒（模块自检期间电平不稳），然后记录两个探头"静息电平"作为基线；
    //   之后哪个探头电平偏离基线（一般是 1->0，即检测到遮挡）持续 400ms，且设备处于待命，
    //   就自动进入聆听。人离开 1 秒后才允许下一次唤醒。
    //   大眼睛表情模式下保留原版转头功能。
    void StartIrTask() {
        xTaskCreate([](void* arg) {
            CompactWifiBoard* self = static_cast<CompactWifiBoard*>(arg);
            const TickType_t t_start = xTaskGetTickCount();
            int base_l = -1, base_r = -1;
            int last = 0;
            int present_ms = 0, absent_ms = 1000, listen_absent_ms = 0;
            bool wake_armed = true;
            TickType_t last_diag = 0;
            while (true) {
                int raw_l = gpio_get_level(IR_LEFT_GPIO);
                int raw_r = gpio_get_level(IR_RIGHT_GPIO);
                bool warmed_up = (xTaskGetTickCount() - t_start) > pdMS_TO_TICKS(3000);

                if (warmed_up && base_l < 0) {
                    base_l = raw_l;
                    base_r = raw_r;
                    ESP_LOGW(TAG, "IR baseline: L=%d R=%d", base_l, base_r);
                }

                if (warmed_up && base_l >= 0) {
                    // 每 2 秒打印一次原始电平，便于确认"静息/遮挡"分别是多少
                    if ((xTaskGetTickCount() - last_diag) >= pdMS_TO_TICKS(2000)) {
                        last_diag = xTaskGetTickCount();
                        ESP_LOGI(TAG, "IR pin: L=%d R=%d (base %d/%d)", raw_l, raw_r, base_l, base_r);
                    }
                }

                bool left = (base_l >= 0) ? (raw_l != base_l) : false;
                bool right = (base_r >= 0) ? (raw_r != base_r) : false;
                bool present = left || right;

                if (self->is_emoji_mode_ && g_servo) {
                    bool obs_l = (raw_l == IR_ACTIVE_LEVEL);
                    bool obs_r = (raw_r == IR_ACTIVE_LEVEL);
                    int cur = obs_l ? 1 : (obs_r ? 2 : 0);
                    if (cur != last) {
                        if (cur == 1) {
                            g_servo->SetServoAngle(0, SERVO_MIN_X + 10);
                        } else if (cur == 2) {
                            g_servo->SetServoAngle(0, SERVO_MAX_X - 10);
                        } else {
                            g_servo->SetServoAngle(0, SERVO_CENTER_X);
                        }
                        last = cur;
                    }
                } else if (last != 0) {
                    last = 0;
                }

                if (present && warmed_up) {
                    present_ms += 80;
                    absent_ms = 0;
                    listen_absent_ms = 0;
                    if (present_ms >= 400 && wake_armed) {
                        auto& app = Application::GetInstance();
                        if (app.GetDeviceState() == kDeviceStateIdle) {
                            wake_armed = false;
                            ESP_LOGW(TAG, "IR 检测到人(左=%d 右=%d, raw %d/%d) -> 自动聆听",
                                     (int)left, (int)right, raw_l, raw_r);
                            app.ToggleChatState();
                        }
                    }
                } else {
                    present_ms = 0;
                    if (warmed_up) {
                        absent_ms += 80;
                        if (absent_ms >= 1000) {
                            wake_armed = true;
                        }
                        // 听着听着人走了（无遮挡持续 8 秒）-> 关会话回待命
                        // 只在"聆听中"累计这 8 秒；待命/说话/连接阶段清零，避免手动触摸进聆听后立刻被踢回待命
                        if (Application::GetInstance().GetDeviceState() == kDeviceStateListening) {
                            listen_absent_ms += 80;
                            if (listen_absent_ms >= 8000) {
                                ESP_LOGW(TAG, "IR 无人 8 秒 -> 退出聆听回待命");
                                Application::GetInstance().ToggleChatState();
                                listen_absent_ms = 0;
                            }
                        } else {
                            listen_absent_ms = 0;
                        }
                    }
                }
                vTaskDelay(pdMS_TO_TICKS(80));
            }
        }, "ir_task", 3072, this, 1, nullptr);
    }

public:
    CompactWifiBoard() :
        boot_button_(BOOT_BUTTON_GPIO),
        touch_button_(TOUCH_BUTTON_GPIO, true),
        volume_up_button_(VOLUME_UP_BUTTON_GPIO),
        volume_down_button_(VOLUME_DOWN_BUTTON_GPIO) {
        InitializeDisplayI2c();
        InitializeSsd1306Display();

        // ---- 太白原版控制器：舵机 → 表情 → 情感响应 ----
        servo_controller_ = new ServoController();
        servo_controller_->Initialize();

        emoji_controller_ = new EmojiController(display_);
        emoji_controller_->Initialize();
        emoji_controller_->SetServoController(servo_controller_);
        emoji_controller_->SetRandomAnimationEnabled(false);  // 只在表情模式下跑随机动画

        emotion_controller_ = new EmotionResponseController(emoji_controller_, servo_controller_, GetAudioCodec());
        emotion_controller_->Initialize();

        g_servo = servo_controller_;
        g_emoji = emoji_controller_;
        g_emotion = emotion_controller_;

        InitializeIrSensors();
        InitializeButtons();
        InitializeTools();
        StartIrTask();
        StartTouchTask();
    }

    virtual Led* GetLed() override {
        static SingleLed led(BUILTIN_LED_GPIO);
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
};

// ======== 与 application.cc 之间的桥接函数 ========

// 框架情绪名 -> 太白表情库里的动作名（照抄作者 EmojiDisplay::SetEmotion 的映射）
static const char* MapEmotionName(const char* emotion) {
    if (!emotion) return "neutral";
    std::string e(emotion);
    if (e == "happy") return "happy";
    if (e == "laughing") return "laughing";
    if (e == "funny") return "funny";
    if (e == "sad") return "sad";
    if (e == "crying") return "cry";
    if (e == "angry") return "anger";
    if (e == "surprised") return "surprise";
    if (e == "shocked") return "shocked";
    if (e == "confused") return "confused";
    if (e == "thinking") return "thinking";
    if (e == "embarrassed") return "awkward";
    if (e == "sleepy") return "sleep";
    if (e == "winking") return "blink";
    if (e == "cool") return "cool";
    if (e == "confident") return "confident";
    if (e == "relaxed") return "relaxed";
    if (e == "loving") return "loving";
    if (e == "kissy") return "kissy";
    if (e == "delicious") return "delicious";
    if (e == "silly") return "silly";
    if (e == "neutral") return "neutral";
    return "neutral";
}

// AI 的一句话（sentence_start）：后台任务里做文本情感分析 -> 表情 + 舵机动作
void Emo_OnAssistantText(const char* text) {
    if (!text || text[0] == '\0' || !g_emotion) {
        return;
    }
    char* copy = strdup(text);
    if (!copy) return;
    xTaskCreate([](void* arg) {
        char* msg = static_cast<char*>(arg);
        if (g_emotion && msg) {
            g_emotion->ProcessAIResponse(msg);
        }
        if (msg) free(msg);
        vTaskDelete(nullptr);
    }, "emo_ai", 8192, copy, 2, nullptr);
}

// 用户说的话（stt）：支持“向左看/开心/音量调到 60”这类语音命令
void Emo_OnUserText(const char* text) {
    if (!text || text[0] == '\0' || !g_emotion) {
        return;
    }
    char* copy = strdup(text);
    if (!copy) return;
    xTaskCreate([](void* arg) {
        char* msg = static_cast<char*>(arg);
        if (g_emotion && msg) {
            if (!g_emotion->ProcessEmotionCommand(msg)) {
                g_emotion->ProcessVolumeCommand(msg);
            }
        }
        if (msg) free(msg);
        vTaskDelete(nullptr);
    }, "emo_user", 4096, copy, 2, nullptr);
}

// 云端 llm emotion 字段：触发对应的表情/头部动作
void Emo_OnEmotion(const char* emotion) {
    if (!emotion || !g_emotion) {
        return;
    }
    char* copy = strdup(MapEmotionName(emotion));
    if (!copy) return;
    xTaskCreate([](void* arg) {
        char* name = static_cast<char*>(arg);
        if (g_emotion && name) {
            g_emotion->TriggerEmotion(name);
        }
        if (name) free(name);
        vTaskDelete(nullptr);
    }, "emo_emo", 4096, copy, 2, nullptr);
}

DECLARE_BOARD(CompactWifiBoard);
