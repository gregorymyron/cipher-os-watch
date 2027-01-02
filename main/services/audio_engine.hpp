#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "esp_err.h"

namespace cipher {

struct SpectrumSnapshot {
    static constexpr int BANDS = 32;
    float bands_norm[BANDS] = {}; // 0.0 .. 1.0
    float peaks_norm[BANDS] = {}; // 0.0 .. 1.0
    float spl_db = -80.0f;
    float dominant_hz = 0.0f;
    bool active = false;
};

class AudioEngine {
public:
    static AudioEngine &instance();

    esp_err_t init();
    bool isReady() const;

    void setVolume(int percent);
    int getVolume() const;

    // 32-band Live FFT Acoustic Spectrum Analyzer (uses ES7210 dual mics)
    esp_err_t startSpectrum();
    void stopSpectrum();
    SpectrumSnapshot getSpectrum() const;

    // Wake-Keyword Spotter on ES7210 I2S (zero continuous recording to disk!)
    esp_err_t setKeywordSpotterEnabled(bool enable);
    bool isKeywordSpotterEnabled() const;

    // Voice Memo WAV Recorder to SD card
    esp_err_t startRecordingToFile(const std::string &path);
    esp_err_t stopRecordingToFile();
    bool isRecordingToFile() const;
    uint32_t getRecordedMs() const;
    float getLiveMicLevel() const; // 0.0 .. 1.0

    // PSRAM Voice Capture for GHOST AI STT (records mono 16kHz WAV in PSRAM)
    esp_err_t startVoiceCapture();
    std::vector<uint8_t> stopVoiceCaptureAsWav();
    bool isVoiceCapturing() const;
    uint32_t getVoiceElapsedMs() const;
    std::string getLastError() const;

    // Playback (ES8311 DAC + NS4150B Speaker Amp)
    esp_err_t playTone(float freq_hz, int duration_ms);
    void playBeepAsync(float freq_hz, int duration_ms);
    esp_err_t playChime(bool ascending = true);
    esp_err_t playPcm16Mono(const int16_t *samples, size_t count, uint32_t sample_rate);
    esp_err_t playWavBuffer(const uint8_t *data, size_t len);
    esp_err_t playWavFile(const std::string &path);
    esp_err_t playWavFileAsync(const std::string &path, bool resume_spectrum = false);
    bool isPlayingFile() const;

    // Internal worker tasks
    void captureWorkerLoop();
    void beepWorkerLoop();

private:
    AudioEngine() = default;
    esp_err_t openDuplex(uint32_t rate);
    esp_err_t openSpeakerOnly(uint32_t rate);
    void closeDuplex();
};

} // namespace cipher
