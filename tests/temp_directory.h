#pragma once

// A private directory for one test, removed with everything in it when the
// test ends. path() is empty when the directory could not be created.

#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <system_error>

class temp_directory {
public:
    temp_directory()
    {
        std::error_code error;
        auto base = std::filesystem::temp_directory_path(error);
        if (error)
            return;

        std::random_device random;
        for (int i = 0; i < 100; ++i) {
            auto candidate = base / ("musicreader_test_" + std::to_string(random()));
            if (std::filesystem::create_directory(candidate, error)) {
                path_ = candidate;
                return;
            }
            if (error)
                return;
        }
    }

    ~temp_directory()
    {
        if (!path_.empty()) {
            std::error_code error;
            std::filesystem::remove_all(path_, error);
        }
    }

    temp_directory(const temp_directory&) = delete;
    temp_directory& operator=(const temp_directory&) = delete;

    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};


// Creates a file at path that holds text.
inline void write_file(const std::filesystem::path& path, const std::string& text = {})
{
    std::ofstream(path, std::ios::binary) << text;
}
