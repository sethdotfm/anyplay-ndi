#include "session.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

#include "output.h"
#include "json.h"

using namespace std::chrono_literals;

namespace {

constexpr int kCaptureTimeoutMs = 100;
// No picture for this long is a lost signal, also when the source is still connected.
constexpr auto kSignalTimeout = 2s;
constexpr auto kStatusPeriod = 1s;
// The first picture waits this long for audio, so that a normal source opens once with its
// channels and not first without them.
constexpr auto kAudioWait = 500ms;
constexpr int kMaxSide = 16384;
constexpr int kMaxChannels = 256;
constexpr int kMaxSampleRate = 384000;

}  // namespace

Session::Session(std::unique_ptr<Receiver> receiver, bool lowest_bandwidth)
    : receiver_(std::move(receiver)),
      lowest_(lowest_bandwidth),
      last_picture_(Clock::now()),
      last_status_(last_picture_),
      thread_([this] { run(); }) {}

Session::~Session() {
    stop_ = true;
    thread_.join();
}

void Session::run() {
    while (!stop_ && !failed_) {
        VideoFrame video;
        AudioFrame audio;
        const Capture got = receiver_->capture(video, audio, kCaptureTimeoutMs);
        if (got == Capture::video) {
            last_picture_ = Clock::now();
            on_video(video);
        } else if (got == Capture::audio) {
            on_audio(audio);
        }
        const auto now = Clock::now();
        // Only with an empty queue: frames that arrived before the loss still come out.
        const bool offline = state_ == State::running && got == Capture::none && !receiver_->connected();
        if (state_ != State::no_signal && (offline || now - last_picture_ >= kSignalTimeout)) {
            lose_signal();
        } else if (state_ == State::running && now - last_status_ >= kStatusPeriod) {
            report(State::running);
        }
    }
}

void Session::lose_signal() {
    audio_.clear();
    first_field_.data = nullptr;
    gap_ = opened_;
    report(State::no_signal);
}

void Session::report(State state) {
    state_ = state;
    last_status_ = Clock::now();
    const uint64_t dropped = dropped_before_ + (ring_ ? ring_->dropped() : 0);
    emit(std::string("{\"type\":\"status\",\"state\":\"") + (state == State::running ? "running" : "no_signal") +
         "\",\"dropped\":" + std::to_string(dropped) + "}");
}

void Session::on_audio(const AudioFrame& f) {
    if (!f.data || f.channels <= 0 || f.channels > kMaxChannels || f.sample_rate <= 0 ||
        f.sample_rate > kMaxSampleRate || f.samples <= 0 ||
        static_cast<int64_t>(f.stride) < static_cast<int64_t>(f.samples) * 4) {
        return;
    }
    audio_.push(f);
}

void Session::on_video(const VideoFrame& f) {
    const bool field = f.scan == Scan::field0 || f.scan == Scan::field1;
    const int height = field ? static_cast<int>(std::min<int64_t>(int64_t{f.height} * 2, INT32_MAX)) : f.height;
    if (f.width <= 0 || height <= 0 || f.width > kMaxSide || height > kMaxSide) {
        if (!bad_size_reported_) emit_error("bad_mode", "The picture size of the NDI source is not supported.");
        bad_size_reported_ = true;
        return;
    }
    if (!f.data || f.stride < f.width * 4) return;
    bad_size_reported_ = false;
    if (!field) {
        first_field_.data = nullptr;
        on_picture(f);
        return;
    }

    // Weave: field 0 has the upper lines and comes first. A field without its partner is dropped.
    const bool second = f.scan == Scan::field1;
    if (second && (!first_field_.data || first_field_.width != f.width || first_field_.height != f.height)) {
        first_field_.data = nullptr;
        return;
    }
    const size_t row = static_cast<size_t>(f.width) * 4;
    woven_.resize(row * static_cast<size_t>(height));
    for (int y = 0; y < f.height; ++y) {
        std::memcpy(woven_.data() + (static_cast<size_t>(y) * 2 + (second ? 1 : 0)) * row,
                    f.data + static_cast<size_t>(y) * static_cast<size_t>(f.stride), row);
    }
    if (!second) {
        first_field_ = f;
        first_field_.data = woven_.data();
        return;
    }
    VideoFrame picture = first_field_;
    first_field_.data = nullptr;
    picture.height = height;
    picture.stride = static_cast<int>(row);
    picture.scan = Scan::interleaved;
    on_picture(picture);
}

void Session::on_picture(const VideoFrame& f) {
    const auto now = Clock::now();
    if (!opened_ && audio_.channels() == 0) {
        if (first_picture_ == Clock::time_point{}) first_picture_ = now;
        if (now - first_picture_ < kAudioWait) return;
    }
    Format next;
    next.width = f.width;
    next.height = f.height;
    if (f.fps_num > 0 && f.fps_den > 0) {
        next.fps_num = f.fps_num;
        next.fps_den = f.fps_den;
    }
    next.progressive = f.scan == Scan::progressive;
    next.channels = audio_.channels();
    next.sample_rate = audio_.sample_rate();
    if ((!opened_ || !(next == format_)) && !apply(next)) return;
    if (state_ != State::running) {
        // Audio that came without pictures would play late, so keep only what belongs to this one.
        audio_.keep_newest(samples_per_picture(next.sample_rate, next.fps_num, next.fps_den));
        report(State::running);
    }

    SlotInfo info;
    info.timecode = f.timecode;
    if (audio_.take_gap()) gap_ = true;
    info.flags = (next.progressive ? 0 : kFlagInterlaced) | (f.alpha ? kFlagAlpha : 0) | (gap_ ? kFlagGap : 0);
    gap_ = false;
    ring_->write(f.data, f.stride, audio_, info);
    emit("{\"type\":\"timecode\",\"ticks\":" + std::to_string(f.timecode) + "}");
}

// Each format gets a new area, so all slots of one area have one format.
bool Session::apply(const Format& next) {
    std::string why;
    auto ring = Ring::create(next.width, next.height, next.channels,
                             Ring::audio_room(next.sample_rate, next.fps_num, next.fps_den), why);
    if (!ring) {
        emit_error("io", "The shared memory could not be made: " + why);
        emit("{\"type\":\"status\",\"state\":\"idle\",\"dropped\":" + std::to_string(dropped_before_) + "}");
        failed_ = true;
        return false;
    }
    // The old area keeps its name until AnyPlay can read about the new one.
    const std::unique_ptr<Ring> old = std::move(ring_);
    if (old) dropped_before_ += old->dropped();
    ring_ = std::move(ring);
    format_ = next;
    const SharedMemory& memory = ring_->memory();
    emit(std::string("{\"type\":\"") + (opened_ ? "format" : "opened") + "\",\"shm\":{\"name\":" +
         quote(memory.name()) + ",\"size\":" + std::to_string(memory.size()) + "},\"format\":" + format_json() + "}");
    opened_ = true;
    return true;
}

std::string Session::format_json() const {
    // The standard SDK gives decoded frames and does not name the codec of the sender.
    return "{\"codec\":\"full\",\"width\":" + std::to_string(format_.width) +
           ",\"height\":" + std::to_string(format_.height) + ",\"fps_num\":" + std::to_string(format_.fps_num) +
           ",\"fps_den\":" + std::to_string(format_.fps_den) +
           ",\"progressive\":" + (format_.progressive ? "true" : "false") +
           ",\"audio_channels\":" + std::to_string(format_.channels) +
           ",\"sample_rate\":" + std::to_string(format_.sample_rate) + ",\"bandwidth\":\"" +
           (lowest_ ? "lowest" : "highest") + "\"}";
}
