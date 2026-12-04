#pragma once

#include <windows.h>
#include <filesystem>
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


inline std::string path_to_utf8(const std::filesystem::path& path)
{
    return wide_to_utf8(path.wstring());
}
