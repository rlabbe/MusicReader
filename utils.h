#pragma once

#include <windows.h>
#include <filesystem>
#include <format>
#include <string>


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
