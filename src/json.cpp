#include "json.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

void append_utf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

class Parser {
  public:
    explicit Parser(const std::string& s) : s_(s) {}

    bool document(Json& out) {
        if (!value(out, 0)) return false;
        space();
        return at_ == s_.size();
    }

  private:
    static constexpr int kMaxDepth = 16;

    char peek() const { return at_ < s_.size() ? s_[at_] : '\0'; }
    void space() {
        while (at_ < s_.size() && std::strchr(" \t\r\n", s_[at_]) && s_[at_] != '\0') ++at_;
    }
    bool take(char c) {
        space();
        if (peek() != c || at_ >= s_.size()) return false;
        ++at_;
        return true;
    }
    bool word(const char* w) {
        const size_t n = std::strlen(w);
        if (s_.compare(at_, n, w) != 0) return false;
        at_ += n;
        return true;
    }

    bool value(Json& out, int depth) {
        if (depth > kMaxDepth) return false;
        space();
        switch (peek()) {
            case '{': return object(out, depth);
            case '[': return array(out, depth);
            case '"': out.kind = Json::Kind::string; return string(out.string);
            case 't': out.kind = Json::Kind::boolean; out.boolean = true; return word("true");
            case 'f': out.kind = Json::Kind::boolean; return word("false");
            case 'n': return word("null");
            default: return number(out);
        }
    }

    bool object(Json& out, int depth) {
        out.kind = Json::Kind::object;
        ++at_;
        if (take('}')) return true;
        do {
            space();
            std::string key;
            Json member;
            if (peek() != '"' || !string(key) || !take(':') || !value(member, depth + 1)) return false;
            out.object[key] = std::move(member);
        } while (take(','));
        return take('}');
    }

    bool array(Json& out, int depth) {
        out.kind = Json::Kind::array;
        ++at_;
        if (take(']')) return true;
        do {
            Json item;
            if (!value(item, depth + 1)) return false;
        } while (take(','));
        return take(']');
    }

    bool number(Json& out) {
        const size_t start = at_;
        while (at_ < s_.size() && std::strchr("+-.0123456789eE", s_[at_]) && s_[at_] != '\0') ++at_;
        if (at_ == start) return false;
        const std::string text = s_.substr(start, at_ - start);
        char* end = nullptr;
        out.kind = Json::Kind::number;
        out.number = std::strtod(text.c_str(), &end);
        return *end == '\0';
    }

    bool hex4(unsigned& out) {
        if (at_ + 4 > s_.size()) return false;
        out = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = s_[at_++];
            out <<= 4;
            if (c >= '0' && c <= '9') out |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') out |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out |= static_cast<unsigned>(c - 'A' + 10);
            else return false;
        }
        return true;
    }

    bool string(std::string& out) {
        ++at_;
        while (at_ < s_.size()) {
            const char c = s_[at_++];
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20) return false;
            if (c != '\\') {
                out += c;
                continue;
            }
            if (at_ >= s_.size()) return false;
            switch (s_[at_++]) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    unsigned cp = 0;
                    if (!hex4(cp)) return false;
                    if (cp >= 0xDC00 && cp < 0xE000) return false;
                    if (cp >= 0xD800 && cp < 0xDC00) {
                        unsigned low = 0;
                        if (!word("\\u") || !hex4(low) || low < 0xDC00 || low > 0xDFFF) return false;
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    }
                    append_utf8(out, cp);
                    break;
                }
                default: return false;
            }
        }
        return false;
    }

    const std::string& s_;
    size_t at_ = 0;
};

// The length of the valid UTF-8 sequence at `i`, or 0.
size_t utf8_length(const std::string& s, size_t i) {
    const auto byte = [&](size_t k) { return static_cast<unsigned char>(s[k]); };
    const unsigned char c = byte(i);
    if (c < 0x80) return 1;
    const size_t n = c >= 0xC2 && c <= 0xDF ? 2 : (c & 0xF0) == 0xE0 ? 3 : c >= 0xF0 && c <= 0xF4 ? 4 : 0;
    if (n == 0 || i + n > s.size()) return 0;
    for (size_t k = 1; k < n; ++k) {
        if ((byte(i + k) & 0xC0) != 0x80) return 0;
    }
    const unsigned char d = byte(i + 1);
    // Overlong forms, surrogates, and values over U+10FFFF.
    if ((c == 0xE0 && d < 0xA0) || (c == 0xED && d > 0x9F) || (c == 0xF0 && d < 0x90) ||
        (c == 0xF4 && d > 0x8F)) {
        return 0;
    }
    return n;
}

}  // namespace

const Json* Json::get(const std::string& key) const {
    const auto it = object.find(key);
    return it == object.end() ? nullptr : &it->second;
}

std::string Json::text(const std::string& key) const {
    const Json* v = get(key);
    return v && v->kind == Kind::string ? v->string : "";
}

std::optional<Json> parse_json(const std::string& text) {
    Json out;
    if (!Parser(text).document(out)) return std::nullopt;
    return out;
}

std::string quote(const std::string& s) {
    std::string out = "\"";
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        const size_t n = utf8_length(s, i);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += static_cast<char>(c);
        } else if (c < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(c));
            out += buf;
        } else if (n == 0) {
            out += "\xEF\xBF\xBD";
        } else {
            out.append(s, i, n);
        }
        i += n ? n : 1;
    }
    return out + "\"";
}
