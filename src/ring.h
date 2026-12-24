// The slots in shared memory: docs/PROTOCOL.md, "Shared memory".
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "runtime.h"
#include "shm.h"

constexpr uint32_t kSlots = 4;
constexpr uint64_t kHeaderBytes = 64;
constexpr uint64_t kRecordBytes = 64;

constexpr uint32_t kFlagInterlaced = 1;
constexpr uint32_t kFlagAlpha = 2;
constexpr uint32_t kFlagGap = 4;

struct SlotInfo {
    int64_t timecode = 0;
    uint32_t flags = 0;
};

// Interleaved s32 samples that wait for the next picture. Holds one second at most.
class AudioQueue {
  public:
    // A change of layout empties the queue.
    void push(const AudioFrame& frame);
    void clear() { samples_.clear(); }
    // Drops all but the newest `frames` samples for each channel. This is not a gap.
    void keep_newest(uint32_t frames);
    int channels() const { return channels_; }
    int sample_rate() const { return rate_; }
    // Moves up to `max_frames` samples for each channel to `out` and returns their number.
    uint32_t take(int32_t* out, uint32_t max_frames);
    // True once after samples were lost.
    bool take_gap();

  private:
    std::vector<int32_t> samples_;
    int channels_ = 0;
    int rate_ = 0;
    bool gap_ = false;
};

// NDI float to a full-scale s32: the reference sine of +-1.0 lands at -20 dBFS (SMPTE).
int32_t to_s32(float sample);

// The most audio that goes with one picture, for each channel. 0 when a rate is unknown.
uint32_t samples_per_picture(int sample_rate, int fps_num, int fps_den);

class Ring {
  public:
    // The room for the audio of one slot, in samples for each channel.
    static uint32_t audio_room(int sample_rate, int fps_num, int fps_den);
    static std::unique_ptr<Ring> create(int width, int height, int channels, uint32_t audio_room,
                                        std::string& error);

    // `picture` is one packed or padded BGRA picture of the ring's size.
    void write(const uint8_t* picture, int stride, AudioQueue& audio, SlotInfo info);

    uint64_t dropped() const;
    const SharedMemory& memory() const { return *memory_; }

  private:
    Ring() = default;

    std::unique_ptr<SharedMemory> memory_;
    int width_ = 0;
    int height_ = 0;
    uint32_t audio_room_ = 0;
    uint64_t picture_bytes_ = 0;
    uint64_t slot_bytes_ = 0;
    uint64_t records_at_ = 0;
};
