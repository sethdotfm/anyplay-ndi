#include "ring.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

namespace {

constexpr uint64_t kWrittenAt = 24;
constexpr uint64_t kReadAt = 32;
constexpr uint64_t kDroppedAt = 40;

static_assert(std::atomic<uint64_t>::is_always_lock_free && sizeof(std::atomic<uint64_t>) == 8,
              "the counters are shared between two processes");

std::atomic<uint64_t>& counter(uint8_t* at) { return *reinterpret_cast<std::atomic<uint64_t>*>(at); }

// Every target is little-endian, as the layout is.
template <typename T>
void put(uint8_t* at, T value) {
    std::memcpy(at, &value, sizeof value);
}

}  // namespace

int32_t to_s32(float sample) {
    // +-1.0 is 20 dB, a factor of 10, below full scale.
    const double scaled = static_cast<double>(sample) * (2147483648.0 / 10.0);
    if (std::isnan(scaled)) return 0;
    if (scaled >= 2147483647.0) return INT32_MAX;
    if (scaled <= -2147483648.0) return INT32_MIN;
    return static_cast<int32_t>(std::lrint(scaled));
}

void AudioQueue::push(const AudioFrame& f) {
    if (f.channels != channels_ || f.sample_rate != rate_) {
        clear();
        channels_ = f.channels;
        rate_ = f.sample_rate;
    }
    const size_t channels = static_cast<size_t>(f.channels);
    const size_t start = samples_.size();
    samples_.resize(start + channels * static_cast<size_t>(f.samples));
    for (size_t c = 0; c < channels; ++c) {
        const uint8_t* plane = f.data + c * static_cast<size_t>(f.stride);
        for (size_t i = 0; i < static_cast<size_t>(f.samples); ++i) {
            float v;
            std::memcpy(&v, plane + i * sizeof v, sizeof v);
            samples_[start + i * channels + c] = to_s32(v);
        }
    }
    const size_t limit = channels * static_cast<size_t>(rate_);
    if (samples_.size() > limit) {
        samples_.erase(samples_.begin(), samples_.end() - static_cast<std::ptrdiff_t>(limit));
        gap_ = true;
    }
}

void AudioQueue::keep_newest(uint32_t frames) {
    const size_t keep = static_cast<size_t>(frames) * static_cast<size_t>(channels_);
    if (samples_.size() > keep) {
        samples_.erase(samples_.begin(), samples_.end() - static_cast<std::ptrdiff_t>(keep));
    }
    gap_ = false;
}

uint32_t AudioQueue::take(int32_t* out, uint32_t max_frames) {
    if (channels_ == 0) return 0;
    const size_t frames = std::min<size_t>(max_frames, samples_.size() / static_cast<size_t>(channels_));
    const auto end = samples_.begin() + static_cast<std::ptrdiff_t>(frames * static_cast<size_t>(channels_));
    std::copy(samples_.begin(), end, out);
    samples_.erase(samples_.begin(), end);
    return static_cast<uint32_t>(frames);
}

bool AudioQueue::take_gap() {
    const bool gap = gap_;
    gap_ = false;
    return gap;
}

uint32_t samples_per_picture(int sample_rate, int fps_num, int fps_den) {
    if (sample_rate <= 0 || fps_num <= 0 || fps_den <= 0) return 0;
    const double each = std::ceil(static_cast<double>(sample_rate) * fps_den / fps_num);
    // One second is the most that the queue can hold.
    return static_cast<uint32_t>(std::min(each, static_cast<double>(sample_rate)));
}

uint32_t Ring::audio_room(int sample_rate, int fps_num, int fps_den) {
    if (sample_rate <= 0) return 0;
    // Audio arrives in blocks that do not match the pictures, so leave room for a late block.
    return std::max<uint32_t>(4096, samples_per_picture(sample_rate, fps_num, fps_den) * 2);
}

std::unique_ptr<Ring> Ring::create(int width, int height, int channels, uint32_t audio_room, std::string& error) {
    std::unique_ptr<Ring> ring(new Ring);
    ring->width_ = width;
    ring->height_ = height;
    ring->audio_room_ = audio_room;
    ring->picture_bytes_ = static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4;
    const uint64_t audio_bytes = static_cast<uint64_t>(audio_room) * static_cast<uint64_t>(channels) * 4;
    ring->slot_bytes_ = ring->picture_bytes_ + audio_bytes;
    ring->records_at_ = (kHeaderBytes + ring->slot_bytes_ * kSlots + 63) / 64 * 64;
    ring->memory_ = SharedMemory::create(ring->records_at_ + kRecordBytes * kSlots, error);
    if (!ring->memory_) return nullptr;
    uint8_t* h = ring->memory_->data();
    std::memcpy(h, "APDL", 4);
    put<uint32_t>(h + 4, 1);
    put<uint32_t>(h + 8, kSlots);
    put<uint32_t>(h + 12, static_cast<uint32_t>(ring->picture_bytes_));
    put<uint32_t>(h + 16, static_cast<uint32_t>(audio_bytes));
    put<uint32_t>(h + 20, static_cast<uint32_t>(channels));
    put<uint64_t>(h + 48, ring->records_at_);
    put<uint32_t>(h + 56, static_cast<uint32_t>(kRecordBytes));
    return ring;
}

void Ring::write(const uint8_t* picture, int stride, AudioQueue& audio, SlotInfo info) {
    uint8_t* base = memory_->data();
    const uint64_t n = counter(base + kWrittenAt).load(std::memory_order_relaxed);
    const uint64_t read = counter(base + kReadAt).load(std::memory_order_acquire);
    if (read <= n && n - read >= kSlots) counter(base + kDroppedAt).fetch_add(1, std::memory_order_relaxed);

    uint8_t* slot = base + kHeaderBytes + (n % kSlots) * slot_bytes_;
    uint8_t* record = base + records_at_ + (n % kSlots) * kRecordBytes;
    // 0 while the slot changes, so a reader that is still in it can tell.
    counter(record).store(0, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);

    const size_t row = static_cast<size_t>(width_) * 4;
    if (static_cast<size_t>(stride) == row) {
        std::memcpy(slot, picture, picture_bytes_);
    } else {
        for (int y = 0; y < height_; ++y) {
            std::memcpy(slot + static_cast<size_t>(y) * row,
                        picture + static_cast<size_t>(y) * static_cast<size_t>(stride), row);
        }
    }
    if (!(info.flags & kFlagAlpha)) {
        for (uint64_t i = 3; i < picture_bytes_; i += 4) slot[i] = 255;
    }
    const uint32_t samples = audio.take(reinterpret_cast<int32_t*>(slot + picture_bytes_), audio_room_);

    put<int64_t>(record + 8, info.timecode);
    put<uint32_t>(record + 16, samples);
    put<uint32_t>(record + 20, info.flags);
    counter(record).store(n + 1, std::memory_order_release);
    counter(base + kWrittenAt).store(n + 1, std::memory_order_release);
}

uint64_t Ring::dropped() const {
    return counter(memory_->data() + kDroppedAt).load(std::memory_order_relaxed);
}
