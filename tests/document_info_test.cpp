// Tests for document_info.cpp. Included at the end of document_info.cpp when
// MUSICREADER_TESTS is defined.
//
// A .mrd file is stored next to its PDF, with the PDF's stem. These tests give
// PDFs whose names, and whose directories' names, are in many scripts, and
// check that each section is written to the .mrd file that path_for names and
// read back unchanged.

#pragma warning(push, 0)
#include "doctest.h"
#pragma warning(pop)

#include <filesystem>
#include <string>
#include <vector>

#include "temp_directory.h"
#include "unicode_names.h"

namespace fs = std::filesystem;


namespace {

// Creates the directory "<name> dir" in parent and returns the path of
// "<name>.pdf" in it. The PDF itself is not created: the .mrd functions do not
// read it.
fs::path named_pdf_path(const fs::path& parent, std::u8string_view name)
{
    auto directory = parent / fs::path(std::u8string(name) + u8" dir");
    fs::create_directory(directory);
    return directory / fs::path(std::u8string(name) + u8".pdf");
}


// The names of the files in directory.
std::vector<std::u8string> file_names(const fs::path& directory)
{
    std::vector<std::u8string> names;
    for (const auto& entry : fs::directory_iterator(directory))
        names.push_back(entry.path().filename().u8string());
    return names;
}

} // namespace


TEST_CASE("path_for replaces the extension and keeps names in every script")
{
    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto directory = fs::path(std::u8string(name) + u8" dir");
        auto pdf = directory / fs::path(std::u8string(name) + u8".pdf");

        auto expected = directory / fs::path(std::u8string(name) + u8".mrd");
        CHECK(document_info::path_for(pdf).native() == expected.native());
    }
}


TEST_CASE("set_favorite writes the .mrd file of a PDF named in any script, and is_favorite reads it")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto pdf = named_pdf_path(directory.path(), name);

        CHECK_FALSE(document_info::is_favorite(pdf));
        CHECK(document_info::set_favorite(pdf, true));
        CHECK(file_names(pdf.parent_path()) == std::vector<std::u8string> {std::u8string(name) + u8".mrd"});
        CHECK(document_info::is_favorite(pdf));

        CHECK(document_info::set_favorite(pdf, false));
        CHECK_FALSE(document_info::is_favorite(pdf));
    }
}


// The bookmark titles are in the same script as the file name, so the test
// also checks that UTF-8 titles are stored and read back unchanged.
TEST_CASE("write_bookmarks and read_bookmarks use the .mrd file of a PDF named in any script")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto pdf = named_pdf_path(directory.path(), name);
        auto title = utf8_bytes(name);

        Bookmark folder(title + " folder");
        folder.add_child(Bookmark(title, 3));
        std::vector<Bookmark> bookmarks {folder, Bookmark(title + " 2", 5)};

        CHECK_FALSE(document_info::has_bookmarks(pdf));
        CHECK(document_info::write_bookmarks(pdf, bookmarks));
        CHECK(file_names(pdf.parent_path()) == std::vector<std::u8string> {std::u8string(name) + u8".mrd"});
        CHECK(document_info::has_bookmarks(pdf));

        auto read = document_info::read_bookmarks(pdf);
        REQUIRE(read.size() == 2u);
        CHECK(read[0].title_ == title + " folder");
        CHECK_FALSE(read[0].page_num_.has_value());
        REQUIRE(read[0].children_.size() == 1u);
        CHECK(read[0].children_[0].title_ == title);
        CHECK(read[0].children_[0].page_num_ == 3);
        CHECK(read[1].title_ == title + " 2");
        CHECK(read[1].page_num_ == 5);
    }
}


TEST_CASE("write_performance and read_performance use the .mrd file of a PDF named in any script")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto pdf = named_pdf_path(directory.path(), name);

        PerformanceData performance;
        performance.add_page_break(2, 0.5);
        performance.set_paper_crop_top(3, 0.25);

        CHECK(document_info::write_performance(pdf, performance));
        CHECK(file_names(pdf.parent_path()) == std::vector<std::u8string> {std::u8string(name) + u8".mrd"});

        auto read = document_info::read_performance(pdf);
        CHECK(read.get_page_breaks(2) == std::vector<double> {0.5});
        auto crop = read.get_paper_crop(3);
        REQUIRE(crop != nullptr);
        CHECK(crop->top == 0.25);
        CHECK_FALSE(crop->bottom.has_value());
    }
}


// Each writer replaces only its own section, so data written for one PDF named
// in a script must survive a write of another section.
TEST_CASE("sections written to the .mrd file of a PDF named in any script do not overwrite each other")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto pdf = named_pdf_path(directory.path(), name);

        CHECK(document_info::set_favorite(pdf, true));
        CHECK(document_info::write_bookmarks(pdf, {Bookmark(utf8_bytes(name), 1)}));

        CHECK(document_info::is_favorite(pdf));
        auto read = document_info::read_bookmarks(pdf);
        REQUIRE(read.size() == 1u);
        CHECK(read[0].title_ == utf8_bytes(name));
    }
}
