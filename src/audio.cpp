#include "audio.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <cmath>
#include <cstring>

struct AudioOutput::Slot {
    WAVEHDR hdr{};
    std::vector<uint8_t> buf;
    bool prepared = false;
};

static uint32_t clamp_rate(uint32_t r) {
    if (r < 4000) return 16000;
    if (r > 48000) return 48000;
    // Snap common Besta divider inaccuracies within 1.5%
    static constexpr uint32_t kRates[] = {8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000};
    for (uint32_t std_r : kRates) {
        int diff = static_cast<int>(r) - static_cast<int>(std_r);
        if (diff < 0) diff = -diff;
        if (diff * 66 <= static_cast<int>(std_r)) return std_r;
    }
    return r;
}

AudioOutput::AudioOutput(bool enabled) : _enabled(enabled), _slots(16) {
    for (auto& s : _slots) {
        s.buf.resize(4096);
    }
    // Synthesize a gentle 14ms 1100 Hz mono key click at 16000 Hz
    constexpr int samples = 224;
    _beep_pcm.resize(samples * 2);
    for (int i = 0; i < samples; ++i) {
        double env = std::sin(3.14159265 * i / samples);
        double v = std::sin(2.0 * 3.14159265 * 1100.0 * i / 16000.0) * env * 2800.0;
        int16_t s16 = static_cast<int16_t>(v);
        std::memcpy(_beep_pcm.data() + i * 2, &s16, 2);
    }
}

AudioOutput::~AudioOutput() {
    close();
}

void AudioOutput::set_enabled(bool enabled) {
    std::lock_guard<std::mutex> lk(_mu);
    _enabled.store(enabled, std::memory_order_release);
    if (!enabled) {
        if (_hwo) {
            waveOutReset(reinterpret_cast<HWAVEOUT>(_hwo));
        }
    } else if (_stream_active.load(std::memory_order_acquire)) {
        if (!_hwo || _cur_rate != _desired_rate || _cur_channels != _desired_channels) {
            ensure_device(_desired_rate, _desired_channels);
        }
    }
}

void AudioOutput::close_device_locked() {
    if (!_hwo) return;
    HWAVEOUT hwo = reinterpret_cast<HWAVEOUT>(_hwo);
    waveOutReset(hwo);
    for (auto& s : _slots) {
        if (s.prepared) {
            waveOutUnprepareHeader(hwo, &s.hdr, sizeof(WAVEHDR));
            s.prepared = false;
        }
        std::memset(&s.hdr, 0, sizeof(WAVEHDR));
    }
    waveOutClose(hwo);
    _hwo = nullptr;
    _cur_rate = 0;
    _cur_channels = 0;
}

bool AudioOutput::ensure_device(uint32_t sample_rate, uint16_t channels) {
    sample_rate = clamp_rate(sample_rate);
    channels = (channels == 2) ? 2 : 1;

    if (_hwo && _cur_rate == sample_rate && _cur_channels == channels) {
        return true;
    }
    close_device_locked();

    WAVEFORMATEX wfx{};
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = channels;
    wfx.nSamplesPerSec = sample_rate;
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = channels * 2;
    wfx.nAvgBytesPerSec = sample_rate * wfx.nBlockAlign;

    HWAVEOUT hwo = nullptr;
    MMRESULT res = waveOutOpen(&hwo, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL);
    if (res != MMSYSERR_NOERROR || !hwo) {
        return false;
    }
    _hwo = hwo;
    _cur_rate = sample_rate;
    _cur_channels = channels;
    return true;
}

void AudioOutput::submit_locked(const uint8_t* data, size_t len) {
    if (!_hwo || len == 0) return;
    HWAVEOUT hwo = reinterpret_cast<HWAVEOUT>(_hwo);

    for (auto& s : _slots) {
        if (!s.prepared || (s.hdr.dwFlags & WHDR_DONE)) {
            if (s.prepared) {
                waveOutUnprepareHeader(hwo, &s.hdr, sizeof(WAVEHDR));
                s.prepared = false;
            }
            if (s.buf.size() < len) s.buf.resize(len);
            std::memcpy(s.buf.data(), data, len);
            std::memset(&s.hdr, 0, sizeof(WAVEHDR));
            s.hdr.lpData = reinterpret_cast<LPSTR>(s.buf.data());
            s.hdr.dwBufferLength = static_cast<DWORD>(len);
            if (waveOutPrepareHeader(hwo, &s.hdr, sizeof(WAVEHDR)) == MMSYSERR_NOERROR) {
                s.prepared = true;
                waveOutWrite(hwo, &s.hdr, sizeof(WAVEHDR));
            }
            return;
        }
    }
}

void AudioOutput::start_stream(uint32_t sample_rate, uint16_t channels) {
    std::lock_guard<std::mutex> lk(_mu);
    _desired_rate = clamp_rate(sample_rate);
    _desired_channels = (channels == 2) ? 2 : 1;
    _stream_active.store(true, std::memory_order_release);
    if (!_enabled.load(std::memory_order_acquire)) return;
    if (ensure_device(_desired_rate, _desired_channels)) {
        waveOutReset(reinterpret_cast<HWAVEOUT>(_hwo));
    }
}

void AudioOutput::submit_pcm(const uint8_t* data, size_t len) {
    if (!_enabled.load(std::memory_order_acquire) || !_stream_active.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lk(_mu);
    if (!_enabled.load(std::memory_order_acquire) || !_stream_active.load(std::memory_order_acquire)) {
        return;
    }
    if (!_hwo || _cur_rate != _desired_rate || _cur_channels != _desired_channels) {
        ensure_device(_desired_rate, _desired_channels);
    }
    if (_hwo) {
        submit_locked(data, len);
    }
}

void AudioOutput::stop_stream() {
    _stream_active.store(false, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(_mu);
    if (_hwo) {
        waveOutReset(reinterpret_cast<HWAVEOUT>(_hwo));
    }
}

void AudioOutput::play_key_beep() {
    if (!_enabled.load(std::memory_order_relaxed) || _stream_active.load(std::memory_order_relaxed)) {
        return;
    }
    std::lock_guard<std::mutex> lk(_mu);
    if (ensure_device(16000, 1)) {
        submit_locked(_beep_pcm.data(), _beep_pcm.size());
    }
}

int AudioOutput::queued_buffers() const {
    std::lock_guard<std::mutex> lk(_mu);
    int q = 0;
    for (const auto& s : _slots) {
        if (s.prepared && !(s.hdr.dwFlags & WHDR_DONE)) ++q;
    }
    return q;
}

void AudioOutput::close() {
    _stream_active.store(false, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(_mu);
    close_device_locked();
}
