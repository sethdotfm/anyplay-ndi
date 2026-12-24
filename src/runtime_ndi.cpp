// The only file that uses the NDI SDK. It is not yet built against a real SDK.
//
// The runtime library is loaded at run time, so the helper starts without it and can say so.

#include "runtime.h"

#include <chrono>
#include <cstdlib>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "Processing.NDI.Lib.h"

#include "output.h"

namespace {

using Api = NDIlib_v6;
using LoadApi = const Api* (*)();
using Clock = std::chrono::steady_clock;

const Api* load_api() {
    const char* env = std::getenv(NDILIB_REDIST_FOLDER);
    const std::string dir = env ? env : "";
#ifdef _WIN32
    // A bare name searches the system and program folders only, never the current folder.
    const HMODULE library =
        dir.empty() ? LoadLibraryExA(NDILIB_LIBRARY_NAME, nullptr, LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)
                    : LoadLibraryExA((dir + "\\" + NDILIB_LIBRARY_NAME).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!library) {
        log_line("The NDI runtime did not load: Windows error " + std::to_string(GetLastError()));
        return nullptr;
    }
    const auto load = reinterpret_cast<LoadApi>(reinterpret_cast<void*>(GetProcAddress(library, "NDIlib_v6_load")));
#else
    const std::string path = (dir.empty() ? "/usr/local/lib" : dir) + "/" + NDILIB_LIBRARY_NAME;
    void* library = dlopen(path.c_str(), RTLD_LOCAL | RTLD_LAZY);
    if (!library) {
        const char* why = dlerror();
        log_line(std::string("The NDI runtime did not load: ") + (why ? why : path.c_str()));
        return nullptr;
    }
    const auto load = reinterpret_cast<LoadApi>(dlsym(library, "NDIlib_v6_load"));
#endif
    if (!load) log_line("The NDI runtime is older than version 6.");
    return load ? load() : nullptr;
}

Scan scan_of(NDIlib_frame_format_type_e type) {
    switch (type) {
        case NDIlib_frame_format_type_interleaved: return Scan::interleaved;
        case NDIlib_frame_format_type_field_0: return Scan::field0;
        case NDIlib_frame_format_type_field_1: return Scan::field1;
        default: return Scan::progressive;
    }
}

class NdiReceiver : public Receiver {
  public:
    NdiReceiver(const Api* api, NDIlib_recv_instance_t instance) : api_(api), instance_(instance) {}
    ~NdiReceiver() override {
        release();
        api_->recv_destroy(instance_);
    }

    Capture capture(VideoFrame& video, AudioFrame& audio, int timeout_ms) override {
        release();
        const auto type = api_->recv_capture_v3(instance_, &video_, &audio_, nullptr, static_cast<uint32_t>(timeout_ms));
        if (type == NDIlib_frame_type_video) {
            held_ = Capture::video;
            // The receiver was asked for BGRA or BGRX and gives nothing else.
            video.width = video_.xres;
            video.height = video_.yres;
            video.stride = video_.line_stride_in_bytes ? video_.line_stride_in_bytes : video_.xres * 4;
            video.fps_num = video_.frame_rate_N;
            video.fps_den = video_.frame_rate_D;
            video.scan = scan_of(video_.frame_format_type);
            video.alpha = video_.FourCC == NDIlib_FourCC_video_type_BGRA;
            video.timecode = video_.timecode;
            video.data = video_.p_data;
        } else if (type == NDIlib_frame_type_audio) {
            held_ = Capture::audio;
            audio.channels = audio_.no_channels;
            audio.sample_rate = audio_.sample_rate;
            audio.samples = audio_.no_samples;
            audio.stride = audio_.channel_stride_in_bytes;
            audio.data = audio_.FourCC == NDIlib_FourCC_audio_type_FLTP ? audio_.p_data : nullptr;
        }
        return held_;
    }

    bool connected() override { return api_->recv_get_no_connections(instance_) > 0; }

  private:
    void release() {
        if (held_ == Capture::video) api_->recv_free_video_v2(instance_, &video_);
        if (held_ == Capture::audio) api_->recv_free_audio_v3(instance_, &audio_);
        held_ = Capture::none;
    }

    const Api* api_;
    NDIlib_recv_instance_t instance_;
    NDIlib_video_frame_v2_t video_;
    NDIlib_audio_frame_v3_t audio_;
    Capture held_ = Capture::none;
};

class NdiRuntime : public Runtime {
  public:
    explicit NdiRuntime(const Api* api) : api_(api) {}
    ~NdiRuntime() override {
        if (finder_) api_->find_destroy(finder_);
        api_->destroy();
    }

    std::string name() const override {
        const char* version = api_->version();
        return version ? version : "NDI";
    }

    std::vector<Source> sources() override {
        if (!finder_) {
            NDIlib_find_create_t create;
            create.show_local_sources = true;
            finder_ = api_->find_create_v2(&create);
            if (!finder_) return {};
            // Each wait ends at the first change, so wait on until the time is over.
            const auto end = Clock::now() + std::chrono::milliseconds(1500);
            for (;;) {
                const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - Clock::now()).count();
                if (left <= 0) break;
                api_->find_wait_for_sources(finder_, static_cast<uint32_t>(left));
            }
        }
        uint32_t count = 0;
        const NDIlib_source_t* found = api_->find_get_current_sources(finder_, &count);
        std::vector<Source> out;
        for (uint32_t i = 0; found && i < count; ++i) {
            if (!found[i].p_ndi_name) continue;
            out.push_back({found[i].p_ndi_name, found[i].p_url_address ? found[i].p_url_address : ""});
        }
        return out;
    }

    std::unique_ptr<Receiver> open(const std::string& source, bool lowest_bandwidth) override {
        NDIlib_recv_create_v3_t create;
        create.source_to_connect_to.p_ndi_name = source.c_str();
        create.color_format = NDIlib_recv_color_format_BGRX_BGRA;
        create.bandwidth = lowest_bandwidth ? NDIlib_recv_bandwidth_lowest : NDIlib_recv_bandwidth_highest;
        // Without this the SDK removes the interlace, and AnyPlay would report a wrong scan.
        create.allow_video_fields = true;
        create.p_ndi_recv_name = "AnyPlay";
        const NDIlib_recv_instance_t instance = api_->recv_create_v3(&create);
        return instance ? std::make_unique<NdiReceiver>(api_, instance) : nullptr;
    }

  private:
    const Api* api_;
    NDIlib_find_instance_t finder_ = nullptr;
};

}  // namespace

std::unique_ptr<Runtime> make_runtime(int, char**) {
    const Api* api = load_api();
    if (!api) return nullptr;
    if (!api->initialize()) {
        log_line("The NDI runtime does not support this computer.");
        return nullptr;
    }
    return std::make_unique<NdiRuntime>(api);
}
