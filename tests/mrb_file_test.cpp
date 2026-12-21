// Tests for mrb_file.cpp. Included at the end of mrb_file.cpp when
// MUSICREADER_TESTS is defined, so the tests can call the file-local helpers.

#pragma warning(push, 0)
#include "doctest.h"
#pragma warning(pop)

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace {

// A private directory for one test, removed when the test ends.
class temp_directory {
public:
    temp_directory()
    {
        std::error_code error;
        std::filesystem::path base = std::filesystem::temp_directory_path(error);
        if (error)
            return;

        for (int i = 0; i < 1000; ++i) {
            std::filesystem::path candidate =
                base / ("musicreader_test_" + std::to_string(GetCurrentProcessId()) + "_" + std::to_string(i));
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

    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

void write_file(const std::filesystem::path& path)
{
    std::ofstream(path).close();
}

} // namespace


TEST_CASE("is_pdf accepts a regular file with the pdf extension")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    write_file(directory.path() / "one.pdf");
    write_file(directory.path() / "two.PDF");
    write_file(directory.path() / "three.Pdf");

    CHECK(is_pdf(directory.path() / "one.pdf"));
    CHECK(is_pdf(directory.path() / "two.PDF"));
    CHECK(is_pdf(directory.path() / "three.Pdf"));
}


TEST_CASE("parse_on_off sets the result for on and off")
{
    bool result = false;
    CHECK(parse_on_off("on", result));
    CHECK(result);

    CHECK(parse_on_off("off", result));
    CHECK_FALSE(result);
}


TEST_CASE("parse_on_off rejects anything else and leaves the result unchanged")
{
    for (std::string value : {"", "On", "OFF", "true", "1", " on", "on ", "onn"}) {
        bool result = true;
        CHECK_FALSE(parse_on_off(value, result));
        CHECK(result);

        result = false;
        CHECK_FALSE(parse_on_off(value, result));
        CHECK_FALSE(result);
    }
}


TEST_CASE("is_pdf rejects directories, other extensions and missing paths")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    std::filesystem::create_directory(directory.path() / "dir.pdf");
    write_file(directory.path() / "one.txt");
    write_file(directory.path() / "one");

    CHECK_FALSE(is_pdf(directory.path() / "dir.pdf"));
    CHECK_FALSE(is_pdf(directory.path() / "one.txt"));
    CHECK_FALSE(is_pdf(directory.path() / "one"));
    CHECK_FALSE(is_pdf(directory.path() / "missing.pdf"));
}
