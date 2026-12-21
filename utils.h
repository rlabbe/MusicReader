#pragma once

#include <windows.h>
#include <filesystem>
#include <format>
#include <string>


inline std::string wide_to_utf8(const std::wstring& wstr)
{
    if (wstr.empty())
        return {};

    const int size_needed =
        WideCharToMultiByte(CP_UTF8, 0, wstr.data(), static_cast<int>(wstr.size()), nullptr, 0, nullptr, nullptr);
    if (size_needed <= 0)
        return {};

    std::string str(size_needed, 0);
    WideCharToMultiByte(CP_UTF8, 0, wstr.data(), static_cast<int>(wstr.size()), str.data(), size_needed, nullptr,
                        nullptr);
    return str;
}


inline std::filesystem::path path_from_utf8(const std::string& str)
{
    return std::filesystem::path(std::u8string(str.begin(), str.end()));
}


// Converts a path to UTF-8 text with '/' separators, so every path the app
// logs, shows or saves looks the same as the ones Qt gives it.
inline std::string path_to_utf8(const std::filesystem::path& path)
{
    return wide_to_utf8(path.generic_wstring());
}


// Lowercases the ASCII letters in text and leaves every other byte as it is, so
// UTF-8 text is never damaged.
inline std::string to_lower(std::string text)
{
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    }
    return text;
}


// Formats a byte count with the largest unit that keeps the value below 1024.
inline std::string format_byte_size(size_t bytes, int decimals = 0)
{
    static const char* units[] = {"B", "KB", "MB", "GB", "TB"};

    double size = static_cast<double>(bytes);
    int unit_index = 0;
    while (size >= 1024.0 && unit_index < 4) {
        size /= 1024.0;
        ++unit_index;
    }

    return std::format("{:.{}f} {}", size, decimals, units[unit_index]);
}
