// Unit tests of the parts that need no process: JSON, sample conversion, audio queue, ring.

#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "json.h"
#include "ring.h"

namespace {

int g_failed = 0;

#define CHECK(x)                                                    \
    do {                                                            \
        if (!(x)) {                                                 \
            std::printf("%s:%d: %s\n", __FILE__, __LINE__, #x);     \
            ++g_failed;                                             \
        }                                                           \
    } while (0)

void json_reads_any_valid_layout() {
    const auto m = parse_json(" { \"name\" : \"A \\\"type\\\":\\\"bye\\\" \\u00dc \\ud83d\\ude00\", \"type\":\"open_source\","
                              "\"new\":[1,{\"a\":null},-2.5e3],\"version\":{\"major\":1} }\r");
    CHECK(m.has_value());
    if (!m) return;
    CHECK(m->text("type") == "open_source");
    CHECK(m->text("name") == "A \"type\":\"bye\" \xC3\x9C \xF0\x9F\x98\x80");
    CHECK(m->get("version")->get("major")->number == 1);
    CHECK(m->text("version").empty() && m->text("none").empty());
}

void json_refuses_bad_text() {
    for (const char* bad : {"", "{", "{\"a\"}", "{\"a\":1,}", "[1 2]", "\"\\ud800\"", "\"\\x\"", "{} {}", "tru", "\"a\nb\"", "1-2"}) {
        CHECK(!parse_json(bad));
    }
    CHECK(!parse_json(std::string(100000, '[')));
    CHECK(!parse_json(std::string("{}\0", 3)));
}

void quote_always_gives_valid_json() {
    CHECK(quote("a\"b\\c\n\x01") == "\"a\\\"b\\\\c\\u000a\\u0001\"");
    CHECK(quote("\xC3\x9C") == "\"\xC3\x9C\"");
    // A cut sequence, a surrogate, an overlong form.
    CHECK(quote("\xC3") == "\"\xEF\xBF\xBD\"");
    CHECK(quote("\xED\xA0\x80") == "\"\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD\"");
    CHECK(quote("\xC0\xAF") == "\"\xEF\xBF\xBD\xEF\xBF\xBD\"");
}

void samples_have_20_db_of_headroom_and_clip() {
    CHECK(to_s32(0.0f) == 0);
    CHECK(std::abs(to_s32(1.0f) - 214748365) <= 1);
    CHECK(to_s32(10.0f) == INT32_MAX && to_s32(1e30f) == INT32_MAX);
    CHECK(to_s32(-10.0f) == INT32_MIN && to_s32(-INFINITY) == INT32_MIN);
    CHECK(to_s32(NAN) == 0);
}

void audio_queue_interleaves_and_is_bounded() {
    const float planes[] = {1, 2, 3, 99, -1, -2, -3, 99};
    AudioFrame f;
    f.channels = 2;
    f.sample_rate = 8;
    f.samples = 3;
    f.stride = 16;
    f.data = reinterpret_cast<const uint8_t*>(planes);
    AudioQueue q;
    q.push(f);
    int32_t out[32];
    CHECK(q.take(out, 2) == 2);
    CHECK(out[0] == to_s32(1) && out[1] == to_s32(-1) && out[2] == to_s32(2) && out[3] == to_s32(-2));
    CHECK(!q.take_gap());
    // One sample waits. Three more blocks pass one second (8 samples) and drop the oldest.
    for (int i = 0; i < 3; ++i) q.push(f);
    CHECK(q.take_gap() && !q.take_gap());
    CHECK(q.take(out, 16) == 8);
    CHECK(out[0] == to_s32(2) && out[14] == to_s32(3));
    q.push(f);
    q.keep_newest(1);
    CHECK(q.take(out, 16) == 1 && out[0] == to_s32(3) && out[1] == to_s32(-3));
    q.push(f);
    f.channels = 1;
    q.push(f);
    CHECK(q.channels() == 1 && q.take(out, 16) == 3);
}

void ring_counts_overwritten_slots() {
    std::string error;
    const auto ring = Ring::create(3, 2, 0, 0, error);
    CHECK(ring != nullptr);
    if (!ring) return;
    const uint8_t picture[24] = {1};
    AudioQueue none;
    for (uint32_t i = 0; i < kSlots; ++i) ring->write(picture, 12, none, {});
    CHECK(ring->dropped() == 0);
    ring->write(picture, 12, none, {});
    CHECK(ring->dropped() == 1);
    // A reader that took all of them.
    const uint64_t read = kSlots + 1;
    std::memcpy(ring->memory().data() + 32, &read, 8);
    for (uint32_t i = 0; i < kSlots; ++i) ring->write(picture, 12, none, {});
    CHECK(ring->dropped() == 1);
}

void audio_room_survives_odd_rates() {
    CHECK(Ring::audio_room(0, 25, 1) == 0);
    CHECK(Ring::audio_room(48000, 60000, 1001) == 4096);
    CHECK(Ring::audio_room(48000, 0, 0) == 4096);
    CHECK(Ring::audio_room(48000, 1, 1000000) == 96000);
}

}  // namespace

int main() {
    json_reads_any_valid_layout();
    json_refuses_bad_text();
    quote_always_gives_valid_json();
    samples_have_20_db_of_headroom_and_clip();
    audio_queue_interleaves_and_is_bounded();
    ring_counts_overwritten_slots();
    audio_room_survives_odd_rates();
    std::printf(g_failed ? "%d checks failed\n" : "all passed\n", g_failed);
    return g_failed ? 1 : 0;
}
