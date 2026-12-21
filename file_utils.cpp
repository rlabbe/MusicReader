#include "file_utils.h"
#include "utils.h"


bool has_extension(const std::filesystem::path& path, std::string_view extension)
{
    if (extension.starts_with('.'))
        extension.remove_prefix(1);

    // extension() includes the dot.
    auto actual = path.extension().u8string();
    if (actual.empty())
        return extension.empty();

    return to_lower(std::string(begin(actual) + 1, end(actual))) == to_lower(std::string(extension));
}


bool is_score(const std::filesystem::path& path)
{
    for (std::string_view extension : score_extensions) {
        if (has_extension(path, extension))
            return true;
    }
    return false;
}


bool file_exists(const std::filesystem::path& path) noexcept
{
    std::error_code error;
    return std::filesystem::exists(path, error);
}


std::filesystem::path canonical_path(const std::filesystem::path& path)
{
    if (path.empty())
        return path;

    // weakly_canonical accepts a path whose file does not exist; the part that
    // exists is resolved against the file system.
    std::error_code error;
    auto weakly_canonical_path = std::filesystem::weakly_canonical(path, error);
    return error ? path : weakly_canonical_path;
}


std::filesystem::path canonical_path(const std::string& utf8_path)
{
    return canonical_path(path_from_utf8(utf8_path));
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
