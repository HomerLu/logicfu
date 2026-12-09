#pragma once

#include <sal.h>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <variant>
#include <vector>

// Every builtin integer type is listed so callers can pass values without casting; small types (UINT8, UINT16) promote to int.
// A bit-field cannot bind to the variant's reference constructor, so read it by value with unary + (e.g. {"bank", +x.bank}).
// std::string is UTF-8; const wchar_t* is non-owning, converted to UTF-8 when printed, and a null pointer prints as null.
using JsonValue = std::variant<std::string,
                               const wchar_t*,
                               int, unsigned int,
                               long, unsigned long,
                               long long, unsigned long long,
                               double, bool, std::nullptr_t>;
using JsonObject = std::vector<std::pair<std::string, JsonValue>>;

// "0x" followed by uppercase hex, zero-padded to at least Digits digits.
std::string Hex(uint32_t Value, int Digits = 0);

// Uppercase hex of each byte with no separators.
std::string HexBytes(_In_reads_(Length) const char* Buffer, uint32_t Length);

// Formats a version as "x.y.z".
std::string VerString(uint32_t x, uint32_t y, uint32_t z);

// Writes events either as plain text or, with JsonOutput, as JSON Lines on stdout.
// Thread-safe: each log line is written whole, and lines from different threads never interleave.
// Every line carries the msec elapsed since the Logger was created: "time_msec" first in JSON, a "[tttttt] " prefix otherwise.
class Logger
{
public:
    explicit Logger(bool JsonOutput) : m_JsonOutput(JsonOutput), m_StartTime(std::chrono::steady_clock::now()) {}

    void SetJsonOutput(bool JsonOutput) { m_JsonOutput.store(JsonOutput); }
    bool JsonOutput() const { return m_JsonOutput.load(); }

    // Always printed to stderr; with JsonOutput also emitted as a JSON line on stdout.
    void Error(_In_z_ const char* Event, JsonObject Fields = {}) const;

    // Printed to stdout; with JsonOutput emitted as a JSON line instead.
    void Info(_In_z_ const char* Event, JsonObject Fields = {}) const;

private:
    void Write(bool IsError, const char* Event, JsonObject&& Fields) const;

    std::atomic<bool> m_JsonOutput;
    const std::chrono::steady_clock::time_point m_StartTime;
};

// Process-wide logger; plain text until SetJsonOutput(true) is called after the command line is parsed.
extern Logger logger;
