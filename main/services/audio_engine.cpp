#include "services/audio_engine.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "media_io.h"
#include "hal/board_hal.hpp"
#include "services/recon_pipe.hpp"

namespace cipher {

namespace {

constexpr char TAG[] = "AUDIO_ENG";
constexpr uint32_t VOICE_RATE = 24000; // Matches verified Waveshare media_audio_init_voice_24k()
constexpr uint8_t TDM_CH = 4;
constexpr uint16_t TDM_ALL_SLOTS = (1U << 0) | (1U << 1) | (1U << 2) | (1U << 3);
constexpr uint16_t FRONT_MICS_MASK = (1U << 0) | (1U << 1);
constexpr int FFT_N = 256;
constexpr size_t MAX_VOICE_SAMPLES = 16000 * 14; // 14s @ 16kHz = 448KB in PSRAM

struct __attribute__((packed)) WavHeader {
    char riff[4];
    uint32_t chunk_size;
    char wave[4];
    char fmt[4];
    uint32_t fmt_size;
    uint16_t audio_format;
    uint16_t num_channels;
    uint32_t sample_rate;
    uint32_t byte_rate;
    uint16_t block_align;
    uint16_t bits_per_sample;
    char data[4];
    uint32_t data_size;
};

void fillWavHeader(WavHeader &h, uint32_t sample_rate, uint16_t channels, uint32_t data_bytes)
{
    std::memcpy(h.riff, "RIFF", 4);
    h.chunk_size = 36 + data_bytes;
    std::memcpy(h.wave, "WAVE", 4);
    std::memcpy(h.fmt, "fmt ", 4);
    h.fmt_size = 16;
    h.audio_format = 1;
    h.num_channels = channels;
    h.sample_rate = sample_rate;
    h.bits_per_sample = 16;
    h.block_align = channels * 2;
    h.byte_rate = sample_rate * h.block_align;
    std::memcpy(h.data, "data", 4);
    h.data_size = data_bytes;
}

// Fast in-place Radix-2 Cooley-Tukey FFT (N must be power of 2)
void fftRadix2(float *re, float *im, int n)
{
    for (int i = 1, j = 0; i < n; ++i) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        float ang = -2.0f * 3.14159265f / static_cast<float>(len);
        float wlen_re = std::cos(ang);
        float wlen_im = std::sin(ang);
        for (int i = 0; i < n; i += len) {
            float w_re = 1.0f, w_im = 0.0f;
            for (int j = 0; j < len / 2; ++j) {
                float u_re = re[i + j];
                float u_im = im[i + j];
                float v_re = re[i + j + len / 2] * w_re - im[i + j + len / 2] * w_im;
                float v_im = re[i + j + len / 2] * w_im + im[i + j + len / 2] * w_re;
                re[i + j] = u_re + v_re;
                im[i + j] = u_im + v_im;
                re[i + j + len / 2] = u_re - v_re;
                im[i + j + len / 2] = u_im - v_im;
                float nw_re = w_re * wlen_re - w_im * wlen_im;
                w_im = w_re * wlen_im + w_im * wlen_re;
                w_re = nw_re;
            }
        }
    }
}

enum class CaptureMode { None, Spectrum, FileRec, VoiceBuf, KeywordSpotter };

SemaphoreHandle_t s_mux = nullptr;
SemaphoreHandle_t s_codec_mux = nullptr;
esp_codec_dev_handle_t s_play_dev = nullptr;
esp_codec_dev_handle_t s_rec_dev = nullptr;

std::atomic<bool> s_ready{false};
std::atomic<int> s_volume{80};
std::atomic<CaptureMode> s_mode{CaptureMode::None};
std::atomic<bool> s_stop_req{false};
std::atomic<bool> s_cap_active{false};
std::atomic<TaskHandle_t> s_worker{nullptr};
std::atomic<uint32_t> s_rec_ms{0};
std::atomic<float> s_mic_level{0.0f};

SemaphoreHandle_t s_cap_start_sem = nullptr;
TaskHandle_t s_cap_task = nullptr;

SpectrumSnapshot s_spec = {};
std::string s_rec_path;
std::string s_last_err;

int16_t *s_voice_buf = nullptr;
std::atomic<size_t> s_voice_samples{0};

struct BeepCmd {
    float freq_hz;
    int duration_ms;
};
QueueHandle_t s_beep_q = nullptr;
TaskHandle_t s_beep_task = nullptr;

void capturePersistentEntry(void *arg)
{
    auto *eng = static_cast<AudioEngine *>(arg);
    while (true) {
        if (xSemaphoreTake(s_cap_start_sem, portMAX_DELAY) == pdTRUE) {
            s_cap_active.store(true);
            eng->captureWorkerLoop();
            s_cap_active.store(false);
        }
    }
}

void captureFileTaskEntry(void *arg)
{
    s_cap_active.store(true);
    static_cast<AudioEngine *>(arg)->captureWorkerLoop();
    s_cap_active.store(false);
    s_worker.store(nullptr);
    vTaskDelete(nullptr);
}

void beepTaskEntry(void *arg)
{
    static_cast<AudioEngine *>(arg)->beepWorkerLoop();
}

} // namespace

AudioEngine &AudioEngine::instance()
{
    static AudioEngine inst;
    return inst;
}

esp_err_t AudioEngine::init()
{
    if (!s_mux) s_mux = xSemaphoreCreateMutex();
    if (!s_codec_mux) s_codec_mux = xSemaphoreCreateMutex();
    if (!s_cap_start_sem) s_cap_start_sem = xSemaphoreCreateBinary();
    if (!s_beep_q) s_beep_q = xQueueCreate(6, sizeof(BeepCmd));
    if (s_ready.load()) return ESP_OK;

    esp_err_t err = media_audio_init_voice_24k();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "media_audio_init_voice_24k failed: %s", esp_err_to_name(err));
        return err;
    }
    s_play_dev = media_audio_codec_speaker_init();
    s_rec_dev  = media_audio_codec_microphone_init();
    if (!s_play_dev || !s_rec_dev) {
        ESP_LOGE(TAG, "Codec device init failed");
        media_audio_deinit();
        return ESP_FAIL;
    }

    s_ready.store(true);
    if (!s_beep_task) {
        // 6144B PSRAM stack + heap-allocated playback buffers eliminates stack-canary panics on beeps
        xTaskCreatePinnedToCoreWithCaps(beepTaskEntry, "aud_beep", 6144, this, 3, &s_beep_task, 1,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!s_cap_task) {
        // Persistent 6KB PSRAM task for Spectrum & VoiceBuf capture (never exits, zero WithCaps delete!)
        xTaskCreatePinnedToCoreWithCaps(capturePersistentEntry, "aud_cap", 6144, this, 3, &s_cap_task, 1,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    ESP_LOGI(TAG, "ES8311 + ES7210 audio engine ready");
    return ESP_OK;
}

bool AudioEngine::isReady() const { return s_ready.load(); }

void AudioEngine::setVolume(int percent)
{
    percent = std::clamp(percent, 0, 100);
    s_volume.store(percent);
    // Never block LVGL on s_codec_mux while Spectrum/Recording owns the codec!
    if (s_play_dev && s_codec_mux && xSemaphoreTake(s_codec_mux, 0) == pdTRUE) {
        esp_codec_dev_set_out_vol(s_play_dev, percent);
        xSemaphoreGive(s_codec_mux);
    }
}

int AudioEngine::getVolume() const { return s_volume.load(); }

esp_err_t AudioEngine::openSpeakerOnly(uint32_t rate)
{
    if (!s_ready.load()) return ESP_ERR_INVALID_STATE;
    if (s_play_dev) esp_codec_dev_close(s_play_dev);

    esp_codec_dev_sample_info_t out_fs = {};
    out_fs.sample_rate = rate;
    out_fs.channel = 2;
    out_fs.bits_per_sample = 16;

    esp_err_t ret = esp_codec_dev_open(s_play_dev, &out_fs);
    if (ret == ESP_OK) {
        esp_codec_dev_set_out_mute(s_play_dev, false);
        esp_codec_dev_set_out_vol(s_play_dev, s_volume.load());
    }
    return ret;
}

esp_err_t AudioEngine::openDuplex(uint32_t rate)
{
    if (!s_ready.load()) return ESP_ERR_INVALID_STATE;
    closeDuplex();

    esp_codec_dev_sample_info_t out_fs = {};
    out_fs.sample_rate = rate;
    out_fs.channel = 2;
    out_fs.bits_per_sample = 16;

    esp_codec_dev_sample_info_t in_fs = {};
    in_fs.sample_rate = rate;
    in_fs.channel = TDM_CH;
    in_fs.channel_mask = TDM_ALL_SLOTS;
    in_fs.bits_per_sample = 16;

    esp_err_t ret = esp_codec_dev_open(s_play_dev, &out_fs);
    if (ret == ESP_OK) {
        esp_codec_dev_set_out_mute(s_play_dev, false);
        esp_codec_dev_set_out_vol(s_play_dev, s_volume.load());
        ret = esp_codec_dev_open(s_rec_dev, &in_fs);
        if (ret == ESP_OK) {
            esp_codec_dev_set_in_channel_gain(s_rec_dev, FRONT_MICS_MASK, 24.0f);
        }
    }
    return ret;
}

void AudioEngine::closeDuplex()
{
    if (s_rec_dev) esp_codec_dev_close(s_rec_dev);
    if (s_play_dev) esp_codec_dev_close(s_play_dev);
}

static void stopExistingWorker()
{
    if (s_cap_active.load() || s_worker.load() != nullptr || s_mode.load() != CaptureMode::None) {
        s_stop_req.store(true);
        for (int i = 0; i < 80 && (s_cap_active.load() || s_worker.load() != nullptr); ++i) {
            vTaskDelay(pdMS_TO_TICKS(15));
        }
    }
    s_stop_req.store(false);
    s_mode.store(CaptureMode::None);
}

esp_err_t AudioEngine::startSpectrum()
{
    if (!s_ready.load() || !s_cap_task || !s_cap_start_sem) return ESP_ERR_INVALID_STATE;
    stopExistingWorker();
    s_mode.store(CaptureMode::Spectrum);
    s_cap_active.store(true);
    xSemaphoreGive(s_cap_start_sem);
    return ESP_OK;
}

void AudioEngine::stopSpectrum()
{
    if (s_mode.load() == CaptureMode::Spectrum) {
        stopExistingWorker();
        xSemaphoreTake(s_mux, portMAX_DELAY);
        s_spec.active = false;
        xSemaphoreGive(s_mux);
    }
}

SpectrumSnapshot AudioEngine::getSpectrum() const
{
    xSemaphoreTake(s_mux, portMAX_DELAY);
    SpectrumSnapshot copy = s_spec;
    xSemaphoreGive(s_mux);
    return copy;
}

esp_err_t AudioEngine::setKeywordSpotterEnabled(bool enable)
{
    if (!s_ready.load() || !s_cap_task || !s_cap_start_sem) return ESP_ERR_INVALID_STATE;
    if (enable) {
        if (s_mode.load() == CaptureMode::KeywordSpotter) return ESP_OK;
        stopExistingWorker();
        s_mode.store(CaptureMode::KeywordSpotter);
        s_cap_active.store(true);
        xSemaphoreGive(s_cap_start_sem);
        ESP_LOGI(TAG, "ES7210 Wake-Keyword Spotter armed (zero disk recording)");
    } else {
        if (s_mode.load() == CaptureMode::KeywordSpotter) {
            stopExistingWorker();
            ESP_LOGI(TAG, "ES7210 Wake-Keyword Spotter disarmed");
        }
    }
    return ESP_OK;
}

bool AudioEngine::isKeywordSpotterEnabled() const
{
    return (s_mode.load() == CaptureMode::KeywordSpotter && s_cap_active.load());
}

esp_err_t AudioEngine::startRecordingToFile(const std::string &path)
{
    if (!s_ready.load()) return ESP_ERR_INVALID_STATE;
    stopExistingWorker();
    s_rec_path = path;
    s_rec_ms.store(0);
    s_mode.store(CaptureMode::FileRec);
    TaskHandle_t h = nullptr;
    // Standard internal-DRAM task so WAV recording writes to SPIFFS and exits cleanly via vTaskDelete
    if (xTaskCreatePinnedToCore(captureFileTaskEntry, "aud_rec", 5120, this, 3, &h, 1) != pdPASS) {
        s_mode.store(CaptureMode::None);
        return ESP_ERR_NO_MEM;
    }
    s_worker.store(h);
    return ESP_OK;
}

esp_err_t AudioEngine::stopRecordingToFile()
{
    if (s_mode.load() == CaptureMode::FileRec) {
        stopExistingWorker();
    }
    return ESP_OK;
}

bool AudioEngine::isRecordingToFile() const { return s_mode.load() == CaptureMode::FileRec; }
uint32_t AudioEngine::getRecordedMs() const { return s_rec_ms.load(); }
float AudioEngine::getLiveMicLevel() const { return s_mic_level.load(); }

esp_err_t AudioEngine::startVoiceCapture()
{
    if (!s_ready.load() || !s_cap_task || !s_cap_start_sem) {
        xSemaphoreTake(s_mux, portMAX_DELAY);
        s_last_err = "Audio codec not initialized";
        xSemaphoreGive(s_mux);
        return ESP_ERR_INVALID_STATE;
    }
    stopExistingWorker();
    if (!s_voice_buf) {
        s_voice_buf = static_cast<int16_t *>(heap_caps_malloc(
            MAX_VOICE_SAMPLES * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (!s_voice_buf) {
        xSemaphoreTake(s_mux, portMAX_DELAY);
        s_last_err = "PSRAM voice buffer alloc failed";
        xSemaphoreGive(s_mux);
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_last_err.clear();
    xSemaphoreGive(s_mux);
    s_voice_samples.store(0);
    s_rec_ms.store(0);
    s_mic_level.store(0.0f);
    s_mode.store(CaptureMode::VoiceBuf);
    s_cap_active.store(true);
    xSemaphoreGive(s_cap_start_sem);
    return ESP_OK;
}

std::vector<uint8_t> AudioEngine::stopVoiceCaptureAsWav()
{
    if (s_mode.load() == CaptureMode::VoiceBuf) {
        stopExistingWorker();
    }
    std::vector<uint8_t> wav;
    size_t n = s_voice_samples.load();
    if (!s_voice_buf || n < 800) return wav;

    uint32_t data_bytes = static_cast<uint32_t>(n * sizeof(int16_t));
    WavHeader hdr = {};
    fillWavHeader(hdr, 16000, 1, data_bytes);
    wav.resize(sizeof(WavHeader) + data_bytes);
    std::memcpy(wav.data(), &hdr, sizeof(WavHeader));
    std::memcpy(wav.data() + sizeof(WavHeader), s_voice_buf, data_bytes);
    return wav;
}

bool AudioEngine::isVoiceCapturing() const { return s_mode.load() == CaptureMode::VoiceBuf; }
uint32_t AudioEngine::getVoiceElapsedMs() const { return s_rec_ms.load(); }

std::string AudioEngine::getLastError() const
{
    if (!s_mux) return {};
    xSemaphoreTake(s_mux, portMAX_DELAY);
    std::string copy = s_last_err;
    xSemaphoreGive(s_mux);
    return copy;
}

void AudioEngine::captureWorkerLoop()
{
    CaptureMode mode = s_mode.load();
    xSemaphoreTake(s_codec_mux, portMAX_DELAY);
    esp_err_t err = openDuplex(VOICE_RATE);
    if (err != ESP_OK) {
        xSemaphoreGive(s_codec_mux);
        ESP_LOGE(TAG, "openDuplex failed: %s", esp_err_to_name(err));
        xSemaphoreTake(s_mux, portMAX_DELAY);
        s_last_err = std::string("Mic open failed (") + esp_err_to_name(err) + ")";
        xSemaphoreGive(s_mux);
        s_mode.store(CaptureMode::None);
        return;
    }

    auto *raw = static_cast<int16_t *>(heap_caps_malloc(FFT_N * TDM_CH * sizeof(int16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (!raw) {
        raw = static_cast<int16_t *>(heap_caps_malloc(FFT_N * TDM_CH * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }

    float *re = nullptr;
    float *im = nullptr;
    float *win = nullptr;
    if (mode == CaptureMode::Spectrum) {
        re  = static_cast<float *>(heap_caps_malloc(FFT_N * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        im  = static_cast<float *>(heap_caps_malloc(FFT_N * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        win = static_cast<float *>(heap_caps_malloc(FFT_N * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (win) {
            for (int i = 0; i < FFT_N; ++i) {
                win[i] = 0.5f * (1.0f - std::cos(2.0f * 3.14159265f * i / (FFT_N - 1)));
            }
        }
    }

    auto *mono_frame = static_cast<int16_t *>(heap_caps_malloc(FFT_N * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    float *mags = (mode == CaptureMode::Spectrum)
        ? static_cast<float *>(heap_caps_malloc((FFT_N / 2) * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT))
        : nullptr;

    if (!raw || !mono_frame || (mode == CaptureMode::Spectrum && (!re || !im || !win || !mags))) {
        ESP_LOGE(TAG, "Capture buffer alloc failed");
        xSemaphoreTake(s_mux, portMAX_DELAY);
        s_last_err = "Mic buffer alloc failed";
        xSemaphoreGive(s_mux);
        if (raw) free(raw);
        if (mono_frame) free(mono_frame);
        if (mags) free(mags);
        if (re) free(re);
        if (im) free(im);
        if (win) free(win);
        closeDuplex();
        xSemaphoreGive(s_codec_mux);
        s_mode.store(CaptureMode::None);
        return;
    }

    FILE *wav_f = nullptr;
    uint32_t wav_data_bytes = 0;
    if (mode == CaptureMode::FileRec) {
        wav_f = std::fopen(s_rec_path.c_str(), "wb");
        if (wav_f) {
            WavHeader empty = {};
            std::fwrite(&empty, sizeof(empty), 1, wav_f);
        }
    }

    int64_t t_start = esp_timer_get_time();
    uint32_t decimate_acc = 0; // 24kHz -> 16kHz (keep 2 of every 3 samples)

    while (!s_stop_req.load()) {
        if (esp_codec_dev_read(s_rec_dev, raw, FFT_N * TDM_CH * sizeof(int16_t)) != ESP_CODEC_DEV_OK) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        // Extract dual front mics from verified TDM slots 0 and 2
        double rms_sum = 0.0;
        for (int i = 0; i < FFT_N; ++i) {
            int32_t m = (static_cast<int32_t>(raw[i * TDM_CH + 0]) + static_cast<int32_t>(raw[i * TDM_CH + 2])) / 2;
            mono_frame[i] = static_cast<int16_t>(m);
            float f = static_cast<float>(m) / 32768.0f;
            rms_sum += f * f;
            if (mode == CaptureMode::Spectrum) {
                re[i] = f * win[i];
                im[i] = 0.0f;
            }
        }

        float rms = static_cast<float>(std::sqrt(rms_sum / FFT_N));
        float db = 20.0f * std::log10(rms + 1e-6f);
        s_mic_level.store(std::clamp((db + 60.0f) / 55.0f, 0.0f, 1.0f));
        s_rec_ms.store(static_cast<uint32_t>((esp_timer_get_time() - t_start) / 1000LL));

        if (mode == CaptureMode::Spectrum) {
            fftRadix2(re, im, FFT_N);
            int max_bin = 1;
            float max_mag = 0.0f;
            for (int k = 1; k < FFT_N / 2; ++k) {
                float mag = std::sqrt(re[k] * re[k] + im[k] * im[k]) / (FFT_N * 0.5f);
                mags[k] = mag;
                if (mag > max_mag) { max_mag = mag; max_bin = k; }
            }

            xSemaphoreTake(s_mux, portMAX_DELAY);
            s_spec.active = true;
            s_spec.spl_db = db;
            s_spec.dominant_hz = static_cast<float>(max_bin) * (static_cast<float>(VOICE_RATE) / FFT_N);
            for (int b = 0; b < SpectrumSnapshot::BANDS; ++b) {
                int k0 = 1 + (b * ((FFT_N / 2) - 2)) / SpectrumSnapshot::BANDS;
                int k1 = std::max(k0 + 1, 1 + ((b + 1) * ((FFT_N / 2) - 2)) / SpectrumSnapshot::BANDS);
                float peak_m = 0.0f;
                for (int k = k0; k < k1 && k < FFT_N / 2; ++k) {
                    if (mags[k] > peak_m) peak_m = mags[k];
                }
                float b_db = 20.0f * std::log10(peak_m + 1e-6f);
                float norm = std::clamp((b_db + 72.0f) / 62.0f, 0.0f, 1.0f);
                s_spec.bands_norm[b] = s_spec.bands_norm[b] * 0.35f + norm * 0.65f;
                if (s_spec.bands_norm[b] > s_spec.peaks_norm[b]) {
                    s_spec.peaks_norm[b] = s_spec.bands_norm[b];
                } else {
                    s_spec.peaks_norm[b] = std::max(0.0f, s_spec.peaks_norm[b] - 0.025f);
                }
            }
            xSemaphoreGive(s_mux);
        } else if (mode == CaptureMode::FileRec && wav_f) {
            std::fwrite(mono_frame, sizeof(int16_t), FFT_N, wav_f);
            wav_data_bytes += FFT_N * sizeof(int16_t);
        } else if (mode == CaptureMode::VoiceBuf && s_voice_buf) {
            size_t idx = s_voice_samples.load();
            for (int i = 0; i < FFT_N && idx < MAX_VOICE_SAMPLES; ++i) {
                // Simple 3:2 decimation 24kHz -> 16kHz
                if ((decimate_acc++ % 3) != 2) {
                    s_voice_buf[idx++] = mono_frame[i];
                }
            }
            s_voice_samples.store(idx);
            if (idx >= MAX_VOICE_SAMPLES) break;
        } else if (mode == CaptureMode::KeywordSpotter) {
            // Wake-word-only voice cadence trigger (zero audio stored to flash/SD!)
            static float s_noise_floor = 0.015f;
            static bool s_in_syllable = false;
            static int s_syl_frames = 0;
            static int s_syl_count = 0;
            static int64_t s_last_syl_us = 0;
            static int64_t s_kw_cool_us = 0;

            int zc = 0;
            for (int i = 1; i < FFT_N; ++i) {
                if ((mono_frame[i - 1] >= 0 && mono_frame[i] < 0) ||
                    (mono_frame[i - 1] < 0 && mono_frame[i] >= 0)) {
                    ++zc;
                }
            }
            float zcr = static_cast<float>(zc) / static_cast<float>(FFT_N);
            int64_t now_us = esp_timer_get_time();

            if (!s_in_syllable) {
                s_noise_floor = 0.985f * s_noise_floor + 0.015f * std::min(rms, 0.08f);
            }
            float thresh = std::max(0.055f, s_noise_floor * 3.8f);
            bool voice_like = (rms > thresh && zcr >= 0.025f && zcr <= 0.28f);

            if (voice_like) {
                s_in_syllable = true;
                s_syl_frames++;
            } else if (s_in_syllable) {
                s_in_syllable = false;
                if (s_syl_frames >= 5 && s_syl_frames <= 45 && now_us > s_kw_cool_us) {
                    if ((now_us - s_last_syl_us) < 1100000LL) {
                        s_syl_count++;
                        if (s_syl_count >= 2) {
                            s_syl_count = 0;
                            s_kw_cool_us = now_us + 3500000LL;
                            float snr_db = 20.0f * std::log10((rms + 1e-5f) / (s_noise_floor + 1e-5f));
                            char pjson[96];
                            std::snprintf(pjson, sizeof(pjson),
                                          "{\"keyword\":\"wake_trigger\",\"snr_db\":%.1f,\"rec\":false}",
                                          snr_db);
                            ReconPipe::instance().pushEvent(
                                ReconEventType::Keyword, "MIC_WAKE_ES7210", pjson,
                                "Mic Wake-Word Trigger", static_cast<int>(db), 0.90f);
                            BoardHal::instance().haptic(HapticPattern::DoubleClick);
                        }
                    } else {
                        s_syl_count = 1;
                    }
                    s_last_syl_us = now_us;
                }
                s_syl_frames = 0;
            }
        }
    }

    if (wav_f) {
        WavHeader hdr = {};
        fillWavHeader(hdr, VOICE_RATE, 1, wav_data_bytes);
        std::fseek(wav_f, 0, SEEK_SET);
        std::fwrite(&hdr, sizeof(hdr), 1, wav_f);
        std::fclose(wav_f);
    }

    if (raw) free(raw);
    if (mono_frame) free(mono_frame);
    if (mags) free(mags);
    if (re) free(re);
    if (im) free(im);
    if (win) free(win);

    closeDuplex();
    xSemaphoreGive(s_codec_mux);

    s_mode.store(CaptureMode::None);
}

esp_err_t AudioEngine::playPcm16Mono(const int16_t *samples, size_t count, uint32_t sample_rate)
{
    if (!s_ready.load() || !samples || count == 0) return ESP_ERR_INVALID_ARG;
    constexpr size_t CHUNK = 512;
    auto *stereo = static_cast<int16_t *>(heap_caps_malloc(CHUNK * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!stereo) return ESP_ERR_NO_MEM;

    xSemaphoreTake(s_codec_mux, portMAX_DELAY);
    esp_err_t err = openSpeakerOnly(sample_rate);
    if (err == ESP_OK) {
        size_t pos = 0;
        while (pos < count) {
            size_t n = std::min(CHUNK, count - pos);
            for (size_t i = 0; i < n; ++i) {
                stereo[i * 2] = samples[pos + i];
                stereo[i * 2 + 1] = samples[pos + i];
            }
            esp_codec_dev_write(s_play_dev, stereo, n * 4);
            pos += n;
        }
        vTaskDelay(pdMS_TO_TICKS(25));
        if (s_play_dev) esp_codec_dev_close(s_play_dev);
    }
    xSemaphoreGive(s_codec_mux);
    free(stereo);
    return err;
}

esp_err_t AudioEngine::playTone(float freq_hz, int duration_ms)
{
    if (!s_ready.load()) return ESP_ERR_INVALID_STATE;
    duration_ms = std::clamp(duration_ms, 20, 3000);
    size_t n = static_cast<size_t>((VOICE_RATE * duration_ms) / 1000);
    std::vector<int16_t> buf(n);
    for (size_t i = 0; i < n; ++i) {
        float env = 1.0f;
        if (i < 120) env = static_cast<float>(i) / 120.0f;
        else if (i + 120 > n) env = static_cast<float>(n - i) / 120.0f;
        float s = std::sin(2.0f * 3.14159265f * freq_hz * static_cast<float>(i) / VOICE_RATE);
        buf[i] = static_cast<int16_t>(s * env * 14000.0f);
    }
    return playPcm16Mono(buf.data(), buf.size(), VOICE_RATE);
}

void AudioEngine::playBeepAsync(float freq_hz, int duration_ms)
{
    if (!s_ready.load() || !s_beep_q) return;
    // Skip async beep if actively recording/spectrum so we don't kill capture
    if (s_mode.load() != CaptureMode::None) return;
    BeepCmd cmd = {freq_hz, std::clamp(duration_ms, 20, 600)};
    xQueueSend(s_beep_q, &cmd, 0);
}

void AudioEngine::beepWorkerLoop()
{
    BeepCmd cmd = {};
    while (true) {
        if (xQueueReceive(s_beep_q, &cmd, portMAX_DELAY) == pdTRUE) {
            // Non-blocking check so an async beep never preempts or races live capture/WAV playback
            if (s_mode.load() == CaptureMode::None && xSemaphoreTake(s_codec_mux, 0) == pdTRUE) {
                xSemaphoreGive(s_codec_mux);
                playTone(cmd.freq_hz, cmd.duration_ms);
            }
        }
    }
}

esp_err_t AudioEngine::playChime(bool ascending)
{
    if (ascending) {
        playTone(660.0f, 65);
        return playTone(990.0f, 95);
    } else {
        playTone(880.0f, 65);
        return playTone(520.0f, 95);
    }
}

esp_err_t AudioEngine::playWavBuffer(const uint8_t *data, size_t len)
{
    if (!data || len < sizeof(WavHeader)) return ESP_ERR_INVALID_ARG;
    if (std::memcmp(data, "RIFF", 4) != 0) {
        // Assume raw 24kHz 16-bit mono PCM (OpenAI TTS default `pcm` format!)
        return playPcm16Mono(reinterpret_cast<const int16_t *>(data), len / 2, 24000);
    }
    uint32_t rate = 24000;
    uint16_t ch = 1;
    size_t pos = 12;
    while (pos + 8 <= len) {
        uint32_t csz = 0;
        std::memcpy(&csz, data + pos + 4, 4);
        if (std::memcmp(data + pos, "fmt ", 4) == 0 && pos + 24 <= len) {
            std::memcpy(&ch, data + pos + 10, 2);
            std::memcpy(&rate, data + pos + 12, 4);
        } else if (std::memcmp(data + pos, "data", 4) == 0) {
            const int16_t *pcm = reinterpret_cast<const int16_t *>(data + pos + 8);
            size_t avail = std::min<size_t>(csz, len - (pos + 8));
            if (ch == 1) {
                return playPcm16Mono(pcm, avail / 2, rate);
            } else {
                size_t frames = avail / 4;
                std::vector<int16_t> mono(frames);
                for (size_t i = 0; i < frames; ++i) {
                    mono[i] = static_cast<int16_t>((static_cast<int32_t>(pcm[i * 2]) + pcm[i * 2 + 1]) / 2);
                }
                return playPcm16Mono(mono.data(), mono.size(), rate);
            }
        }
        pos += 8 + csz + (csz & 1);
    }
    return ESP_FAIL;
}

esp_err_t AudioEngine::playWavFile(const std::string &path)
{
    stopExistingWorker();
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) return ESP_ERR_NOT_FOUND;
    std::fseek(f, 0, SEEK_END);
    long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (sz <= 44 || sz > 2 * 1024 * 1024) {
        std::fclose(f);
        return ESP_ERR_INVALID_SIZE;
    }
    uint8_t *buf = static_cast<uint8_t *>(heap_caps_malloc(static_cast<size_t>(sz), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!buf) {
        std::fclose(f);
        return ESP_ERR_NO_MEM;
    }
    size_t rd = std::fread(buf, 1, static_cast<size_t>(sz), f);
    std::fclose(f);
    esp_err_t err = playWavBuffer(buf, rd);
    free(buf);
    return err;
}

namespace {
std::atomic<bool> s_playing_file{false};
struct WavPlayJob {
    std::string path;
    bool resume_spectrum = false;
};
} // namespace

esp_err_t AudioEngine::playWavFileAsync(const std::string &path, bool resume_spectrum)
{
    if (!s_ready.load() || path.empty()) return ESP_ERR_INVALID_ARG;
    if (s_playing_file.exchange(true)) return ESP_ERR_INVALID_STATE;
    auto *job = new WavPlayJob{path, resume_spectrum};
    // Internal DRAM stack so SPIFFS/FATFS fopen/fread is 100% cache-safe
    if (xTaskCreatePinnedToCore(
            [](void *arg) {
                auto *j = static_cast<WavPlayJob *>(arg);
                AudioEngine::instance().playWavFile(j->path);
                bool resume = j->resume_spectrum;
                delete j;
                s_playing_file.store(false);
                if (resume) {
                    AudioEngine::instance().startSpectrum();
                }
                vTaskDelete(nullptr);
            },
            "aud_play", 4096, job, 3, nullptr, 1) != pdPASS) {
        delete job;
        s_playing_file.store(false);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

bool AudioEngine::isPlayingFile() const { return s_playing_file.load(); }

} // namespace cipher
