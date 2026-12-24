#include "output.h"

#include <cstdio>
#include <cstdlib>
#include <mutex>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <csignal>
#endif

#include "json.h"
#include "shm.h"

namespace {
std::mutex g_out;
}

void prepare_pipes() {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#else
    // A closed pipe must come back as an error, so that the shared memory is removed.
    std::signal(SIGPIPE, SIG_IGN);
#endif
}

void emit(const std::string& line) {
    std::lock_guard<std::mutex> lock(g_out);
    const std::string out = line + "\n";
    if (std::fwrite(out.data(), 1, out.size(), stdout) != out.size() || std::fflush(stdout) != 0) {
        SharedMemory::remove_all();
        // No destructors: this can be the capture thread, which the main thread would join.
        std::_Exit(1);
    }
}

void emit_error(const char* code, const std::string& reason) {
    log_line(reason);
    emit(std::string("{\"type\":\"error\",\"code\":\"") + code + "\",\"reason\":" + quote(reason) + "}");
}

void log_line(const std::string& text) {
    std::fprintf(stderr, "anyplay-ndi: %s\n", text.c_str());
}
