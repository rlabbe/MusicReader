#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>


// Deletes the files in paths when the object goes out of scope.
struct TemporaryFiles {
    std::vector<std::filesystem::path> paths;

    ~TemporaryFiles()
    {
        std::error_code ignored;
        for (std::filesystem::path& path : paths)
            std::filesystem::remove(path, ignored);
    }
};


// True when path has extension, ignoring ASCII case. extension may include the
// leading dot.
bool has_extension(const std::filesystem::path& path, std::string_view extension);


// The extensions of the scores MuseScore converts to PDF.
inline constexpr std::string_view score_extensions[] = {".mscz", ".mscx", ".musicxml"};


// True when path has one of score_extensions, ignoring ASCII case.
bool is_score(const std::filesystem::path& path);


// returns true iff the file or directory exists.
bool file_exists(const std::filesystem::path& path) noexcept;


// Returns the absolute path to path, spelled as the file system stores it, so two
// spellings of one file compare equal with ==. Returns path unchanged when it
// cannot be resolved.
std::filesystem::path canonical_path(const std::filesystem::path& path);


// Converts UTF-8 text, such as a name read from a JSON or .mrb file, to a path.
std::filesystem::path path_from_utf8(const std::string& text);


// Converts a path to UTF-8 text with the platform's own separators. Use it for
// every path that is logged, saved to a file or passed to mupdf.
std::string path_to_utf8(const std::filesystem::path& path);


// Removes leading and trailing spaces, tabs and carriage returns.
std::string trim(const std::string& text);


// Returns the file name made of parts, in directory: join(directory, stem,
// "_2.pdf") is directory/stem_2.pdf.
template<typename... Parts> std::filesystem::path join(const std::filesystem::path& directory, const Parts&... parts)
{
    std::filesystem::path name;
    (name += ... += parts);
    return directory / name;
}
