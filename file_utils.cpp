#include "file_utils.h"
#include "utils.h"

namespace fs = std::filesystem;


bool has_extension(const fs::path& path, std::string_view extension)
{
    if (extension.starts_with('.'))
        extension.remove_prefix(1);

    // extension() includes the dot.
    auto actual = path.extension().u8string();
    if (actual.empty())
        return extension.empty();

    return to_lower(std::string(begin(actual) + 1, end(actual))) == to_lower(std::string(extension));
}


bool is_score(const fs::path& path)
{
    for (std::string_view extension : score_extensions) {
        if (has_extension(path, extension))
            return true;
    }
    return false;
}


bool file_exists(const fs::path& path) noexcept
{
    std::error_code error;
    return fs::exists(path, error);
}


fs::path canonical_path(const fs::path& path)
{
    if (path.empty())
        return path;

    // weakly_canonical leaves a relative path relative when none of its
    // elements exist, so the path is made absolute first.
    std::error_code error;
    auto absolute_path = fs::absolute(path, error);
    if (error)
        return path;

    // weakly_canonical accepts a path whose file does not exist; the part that
    // exists is resolved against the file system.
    auto weakly_canonical_path = fs::weakly_canonical(absolute_path, error);
    return error ? path : weakly_canonical_path;
}


fs::path path_from_utf8(const std::string& text)
{
    return fs::path(std::u8string(text.begin(), text.end()));
}


std::string path_to_utf8(const fs::path& path)
{
    auto text = path.u8string();
    return std::string(text.begin(), text.end());
}


std::string trim(const std::string& text)
{
    size_t first = text.find_first_not_of(" \t\r");
    if (first == std::string::npos)
        return {};

    size_t last = text.find_last_not_of(" \t\r");
    return text.substr(first, last - first + 1);
}


#ifdef MUSICREADER_TESTS
#include "tests/file_utils_test.cpp"
#endif
