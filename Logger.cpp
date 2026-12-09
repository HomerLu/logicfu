#include <windows.h>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <type_traits>
#include "Logger.h"

namespace
{

// stdout and stderr are process-wide, so one lock serializes every Logger instance.
std::mutex s_outputMutex;

// A single fwrite per line keeps it intact even if something else writes to the stream.
void WriteLine(FILE* Stream, std::string Line)
{
    Line += '\n';
    fwrite(Line.data(), 1, Line.size(), Stream);
    fflush(Stream);
}

std::string WideToUtf8(_In_z_ const wchar_t* Text)
{
    int size = WideCharToMultiByte(CP_UTF8, 0, Text, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 1)
    {
        return std::string();
    }

    std::string utf8(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, Text, -1, &utf8[0], size, nullptr, nullptr);
    utf8.resize(static_cast<size_t>(size) - 1);
    return utf8;
}

void AppendEscaped(std::string& Out, const std::string& Text)
{
    Out += '"';
    for (unsigned char c : Text)
    {
        switch (c)
        {
        case '"':  Out += "\\\""; break;
        case '\\': Out += "\\\\"; break;
        case '\b': Out += "\\b";  break;
        case '\f': Out += "\\f";  break;
        case '\n': Out += "\\n";  break;
        case '\r': Out += "\\r";  break;
        case '\t': Out += "\\t";  break;
        default:
            if (c < 0x20)
            {
                char escaped[8];
                snprintf(escaped, sizeof(escaped), "\\u%04X", static_cast<unsigned int>(c));
                Out += escaped;
            }
            else
            {
                Out += static_cast<char>(c);
            }
        }
    }
    Out += '"';
}

void AppendValue(std::string& Out, const JsonValue& Value)
{
    std::visit([&Out](const auto& v)
    {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, std::string>)
        {
            AppendEscaped(Out, v);
        }
        else if constexpr (std::is_same_v<T, const wchar_t*>)
        {
            if (v)
            {
                AppendEscaped(Out, WideToUtf8(v));
            }
            else
            {
                Out += "null";
            }
        }
        else if constexpr (std::is_same_v<T, bool>)
        {
            Out += v ? "true" : "false";
        }
        else if constexpr (std::is_integral_v<T>)
        {
            Out += std::to_string(v);
        }
        else if constexpr (std::is_same_v<T, double>)
        {
            if (std::isfinite(v))
            {
                char number[32];
                auto result = std::to_chars(number, number + sizeof(number), v);
                Out.append(number, result.ptr);
            }
            else
            {
                Out += "null";
            }
        }
        else
        {
            Out += "null";
        }
    }, Value);
}

void AppendPlainValue(std::string& Out, const JsonValue& Value)
{
    std::visit([&Out](const auto& v)
    {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, std::string>)
        {
            Out += v;
        }
        else if constexpr (std::is_same_v<T, const wchar_t*>)
        {
            Out += v ? WideToUtf8(v) : std::string("null");
        }
        else if constexpr (std::is_same_v<T, bool>)
        {
            Out += v ? "true" : "false";
        }
        else if constexpr (std::is_integral_v<T>)
        {
            Out += std::to_string(v);
        }
        else if constexpr (std::is_same_v<T, double>)
        {
            char number[32];
            auto result = std::to_chars(number, number + sizeof(number), v);
            Out.append(number, result.ptr);
        }
        else
        {
            Out += "null";
        }
    }, Value);
}

const std::string* FindString(const JsonObject& Object, const char* Key)
{
    for (const auto& member : Object)
    {
        if (member.first == Key)
        {
            return std::get_if<std::string>(&member.second);
        }
    }
    return nullptr;
}

}

std::string ToJsonLine(_In_ const JsonObject& Object)
{
    std::string line = "{";
    bool first = true;
    for (const auto& member : Object)
    {
        if (!first)
        {
            line += ',';
        }
        first = false;

        AppendEscaped(line, member.first);
        line += ':';
        AppendValue(line, member.second);
    }
    line += '}';
    return line;
}

std::string ToNormalLine(_In_ const JsonObject& Object)
{
    const std::string* event = FindString(Object, "event");

    std::string line;
    if (event)
    {
        line += *event;
        line += ':';
    }

    bool first = true;
    for (const auto& member : Object)
    {
        if (member.first == "level" || member.first == "event")
        {
            continue;
        }

        if (!first)
        {
            line += ", ";
        }
        else if (event)
        {
            line += ' ';
        }
        first = false;

        line += member.first;
        line += '=';
        AppendPlainValue(line, member.second);
    }

    return line;
}

std::string Hex(uint32_t Value, int Digits)
{
    char text[16];
    snprintf(text, sizeof(text), "0x%0*X", Digits, Value);
    return text;
}

std::string HexBytes(_In_reads_(Length) const char* Buffer, uint32_t Length)
{
    std::string text;
    char byteText[4];
    for (uint32_t i = 0; i < Length; i++)
    {
        snprintf(byteText, sizeof(byteText), "%02X", static_cast<unsigned int>(static_cast<unsigned char>(Buffer[i])));
        text += byteText;
    }
    return text;
}

std::string VerString(uint32_t x, uint32_t y, uint32_t z)
{
    char text[32];
    snprintf(text, sizeof(text), "%u.%u.%u", x, y, z);
    return text;
}

Logger logger(false);

void Logger::Write(bool IsError, const char* Event, JsonObject&& Fields) const
{
    const long long elapsedMsec = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - m_StartTime).count();

    JsonObject json;
    json.emplace_back("level", std::string(IsError ? "error" : "info"));
    json.emplace_back("event", std::string(Event));
    for (auto& field : Fields)
    {
        json.push_back(std::move(field));
    }

    // Read the flag once so one call can't be half JSON and half plain text.
    const bool jsonOutput = m_JsonOutput.load();

    char prefix[32];
    snprintf(prefix, sizeof(prefix), "[%06lld] ", elapsedMsec);
    std::string normalLine = prefix + ToNormalLine(json);
    std::string jsonLine;
    if (jsonOutput)
    {
        json.insert(json.begin(), std::make_pair(std::string("time_msec"), JsonValue(elapsedMsec)));
        jsonLine = ToJsonLine(json);
    }

    std::lock_guard<std::mutex> lock(s_outputMutex);
    if (jsonOutput)
    {
        WriteLine(stdout, std::move(jsonLine));
        if (IsError)
        {
            WriteLine(stderr, std::move(normalLine));
        }
    }
    else
    {
        WriteLine(IsError ? stderr : stdout, std::move(normalLine));
    }
}

void Logger::Error(_In_z_ const char* Event, JsonObject Fields) const
{
    Write(true, Event, std::move(Fields));
}

void Logger::Info(_In_z_ const char* Event, JsonObject Fields) const
{
    Write(false, Event, std::move(Fields));
}
