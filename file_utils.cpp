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
