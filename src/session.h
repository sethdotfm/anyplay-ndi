// One open source: a thread that moves frames from the receiver to the shared memory and
// reports the format, the timecode and the state.
#pragma once

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <vector>

#include "ring.h"
#include "runtime.h"

class Session {
  public:
    Session(std::unique_ptr<Receiver> receiver, bool lowest_bandwidth);
    ~Session();

  private:
    using Clock = std::chrono::steady_clock;
    enum class State { waiting, running, no_signal };

    struct Format {
        int width = 0, height = 0, fps_num = 0, fps_den = 1, channels = 0, sample_rate = 0;
        bool progressive = true;
        bool operator==(const Format& o) const {
            return width == o.width && height == o.height && fps_num == o.fps_num && fps_den == o.fps_den &&
                   channels == o.channels && sample_rate == o.sample_rate && progressive == o.progressive;
        }
    };

    void run();
    void on_audio(const AudioFrame& frame);
    void on_video(const VideoFrame& frame);
    void on_picture(const VideoFrame& frame);
    bool apply(const Format& next);
    void lose_signal();
    void report(State state);
    std::string format_json() const;

    std::unique_ptr<Receiver> receiver_;
    const bool lowest_;
    State state_ = State::waiting;
    Format format_;
    std::unique_ptr<Ring> ring_;
    bool opened_ = false;
    AudioQueue audio_;
    std::vector<uint8_t> woven_;  // A full picture from two fields.
    VideoFrame first_field_;  // Its data is null when no first field waits.
    uint64_t dropped_before_ = 0;  // By the rings before this one.
    bool gap_ = false;
    bool bad_size_reported_ = false;
    bool failed_ = false;
    Clock::time_point first_picture_{};
    Clock::time_point last_picture_;
    Clock::time_point last_status_;
    std::atomic<bool> stop_{false};
    std::thread thread_;  // Last, so that it starts after the rest exists.
};
