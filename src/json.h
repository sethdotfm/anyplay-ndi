// The little JSON that the control pipe needs: parse one line, and quote one string.
#pragma once

#include <map>
#include <optional>
#include <string>

struct Json {
    enum class Kind { null, boolean, number, string, array, object };
    Kind kind = Kind::null;
    bool boolean = false;
    double number = 0;
    std::string string;
    std::map<std::string, Json> object;  // The items of an array are checked and not kept.

    // The string member `key`, or "" when there is none.
    std::string text(const std::string& key) const;
    // The member `key`, or null.
    const Json* get(const std::string& key) const;
};

std::optional<Json> parse_json(const std::string& text);

// `s` in quotes. Bytes that are not valid UTF-8 become U+FFFD, so the line is always valid JSON.
std::string quote(const std::string& s);
