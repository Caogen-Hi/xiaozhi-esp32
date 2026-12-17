#include "audio_self_test.h"
#include "config.h"

#include "audio_codec.h"

#include <driver/gpio.h>
#include <driver/i2s_std.h>
#include <esp_err.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <cmath>
#include <cstdint>
#include <vector>

#define TAG "SuperMiniSelfTest"

namespace {

constexpr int kSampleRate = AUDIO_INPUT_SAMPLE_RATE;
constexpr int kDmaDescNum = AUDIO_CODEC_DMA_DESC_NUM;
constexpr int kDmaFrameNum = AUDIO_CODEC_DMA_FRAME_NUM;
constexpr int kMicSettleMs = 300;
constexpr int kMicDurationMs = 3000;
constexpr int kMicLogPeriodMs = 500;
constexpr double kMicSignalMeanThreshold = 4096.0;

i2s_chan_config_t MakeChanConfig() {
    i2s_chan_config_t cfg = {};
    cfg.id = XIAOZHI_I2S_PORT(0);
    cfg.role = I2S_ROLE_MASTER;
    cfg.dma_desc_num = kDmaDescNum;
    cfg.dma_frame_num = kDmaFrameNum;
    cfg.auto_clear_after_cb = true;
    cfg.auto_clear_before_cb = false;
    cfg.intr_priority = 0;
    return cfg;
}

i2s_std_config_t MakeStdConfig(bool tx) {
    i2s_std_config_t cfg = {};
    cfg.clk_cfg.sample_rate_hz = kSampleRate;
    cfg.clk_cfg.clk_src = I2S_CLK_SRC_DEFAULT;
#if SOC_I2S_HW_VERSION_2
    cfg.clk_cfg.ext_clk_freq_hz = 0;
#endif
    cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;

    cfg.slot_cfg.data_bit_width = I2S_DATA_BIT_WIDTH_32BIT;
    cfg.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO;
    cfg.slot_cfg.slot_mode = tx ? I2S_SLOT_MODE_MONO : I2S_SLOT_MODE_STEREO;
    cfg.slot_cfg.slot_mask = tx ? I2S_STD_SLOT_LEFT : I2S_STD_SLOT_BOTH;
    cfg.slot_cfg.ws_width = I2S_DATA_BIT_WIDTH_32BIT;
    cfg.slot_cfg.ws_pol = false;
    cfg.slot_cfg.bit_shift = true;
#if SOC_I2S_HW_VERSION_2
    cfg.slot_cfg.left_align = true;
    cfg.slot_cfg.big_endian = false;
    cfg.slot_cfg.bit_order_lsb = false;
#endif

    cfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    cfg.gpio_cfg.bclk = AUDIO_I2S_GPIO_BCLK;
    cfg.gpio_cfg.ws = AUDIO_I2S_GPIO_WS;
    cfg.gpio_cfg.dout = tx ? AUDIO_I2S_GPIO_DOUT : I2S_GPIO_UNUSED;
    cfg.gpio_cfg.din = tx ? I2S_GPIO_UNUSED : AUDIO_I2S_GPIO_DIN;
    cfg.gpio_cfg.invert_flags.mclk_inv = false;
    cfg.gpio_cfg.invert_flags.bclk_inv = false;
    cfg.gpio_cfg.invert_flags.ws_inv = false;
    return cfg;
}

uint64_t Magnitude(int32_t v) {
    if (v < 0) {
        return static_cast<uint64_t>(-static_cast<int64_t>(v));
    }
    return static_cast<uint64_t>(v);
}

void TestMicrophone() {
    i2s_chan_handle_t rx = nullptr;
    i2s_chan_config_t chan_cfg = MakeChanConfig();
    esp_err_t err = i2s_new_channel(&chan_cfg, nullptr, &rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mic: i2s_new_channel failed: %s", esp_err_to_name(err));
        return;
    }

    i2s_std_config_t rx_cfg = MakeStdConfig(false);
    err = i2s_channel_init_std_mode(rx, &rx_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mic: i2s_channel_init_std_mode failed: %s", esp_err_to_name(err));
        i2s_del_channel(rx);
        return;
    }
    err = i2s_channel_enable(rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mic: i2s_channel_enable failed: %s", esp_err_to_name(err));
        i2s_del_channel(rx);
        return;
    }

    ESP_LOGI(TAG, "mic test: INMP441 SCK=GP%d WS=GP%d SD=GP%d, %d Hz (stereo 32-bit read)",
             static_cast<int>(AUDIO_I2S_GPIO_BCLK), static_cast<int>(AUDIO_I2S_GPIO_WS),
             static_cast<int>(AUDIO_I2S_GPIO_DIN), kSampleRate);

    constexpr int kFramesPerRead = 512;
    std::vector<int32_t> buf(kFramesPerRead * 2);
    int64_t frames_total = 0;
    int64_t sum_l = 0;
    int64_t sum_r = 0;
    int64_t nonzero_l = 0;
    int64_t nonzero_r = 0;
    int32_t first_l = 0;
    int32_t first_r = 0;
    bool have_first = false;
    const int64_t start_us = esp_timer_get_time();
    int64_t last_log_us = start_us;

    while (true) {
        if (esp_timer_get_time() - start_us >=
            static_cast<int64_t>(kMicSettleMs + kMicDurationMs) * 1000) {
            break;
        }

        size_t bytes_read = 0;
        err = i2s_channel_read(rx, buf.data(), buf.size() * sizeof(int32_t), &bytes_read, 500);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "mic: read failed: %s", esp_err_to_name(err));
            continue;
        }

        const int64_t now_us = esp_timer_get_time();
        if (now_us - start_us < static_cast<int64_t>(kMicSettleMs) * 1000) {
            continue;  // INMP441 上电稳定期
        }

        const int frames = static_cast<int>(bytes_read / (2 * sizeof(int32_t)));
        if (frames <= 0) {
            continue;
        }
        if (!have_first) {
            first_l = buf[0];
            first_r = buf[1];
            have_first = true;
        }
        for (int i = 0; i < frames; ++i) {
            const int32_t l = buf[2 * i];
            const int32_t r = buf[2 * i + 1];
            sum_l += Magnitude(l);
            sum_r += Magnitude(r);
            if (l != 0) {
                ++nonzero_l;
            }
            if (r != 0) {
                ++nonzero_r;
            }
        }
        frames_total += frames;

        if (now_us - last_log_us >= static_cast<int64_t>(kMicLogPeriodMs) * 1000) {
            last_log_us = now_us;
            const double mean_l =
                frames_total ? static_cast<double>(sum_l) / frames_total : 0.0;
            const double mean_r =
                frames_total ? static_cast<double>(sum_r) / frames_total : 0.0;
            ESP_LOGI(TAG,
                     "mic: L=%08x R=%08x meanL=%.0f meanR=%.0f nonzeroL=%lld/%lld nonzeroR=%lld/%lld",
                     static_cast<unsigned>(first_l), static_cast<unsigned>(first_r), mean_l, mean_r,
                     static_cast<long long>(nonzero_l), static_cast<long long>(frames_total),
                     static_cast<long long>(nonzero_r), static_cast<long long>(frames_total));
        }
    }

    const double mean_l = frames_total ? static_cast<double>(sum_l) / frames_total : 0.0;
    const double mean_r = frames_total ? static_cast<double>(sum_r) / frames_total : 0.0;
    const bool left_data = mean_l > kMicSignalMeanThreshold;
    const bool right_data = mean_r > kMicSignalMeanThreshold;
    ESP_LOGI(TAG, "mic summary: frames=%lld meanL=%.0f meanR=%.0f",
             static_cast<long long>(frames_total), mean_l, mean_r);
    if (left_data && right_data) {
        ESP_LOGW(TAG, "mic result: BOTH channels carry data; check INMP441 L/R and slot config");
    } else if (left_data) {
        ESP_LOGI(TAG, "mic result: LEFT channel has data (normal with L/R tied to GND)");
    } else if (right_data) {
        ESP_LOGW(TAG, "mic result: RIGHT channel has data; L/R may not really be tied to GND");
    } else if (frames_total > 0) {
        ESP_LOGW(TAG,
                 "mic result: no usable data on either channel; check INMP441 VDD/GND/L-R/SD->GP%d/SCK/WS and the module",
                 static_cast<int>(AUDIO_I2S_GPIO_DIN));
    } else {
        ESP_LOGW(TAG, "mic result: no frames read; check I2S pins and module power");
    }

    i2s_channel_disable(rx);
    i2s_del_channel(rx);
}

bool WriteSamples(i2s_chan_handle_t tx, const std::vector<int32_t>& samples) {
    size_t offset = 0;
    while (offset < samples.size()) {
        size_t bytes_written = 0;
        const esp_err_t err = i2s_channel_write(tx, samples.data() + offset,
                                                (samples.size() - offset) * sizeof(int32_t),
                                                &bytes_written, 1000);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "speaker: write failed: %s", esp_err_to_name(err));
            return false;
        }
        if (bytes_written == 0) {
            return false;
        }
        offset += bytes_written / sizeof(int32_t);
    }
    return true;
}

void TestSpeaker() {
    gpio_reset_pin(AUDIO_I2S_GPIO_DOUT);

    i2s_chan_handle_t tx = nullptr;
    i2s_chan_config_t chan_cfg = MakeChanConfig();
    esp_err_t err = i2s_new_channel(&chan_cfg, &tx, nullptr);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "speaker: i2s_new_channel failed: %s", esp_err_to_name(err));
        return;
    }

    i2s_std_config_t tx_cfg = MakeStdConfig(true);
    err = i2s_channel_init_std_mode(tx, &tx_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "speaker: i2s_channel_init_std_mode failed: %s", esp_err_to_name(err));
        i2s_del_channel(tx);
        return;
    }
    err = i2s_channel_enable(tx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "speaker: i2s_channel_enable failed: %s", esp_err_to_name(err));
        i2s_del_channel(tx);
        return;
    }

    ESP_LOGI(TAG, "speaker test: MAX98357A BCLK=GP%d LRC=GP%d DIN=GP%d, two 660 Hz beeps",
             static_cast<int>(AUDIO_I2S_GPIO_BCLK), static_cast<int>(AUDIO_I2S_GPIO_WS),
             static_cast<int>(AUDIO_I2S_GPIO_DOUT));

    constexpr int kChunkFrames = 240;
    std::vector<int32_t> silence(kChunkFrames, 0);
    for (int i = 0; i < 8; ++i) {
        if (!WriteSamples(tx, silence)) {
            i2s_channel_disable(tx);
            i2s_del_channel(tx);
            return;
        }
    }

    constexpr int kToneFrames = kSampleRate * 250 / 1000;
    constexpr float kTwoPi = 6.2831853071795864769f;
    constexpr float kFrequency = 660.0f;
    const float phase_step = kTwoPi * kFrequency / static_cast<float>(kSampleRate);
    float phase = 0.0f;
    for (int beep = 0; beep < 2; ++beep) {
        int produced = 0;
        while (produced < kToneFrames) {
            int count = kToneFrames - produced;
            if (count > kChunkFrames) {
                count = kChunkFrames;
            }
            std::vector<int32_t> tone(count);
            for (int i = 0; i < count; ++i) {
                const int16_t sample = static_cast<int16_t>(std::sin(phase) * 6000.0f);
                tone[i] = static_cast<int32_t>(sample) << 16;
                phase += phase_step;
                if (phase >= kTwoPi) {
                    phase -= kTwoPi;
                }
            }
            if (!WriteSamples(tx, tone)) {
                i2s_channel_disable(tx);
                i2s_del_channel(tx);
                return;
            }
            produced += count;
        }
        for (int i = 0; i < 6; ++i) {
            if (!WriteSamples(tx, silence)) {
                i2s_channel_disable(tx);
                i2s_del_channel(tx);
                return;
            }
        }
    }

    ESP_LOGI(TAG,
             "speaker test done: if no beep, check MAX98357A 5V/GND, speaker, SD/enable pin and DIN solder");
    i2s_channel_disable(tx);
    i2s_del_channel(tx);
}

}  // namespace

void RunCaogenAudioSelfTest() {
    ESP_LOGI(TAG, "========== SuperMini audio self-test (no Wi-Fi) ==========");
    // Keep the amplifier serial input low while the microphone test runs.
    gpio_set_direction(AUDIO_I2S_GPIO_DOUT, GPIO_MODE_OUTPUT);
    gpio_set_level(AUDIO_I2S_GPIO_DOUT, 0);
    TestMicrophone();
    TestSpeaker();
    ESP_LOGI(TAG, "========== SuperMini audio self-test finished ==========");
}
