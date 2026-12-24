// The event side of the control pipe (stdout) and the log (stderr).
#pragma once

#include <string>

constexpr size_t kMaxLine = 64 * 1024;

void prepare_pipes();

// Writes one line. A write to a closed pipe ends the helper, so it never outlives AnyPlay.
void emit(const std::string& line);

// `code` is one of the error codes in docs/PROTOCOL.md. `reason` is plain words for the operator.
void emit_error(const char* code, const std::string& reason);

void log_line(const std::string& text);
