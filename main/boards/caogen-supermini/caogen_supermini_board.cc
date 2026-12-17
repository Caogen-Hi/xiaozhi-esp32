#include "wifi_board.h"
#include "codecs/no_audio_codec.h"
#include "display/display.h"
#include "display/oled_display.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "led/single_led.h"

#include "emoji_controller.h"
#include "emotion_response_controller.h"
#include "servo_controller.h"

#include <esp_log.h>
#include <driver/gpio.h>
#include <driver/i2c_master.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <lvgl.h>

#include <atomic>
#include <mutex>
#include <new>
#include <string>

#ifdef SH1106
#include <esp_lcd_panel_sh1106.h>
#endif

#if CONFIG_CAOGEN_SUPERMINI_AUDIO_SELFTEST
#include "audio_self_test.h"
#endif

#define TAG "CaogenSuperMini"

class CaogenSuperMiniBoard : public WifiBoard {
private:
    enum class EventType { AssistantText, UserText, Emotion };
    struct BoardEvent {
        EventType type;
        std::string text;
    };

    i2c_master_bus_handle_t display_i2c_bus_ = nullptr;
    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    Display* display_ = nullptr;
    Button boot_button_;

    ServoController* servo_controller_ = nullptr;
    EmojiController* emoji_controller_ = nullptr;
    EmotionResponseController* emotion_controller_ = nullptr;

    std::atomic<bool> emoji_mode_{false};
    std::mutex emoji_mode_mutex_;
    lv_obj_t* chat_screen_ = nullptr;

    QueueHandle_t event_queue_ = nullptr;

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

    void InitializeDisplay() {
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
        esp_lcd_panel_ssd1306_config_t oled_config = {
            .height = static_cast<uint8_t>(DISPLAY_HEIGHT),
        };
        panel_config.vendor_config = &oled_config;

#ifdef SH1106
        ESP_ERROR_CHECK(esp_lcd_new_panel_sh1106(panel_io_, &panel_config, &panel_));
#else
        ESP_ERROR_CHECK(esp_lcd_new_panel_ssd1306(panel_io_, &panel_config, &panel_));
#endif

        ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_));
        if (esp_lcd_panel_init(panel_) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize display");
            display_ = new NoDisplay();
            return;
        }
        ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel_, false));
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));

        display_ = new OledDisplay(panel_io_, panel_, DISPLAY_WIDTH, DISPLAY_HEIGHT,
                                   DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
        ESP_LOGI(TAG, "OLED ready: %dx%d", DISPLAY_WIDTH, DISPLAY_HEIGHT);
    }

    void InitializeControllers() {
        servo_controller_ = new ServoController();
        servo_controller_->Initialize();

        emoji_controller_ = new EmojiController(display_);
        emoji_controller_->Initialize();
        emoji_controller_->SetServoController(servo_controller_);
        emoji_controller_->SetRandomAnimationEnabled(false);

        emotion_controller_ = new EmotionResponseController(
            emoji_controller_, servo_controller_, GetAudioCodec());
        emotion_controller_->Initialize();
    }

    void InitializeTouchInput() {
        gpio_config_t io_conf = {};
        io_conf.pin_bit_mask = 1ULL << TOUCH_BUTTON_GPIO;
        io_conf.mode = GPIO_MODE_INPUT;
        io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
        io_conf.pull_down_en = GPIO_PULLDOWN_ENABLE;
        io_conf.intr_type = GPIO_INTR_DISABLE;
        ESP_ERROR_CHECK(gpio_config(&io_conf));
    }

    void InitializeIrSensors() {
        gpio_config_t io_conf = {};
        io_conf.pin_bit_mask = (1ULL << IR_LEFT_GPIO) | (1ULL << IR_RIGHT_GPIO);
        io_conf.mode = GPIO_MODE_INPUT;
        io_conf.pull_up_en = GPIO_PULLUP_ENABLE;
        io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io_conf.intr_type = GPIO_INTR_DISABLE;
        ESP_ERROR_CHECK(gpio_config(&io_conf));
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

        boot_button_.OnLongPress([this]() {
            if (Application::GetInstance().GetDeviceState() != kDeviceStateStarting) {
                ToggleEmojiMode();
            }
        });
    }

    void InitializeEventWorker() {
        event_queue_ = xQueueCreate(8, sizeof(BoardEvent*));
        if (event_queue_ == nullptr) {
            ESP_LOGE(TAG, "Failed to create event queue");
            return;
        }
        if (xTaskCreate(EventTaskEntry, "board_events", 8192, this, 2, nullptr) != pdPASS) {
            ESP_LOGE(TAG, "Failed to create event task");
            vQueueDelete(event_queue_);
            event_queue_ = nullptr;
        }
    }

    static void TouchTaskEntry(void* arg) {
        static_cast<CaogenSuperMiniBoard*>(arg)->TouchTask();
    }

    static void IrTaskEntry(void* arg) {
        static_cast<CaogenSuperMiniBoard*>(arg)->IrTask();
    }

    static void EventTaskEntry(void* arg) {
        static_cast<CaogenSuperMiniBoard*>(arg)->EventTask();
    }

    void StartTouchTask() {
        xTaskCreate(TouchTaskEntry, "touch_input", 6144, this, 5, nullptr);
    }

    void StartIrTask() {
        xTaskCreate(IrTaskEntry, "ir_presence", 3072, this, 1, nullptr);
    }

    // TTP223 on GP2, active high:
    //   - ignore the first 1.5 s (power-up calibration)
    //   - 50..450 ms noise pulses are ignored
    //   - 500 ms .. 1.2 s hold, released -> toggle emoji screen
    //   - held >= 1.2 s -> manual listen / interrupt
    void TouchTask() {
        constexpr int kSampleMs = 10;
        constexpr int kShortMinMs = 500;
        constexpr int kLongMs = 1200;
        constexpr int kRearmMs = 200;

        int high_ms = 0;
        int low_ms = 0;
        bool long_fired = false;

        vTaskDelay(pdMS_TO_TICKS(1500));
        while (true) {
            if (gpio_get_level(TOUCH_BUTTON_GPIO)) {
                low_ms = 0;
                high_ms += kSampleMs;
                if (high_ms >= kLongMs && !long_fired) {
                    long_fired = true;
                    auto& app = Application::GetInstance();
                    if (app.GetDeviceState() != kDeviceStateStarting) {
                        ESP_LOGI(TAG, "touch long press -> toggle chat");
                        app.ToggleChatState();
                    }
                }
            } else {
                if (!long_fired && high_ms >= kShortMinMs) {
                    auto& app = Application::GetInstance();
                    if (app.GetDeviceState() != kDeviceStateStarting) {
                        ESP_LOGI(TAG, "touch short press -> toggle emoji mode");
                        ToggleEmojiMode();
                    }
                }
                high_ms = 0;
                if (long_fired) {
                    low_ms += kSampleMs;
                    if (low_ms >= kRearmMs) {
                        long_fired = false;
                    }
                }
            }
            vTaskDelay(pdMS_TO_TICKS(kSampleMs));
        }
    }

    // Two IR obstacle sensors (GP5 left / GP4 right, active high):
    //   - wait 3 s, record the resting level as a baseline
    //   - a baseline change for 400 ms while idle wakes a conversation
    //   - 8 s without presence while listening closes the conversation
    //   - in emoji mode the same sensors steer the head left/right
    void IrTask() {
        constexpr int kPollMs = 80;
        constexpr int kWarmupMs = 3000;
        constexpr int kPresenceMs = 400;
        constexpr int kRearmAbsentMs = 1000;
        constexpr int kListenAbsentTimeoutMs = 8000;

        const TickType_t started_at = xTaskGetTickCount();
        int base_left = -1;
        int base_right = -1;
        int present_ms = 0;
        int absent_ms = 1000;
        int listen_absent_ms = 0;
        int servo_command = 0;
        bool wake_armed = true;

        while (true) {
            const int raw_left = gpio_get_level(IR_LEFT_GPIO);
            const int raw_right = gpio_get_level(IR_RIGHT_GPIO);
            const bool warmed_up =
                (xTaskGetTickCount() - started_at) > pdMS_TO_TICKS(kWarmupMs);

            if (!warmed_up) {
                vTaskDelay(pdMS_TO_TICKS(kPollMs));
                continue;
            }

            if (base_left < 0) {
                base_left = raw_left;
                base_right = raw_right;
                ESP_LOGI(TAG, "IR baseline: left=%d right=%d", base_left, base_right);
            }

            const bool present = (raw_left != base_left) || (raw_right != base_right);
            auto& app = Application::GetInstance();

            if (present) {
                present_ms += kPollMs;
                absent_ms = 0;
                listen_absent_ms = 0;
                if (present_ms >= kPresenceMs && wake_armed) {
                    if (app.GetDeviceState() == kDeviceStateIdle) {
                        wake_armed = false;
                        ESP_LOGI(TAG, "IR presence detected -> start listening");
                        app.ToggleChatState();
                    }
                }
            } else {
                present_ms = 0;
                absent_ms += kPollMs;
                if (absent_ms >= kRearmAbsentMs) {
                    wake_armed = true;
                }
                if (app.GetDeviceState() == kDeviceStateListening) {
                    listen_absent_ms += kPollMs;
                    if (listen_absent_ms >= kListenAbsentTimeoutMs) {
                        ESP_LOGI(TAG, "IR absent 8s -> stop listening");
                        app.ToggleChatState();
                        listen_absent_ms = 0;
                    }
                } else {
                    listen_absent_ms = 0;
                }
            }

            if (emoji_mode_.load() && servo_controller_ != nullptr) {
                int command = 0;
                if (raw_left == IR_ACTIVE_LEVEL) {
                    command = 1;
                } else if (raw_right == IR_ACTIVE_LEVEL) {
                    command = 2;
                }
                if (command != servo_command) {
                    if (command == 1) {
                        servo_controller_->SetServoAngle(0, SERVO_MIN_X + 10);
                    } else if (command == 2) {
                        servo_controller_->SetServoAngle(0, SERVO_MAX_X - 10);
                    } else {
                        servo_controller_->SetServoAngle(0, SERVO_CENTER_X);
                    }
                    servo_command = command;
                }
            } else if (servo_command != 0) {
                servo_command = 0;
            }

            vTaskDelay(pdMS_TO_TICKS(kPollMs));
        }
    }

    void EventTask() {
        BoardEvent* event = nullptr;
        while (xQueueReceive(event_queue_, &event, portMAX_DELAY) == pdTRUE) {
            if (event != nullptr) {
                HandleEvent(*event);
                delete event;
            }
        }
    }

    void HandleEvent(const BoardEvent& event) {
        if (emotion_controller_ == nullptr) {
            return;
        }
        switch (event.type) {
            case EventType::AssistantText:
                emotion_controller_->ProcessAIResponse(event.text);
                break;
            case EventType::UserText:
                if (!emotion_controller_->ProcessEmotionCommand(event.text)) {
                    emotion_controller_->ProcessVolumeCommand(event.text);
                }
                break;
            case EventType::Emotion:
                emotion_controller_->TriggerEmotion(event.text);
                break;
        }
    }

    void PostEvent(EventType type, const std::string& text) {
        if (event_queue_ == nullptr || text.empty()) {
            return;
        }
        auto* event = new (std::nothrow) BoardEvent{type, text};
        if (event == nullptr) {
            return;
        }
        if (xQueueSend(event_queue_, &event, 0) != pdTRUE) {
            ESP_LOGW(TAG, "event queue full, dropping event %d", static_cast<int>(type));
            delete event;
        }
    }

    static const char* MapEmotionName(const std::string& emotion) {
        struct Alias {
            const char* cloud;
            const char* emoji;
        };
        static constexpr Alias kAliases[] = {
            {"happy", "happy"},       {"laughing", "laughing"}, {"funny", "funny"},
            {"sad", "sad"},           {"crying", "cry"},        {"angry", "anger"},
            {"surprised", "surprise"}, {"shocked", "shocked"},  {"confused", "confused"},
            {"thinking", "thinking"}, {"embarrassed", "awkward"}, {"sleepy", "sleep"},
            {"winking", "blink"},     {"cool", "cool"},         {"confident", "confident"},
            {"relaxed", "relaxed"},   {"loving", "loving"},     {"kissy", "kissy"},
            {"delicious", "delicious"}, {"silly", "silly"},     {"neutral", "neutral"},
        };
        for (const auto& alias : kAliases) {
            if (emotion == alias.cloud) {
                return alias.emoji;
            }
        }
        return "neutral";
    }

    void ToggleEmojiMode() {
        if (emoji_controller_ == nullptr || display_ == nullptr) {
            return;
        }
        std::lock_guard<std::mutex> lock(emoji_mode_mutex_);
        const bool entering = !emoji_mode_.load();
        emoji_mode_.store(entering);

        if (entering) {
            {
                DisplayLockGuard display_lock(display_);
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
            if (servo_controller_ != nullptr) {
                servo_controller_->HeadCenter();
            }
            ESP_LOGI(TAG, "entered emoji mode");
        } else {
            emoji_controller_->SetRandomAnimationEnabled(false);
            emoji_controller_->StopBlinkTimer();
            emoji_controller_->ClearAnimationQueue();
            {
                DisplayLockGuard display_lock(display_);
                if (chat_screen_ != nullptr) {
                    lv_screen_load(chat_screen_);
                }
                emoji_controller_->CleanupEmojiScreen();
            }
            if (servo_controller_ != nullptr) {
                servo_controller_->HeadCenter();
            }
            ESP_LOGI(TAG, "left emoji mode");
        }
    }

public:
    CaogenSuperMiniBoard() : boot_button_(BOOT_BUTTON_GPIO) {
        ESP_LOGI(TAG, "Caogen SuperMini board init");
        InitializeDisplayI2c();
        InitializeDisplay();
#if CONFIG_CAOGEN_SUPERMINI_AUDIO_SELFTEST
        RunCaogenAudioSelfTest();
#endif
        InitializeControllers();
        InitializeEventWorker();
        InitializeTouchInput();
        InitializeIrSensors();
        InitializeButtons();
        StartIrTask();
        StartTouchTask();
    }

    Led* GetLed() override {
        static SingleLed led(BUILTIN_LED_GPIO);
        return &led;
    }

    AudioCodec* GetAudioCodec() override {
        static NoAudioCodecDuplex audio_codec(
            AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS,
            AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN);
        return &audio_codec;
    }

    Display* GetDisplay() override {
        return display_;
    }

    void OnAssistantText(const std::string& text) override {
        PostEvent(EventType::AssistantText, text);
    }

    void OnUserText(const std::string& text) override {
        PostEvent(EventType::UserText, text);
    }

    void OnEmotion(const std::string& emotion) override {
        PostEvent(EventType::Emotion, MapEmotionName(emotion));
    }
};

DECLARE_BOARD(CaogenSuperMiniBoard);
