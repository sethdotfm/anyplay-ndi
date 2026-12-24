// The test version of the NDI runtime: no network and no SDK. The name of the source selects
// what it does. tests/test_protocol.py knows the same patterns.
//
// `--no-runtime` acts as a computer without the NDI runtime.

#include "runtime.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstring>
#include <deque>
#include <thread>

namespace {

using Clock = std::chrono::steady_clock;

struct Script {
    std::string name;
    int width = 64, height = 36, fps_num = 50, fps_den = 1;
    int channels = 2;  // 0: no audio.
    int audio_from = 0;  // The first picture with audio.
    int pad = 0;  // Bytes after each line.
    bool alpha = false;
    bool fields = false;
    bool timecode = true;
    int pause_at = -1;  // The picture that comes after a pause.
    int pause_ms = 0;
    bool offline = false;  // The source leaves the network in the pause.
    int resize_at = -1;  // From this picture on, the size is 96 x 54 at 25 fps.
    int pictures = INT_MAX;
};

std::vector<Script> scripts() {
    std::vector<Script> all;
    const auto add = [&](const char* name) -> Script& {
        all.push_back({});
        all.back().name = name;
        return all.back();
    };
    add("STUDIO-PC (Bars)").pad = 48;
    Script& hd = add("STUDIO-PC (HD)");
    hd.width = 1920, hd.height = 1080, hd.fps_num = 60000, hd.fps_den = 1001;
    add("STUDIO-PC (Silent)").channels = 0;
    Script& late = add("STUDIO-PC (Late audio)");
    late.audio_from = 60, late.channels = 6;
    Script& alpha = add("STUDIO-PC (Alpha)");
    alpha.alpha = true, alpha.timecode = false;
    Script& fields = add("STUDIO-PC (Fields)");
    fields.fields = true, fields.fps_num = 25;
    Script& resize = add("EDIT-MAC (Resize)");
    resize.resize_at = 25;
    Script& loss = add("EDIT-MAC (Loss)");
    loss.pause_at = 25, loss.pause_ms = 1000, loss.offline = true;
    Script& other = add("EDIT-MAC (Loss and resize)");
    other.pause_at = other.resize_at = 25, other.pause_ms = 1000, other.offline = true;
    Script& stall = add("EDIT-MAC (Stall)");
    stall.pause_at = 25, stall.pause_ms = 3000;
    Script& huge = add("EDIT-MAC (Too large)");
    huge.width = 20000;
    add("EDIT-MAC (Refused)");
    add("M\xC3\x9CNCHEN (Kamera \"A\" \\ 1)");
    return all;
}

class FakeReceiver : public Receiver {
  public:
    explicit FakeReceiver(Script script) : s_(std::move(script)), due_(Clock::now()) {}

    Capture capture(VideoFrame& video, AudioFrame& audio, int timeout_ms) override {
        const auto end = Clock::now() + std::chrono::milliseconds(timeout_ms);
        if (events_.empty()) {
            if (next_ >= s_.pictures || due_ > end) {
                std::this_thread::sleep_until(end);
                return Capture::none;
            }
            std::this_thread::sleep_until(due_);
            make_picture();
        }
        const Event event = events_.front();
        events_.pop_front();
        if (event.kind == Capture::audio) audio = audio_;
        if (event.kind == Capture::video) video = event.video;
        return event.kind;
    }

    bool connected() override { return !(paused_ && s_.offline && Clock::now() < due_); }

  private:
    struct Event {
        Capture kind;
        VideoFrame video;
    };

    void make_picture() {
        const int n = next_++;
        if (n == s_.resize_at) {
            s_.width = 96, s_.height = 54, s_.fps_num = 25;
        }
        if (s_.channels && n >= s_.audio_from) make_audio();

        VideoFrame v;
        v.width = s_.width;
        v.height = s_.height;
        v.stride = s_.width * 4 + s_.pad;
        v.fps_num = s_.fps_num;
        v.fps_den = s_.fps_den;
        v.alpha = s_.alpha;
        const int64_t period = int64_t{10000000} * s_.fps_den / s_.fps_num;
        // From 10:00:00:00.
        v.timecode = s_.timecode ? 360000000000 + n * period : INT64_MAX;
        const size_t row = static_cast<size_t>(v.stride);
        pixels_.resize(row * static_cast<size_t>(s_.height));
        for (int y = 0; y < s_.height; ++y) {
            uint8_t* line = pixels_.data() + static_cast<size_t>(y) * row;
            for (int x = 0; x < s_.width; ++x) {
                const uint8_t pixel[4] = {static_cast<uint8_t>(n), static_cast<uint8_t>(y),
                                          static_cast<uint8_t>(x + n), static_cast<uint8_t>(x + y)};
                std::memcpy(line + x * 4, pixel, 4);
            }
            std::memset(line + s_.width * 4, 0xEE, static_cast<size_t>(s_.pad));
        }
        v.data = pixels_.data();
        if (s_.fields) {
            v.height /= 2;
            v.stride *= 2;
            v.scan = Scan::field0;
            events_.push_back({Capture::video, v});
            v.data += row;
            v.scan = Scan::field1;
        }
        events_.push_back({Capture::video, v});

        due_ += std::chrono::nanoseconds(period * 100);
        paused_ = next_ == s_.pause_at;
        if (paused_) due_ += std::chrono::milliseconds(s_.pause_ms);
    }

    // Channel c of sample i is (i % 1000 + 1000 c) / 32768 of full scale.
    void make_audio() {
        audio_time_ += 48000.0 * s_.fps_den / s_.fps_num;
        const int count = static_cast<int>(static_cast<int64_t>(audio_time_ + 1e-6) - samples_done_);
        planes_.resize(static_cast<size_t>(count) * static_cast<size_t>(s_.channels));
        for (int c = 0; c < s_.channels; ++c) {
            for (int i = 0; i < count; ++i) {
                const int64_t value = (samples_done_ + i) % 1000 + 1000 * c;
                planes_[static_cast<size_t>(c) * static_cast<size_t>(count) + static_cast<size_t>(i)] =
                    static_cast<float>(static_cast<double>(value) / 32768 * 10);
            }
        }
        samples_done_ += count;
        audio_ = {s_.channels, 48000, count, count * 4, reinterpret_cast<const uint8_t*>(planes_.data())};
        events_.push_back({Capture::audio, {}});
    }

    Script s_;
    Clock::time_point due_;
    int next_ = 0;
    bool paused_ = false;
    double audio_time_ = 0;
    int64_t samples_done_ = 0;
    std::vector<uint8_t> pixels_;
    std::vector<float> planes_;
    AudioFrame audio_;
    std::deque<Event> events_;
};

class FakeRuntime : public Runtime {
  public:
    std::string name() const override { return "fake runtime, for tests only"; }

    std::vector<Source> sources() override {
        std::vector<Source> out;
        for (const Script& s : scripts()) out.push_back({s.name, "192.0.2.1:5961"});
        out[0].url.clear();
        return out;
    }

    std::unique_ptr<Receiver> open(const std::string& source, bool) override {
        // Like NDI, a name that is not on the network opens and then waits.
        Script script;
        script.pictures = 0;
        for (const Script& s : scripts()) {
            if (s.name == source) script = s;
        }
        if (source == "EDIT-MAC (Refused)") return nullptr;
        return std::make_unique<FakeReceiver>(script);
    }
};

}  // namespace

std::unique_ptr<Runtime> make_runtime(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--no-runtime") return nullptr;
    }
    return std::make_unique<FakeRuntime>();
}
