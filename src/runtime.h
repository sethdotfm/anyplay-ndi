// The seam between the helper and the NDI runtime. runtime_ndi.cpp is the only file that uses
// the NDI SDK. runtime_fake.cpp implements the same interface for the tests.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct Source {
    std::string name;
    std::string url;  // Empty when the runtime gives none.
};

enum class Scan { progressive, interleaved, field0, field1 };

struct VideoFrame {
    int width = 0;
    int height = 0;  // Lines in `data`: of one field for field0 and field1.
    int stride = 0;  // Bytes from one line to the next.
    int fps_num = 0;
    int fps_den = 1;
    Scan scan = Scan::progressive;
    bool alpha = false;  // False: the fourth byte has no meaning.
    int64_t timecode = 0;  // 100 ns ticks. INT64_MAX: the sender set none.
    const uint8_t* data = nullptr;  // B, G, R, A or X, 8 bits each.
};

struct AudioFrame {
    int channels = 0;
    int sample_rate = 0;
    int samples = 0;  // For each channel.
    int stride = 0;  // Bytes from one channel to the next.
    const uint8_t* data = nullptr;  // Planar 32-bit float. A sine of +-1.0 is the reference level.
};

enum class Capture { none, video, audio };

class Receiver {
  public:
    virtual ~Receiver() = default;
    // Waits up to `timeout_ms`. The frame's data stays valid until the next call.
    virtual Capture capture(VideoFrame& video, AudioFrame& audio, int timeout_ms) = 0;
    // False while the source is offline. The receiver connects again by itself.
    virtual bool connected() = 0;
};

class Runtime {
  public:
    virtual ~Runtime() = default;
    // For the `helper` text of the hello.
    virtual std::string name() const = 0;
    // The first call may wait up to about 1.5 s for discovery.
    virtual std::vector<Source> sources() = 0;
    // Null when the receiver cannot be made. An offline source is not a failure.
    virtual std::unique_ptr<Receiver> open(const std::string& source, bool lowest_bandwidth) = 0;
};

// Null when the NDI runtime is not installed or does not start. The arguments are for the fake.
std::unique_ptr<Runtime> make_runtime(int argc, char** argv);
