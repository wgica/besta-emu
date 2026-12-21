#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

class AudioOutput {
public:
    explicit AudioOutput(bool enabled = true);
    ~AudioOutput();

    AudioOutput(const AudioOutput&) = delete;
    AudioOutput& operator=(const AudioOutput&) = delete;

    void set_enabled(bool enabled);
    bool is_enabled() const { return _enabled.load(std::memory_order_acquire); }
    bool is_stream_active() const { return _stream_active.load(std::memory_order_acquire); }
    uint32_t desired_rate() const {
        std::lock_guard<std::mutex> lk(_mu);
        return _desired_rate;
    }
    uint16_t desired_channels() const {
        std::lock_guard<std::mutex> lk(_mu);
        return _desired_channels;
    }

    void start_stream(uint32_t sample_rate, uint16_t channels);
    void submit_pcm(const uint8_t* data, size_t len);
    void stop_stream();
    void play_key_beep();
    int queued_buffers() const;
    void close();

private:
    bool ensure_device(uint32_t sample_rate, uint16_t channels);
    void close_device_locked();
    void submit_locked(const uint8_t* data, size_t len);

    std::atomic<bool> _enabled{true};
    std::atomic<bool> _stream_active{false};
    mutable std::mutex _mu;
    void* _hwo = nullptr;
    uint32_t _cur_rate = 0;
    uint16_t _cur_channels = 0;
    uint32_t _desired_rate = 16000;
    uint16_t _desired_channels = 1;

    struct Slot;
    std::vector<Slot> _slots;
    std::vector<uint8_t> _beep_pcm;
};
