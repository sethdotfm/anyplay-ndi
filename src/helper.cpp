#include "helper.h"

#include <cstdio>
#include <string>

#include "json.h"
#include "output.h"
#include "session.h"
#include "shm.h"

namespace {

constexpr int kMajor = 1;
constexpr int kMinor = 1;

enum class Line { ok, too_long, end };

Line read_line(std::string& out) {
    out.clear();
    bool too_long = false;
    for (int c = std::getc(stdin); c != EOF; c = std::getc(stdin)) {
        if (c == '\n') return too_long ? Line::too_long : Line::ok;
        if (out.size() < kMaxLine) {
            out += static_cast<char>(c);
        } else {
            too_long = true;
        }
    }
    return Line::end;
}

std::string sources_json(const std::vector<Source>& sources) {
    std::string out = "{\"type\":\"sources\",\"sources\":[";
    bool first = true;
    for (const Source& s : sources) {
        std::string item = "{\"name\":" + quote(s.name);
        if (!s.url.empty()) item += ",\"url\":" + quote(s.url);
        item += "}";
        if (out.size() + item.size() + 8 > kMaxLine) {
            log_line("The source list is too long for one line. The rest is not listed.");
            break;
        }
        if (!first) out += ",";
        first = false;
        out += item;
    }
    return out + "]}";
}

}  // namespace

int run_helper(std::unique_ptr<Runtime> runtime) {
    prepare_pipes();
    SharedMemory::sweep_stale();
    emit("{\"type\":\"hello\",\"version\":{\"major\":" + std::to_string(kMajor) + ",\"minor\":" +
         std::to_string(kMinor) + "},\"helper\":" +
         quote("anyplay-ndi " HELPER_VERSION + (runtime ? " (" + runtime->name() + ")" : "")) +
         ",\"runtime\":" + (runtime ? "true" : "false") + "}");

    std::unique_ptr<Session> session;
    std::string line;
    for (;;) {
        const Line got = read_line(line);
        if (got == Line::end) break;
        if (got == Line::too_long) {
            emit_error("internal", "A command was longer than 64 KiB.");
            continue;
        }
        const auto message = parse_json(line);
        if (!message) {
            log_line("A command was not valid JSON.");
            continue;
        }
        const std::string type = message->text("type");
        if (type == "bye") break;
        if (type == "hello") {
            const Json* version = message->get("version");
            const Json* major = version ? version->get("major") : nullptr;
            if (!major || major->number != kMajor) {
                emit_error("internal", "AnyPlay and the NDI plugin use different protocol versions.");
                return 1;
            }
        } else if (type == "close") {
            session.reset();
            emit("{\"type\":\"status\",\"state\":\"idle\",\"dropped\":0}");
        } else if (type == "list_sources" || type == "open_source") {
            if (!runtime) {
                emit_error("no_driver", "The NDI runtime is not installed.");
            } else if (type == "list_sources") {
                emit(sources_json(runtime->sources()));
            } else {
                session.reset();
                const std::string name = message->text("name");
                const bool lowest = message->text("bandwidth") == "lowest";
                auto receiver = name.empty() ? nullptr : runtime->open(name, lowest);
                if (receiver) {
                    session = std::make_unique<Session>(std::move(receiver), lowest);
                } else {
                    emit_error("no_device", "The NDI source did not open.");
                }
            }
        }
        // Any other type is from a newer minor version.
    }
    return 0;
}
