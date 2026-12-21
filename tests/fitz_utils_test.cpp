// Tests for fitz_utils.cpp. Included at the end of fitz_utils.cpp when
// MUSICREADER_TESTS is defined.
//
// mupdf opens files with fz_fopen_utf8 on Windows, so every file name given to
// mupdf must be UTF-8. These tests give mupdf files whose names, and whose
// directories' names, are in many scripts, and check that mupdf reads and
// writes the file the path names.

#pragma warning(push, 0)
#include "doctest.h"
#pragma warning(pop)

#include <filesystem>
#include <format>
#include <string>
#include <vector>

#include "temp_directory.h"
#include "unicode_names.h"

namespace fs = std::filesystem;


namespace {

// A valid one page PDF, 612 by 792 points, with a correct cross-reference
// table, so mupdf opens it without repairing it.
std::string one_page_pdf()
{
    const char* objects[] = {
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] >>",
    };

    std::string pdf = "%PDF-1.4\n";
    std::vector<size_t> offsets;
    int number = 1;
    for (auto object : objects) {
        offsets.push_back(pdf.size());
        pdf += std::format("{} 0 obj\n{}\nendobj\n", number++, object);
    }

    // Each cross-reference entry is exactly 20 bytes, ending in space, newline.
    auto xref = pdf.size();
    pdf += std::format("xref\n0 {}\n0000000000 65535 f \n", offsets.size() + 1);
    for (auto offset : offsets)
        pdf += std::format("{:010} 00000 n \n", offset);
    pdf += std::format("trailer\n<< /Size {} /Root 1 0 R >>\nstartxref\n{}\n%%EOF\n", offsets.size() + 1, xref);
    return pdf;
}


// Creates the directory "<name> dir" in parent and a one page PDF "<name>.pdf"
// in it, and returns the PDF's path.
fs::path make_named_pdf(const fs::path& parent, std::u8string_view name)
{
    auto directory = parent / fs::path(std::u8string(name) + u8" dir");
    fs::create_directory(directory);
    auto pdf = directory / fs::path(std::u8string(name) + u8".pdf");
    write_file(pdf, one_page_pdf());
    return pdf;
}


// The names of the files in directory. A save to a damaged file name creates a
// second file, which this shows.
std::vector<std::u8string> file_names(const fs::path& directory)
{
    std::vector<std::u8string> names;
    for (const auto& entry : fs::directory_iterator(directory))
        names.push_back(entry.path().filename().u8string());
    return names;
}


struct outline_entry {
    std::string title;
    int page = -1; // 0 based
    std::vector<outline_entry> children;
};


std::vector<outline_entry> to_entries(fz_outline* outline)
{
    std::vector<outline_entry> entries;
    for (; outline; outline = outline->next)
        entries.push_back({outline->title ? outline->title : "", outline->page.page, to_entries(outline->down)});
    return entries;
}


// Reads the outline of the PDF at path with open_fitz. Sets opened to false
// when the PDF cannot be opened.
std::vector<outline_entry> read_outline(const fs::path& path, bool& opened)
{
    auto [ctx, doc] = open_fitz(path);
    opened = ctx && doc;
    if (!opened) {
        close_fitz(ctx, doc);
        return {};
    }

    std::vector<outline_entry> entries;
    fz_outline* outline = nullptr;
    fz_try(ctx)
    {
        outline = fz_load_outline(ctx, doc);
        entries = to_entries(outline);
    }
    fz_always(ctx)
    {
        fz_drop_outline(ctx, outline);
    }
    fz_catch(ctx)
    {
        opened = false;
    }
    close_fitz(ctx, doc);
    return entries;
}


struct annotation_text {
    std::string contents;
    std::string subtype;
};


// Reads the Contents and Subtype of every annotation on the first page of the
// PDF at path. Sets opened to false when the PDF cannot be opened.
std::vector<annotation_text> read_annotations(const fs::path& path, bool& opened)
{
    auto [ctx, doc] = open_fitz(path);
    opened = ctx && doc;
    if (!opened) {
        close_fitz(ctx, doc);
        return {};
    }

    std::vector<annotation_text> annotations;
    fz_try(ctx)
    {
        auto pdf = pdf_specifics(ctx, doc);
        auto annots = pdf_dict_get(ctx, pdf_lookup_page_obj(ctx, pdf, 0), PDF_NAME(Annots));
        for (int i = 0; i < pdf_array_len(ctx, annots); ++i) {
            auto annot = pdf_array_get(ctx, annots, i);
            annotations.push_back({pdf_to_text_string(ctx, pdf_dict_get(ctx, annot, PDF_NAME(Contents))),
                                   pdf_to_name(ctx, pdf_dict_get(ctx, annot, PDF_NAME(Subtype)))});
        }
    }
    fz_catch(ctx)
    {
        opened = false;
    }
    close_fitz(ctx, doc);
    return annotations;
}


#ifdef _WIN32
// Copies Arial from the Windows Fonts directory to "<name>.ttf" in directory
// and returns the copy's path, or an empty path when Arial is not installed.
fs::path copy_arial(const fs::path& directory, std::u8string_view name)
{
    wchar_t windows[MAX_PATH] {};
    if (GetWindowsDirectoryW(windows, MAX_PATH) == 0)
        return {};

    auto arial = fs::path(windows) / "Fonts" / "arial.ttf";
    auto copy = directory / fs::path(std::u8string(name) + u8".ttf");
    std::error_code error;
    if (!fs::copy_file(arial, copy, error))
        return {};
    return copy;
}
#endif

} // namespace


TEST_CASE("one_page_pdf is a PDF mupdf opens")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    auto path = directory.path() / "one.pdf";
    write_file(path, one_page_pdf());

    auto [ctx, doc] = open_fitz(path);
    REQUIRE(ctx != nullptr);
    REQUIRE(doc != nullptr);
    CHECK(fz_count_pages(ctx, doc) == 1);
    close_fitz(ctx, doc);
}


TEST_CASE("open_fitz opens a PDF whose name and directory are in any script")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto path = make_named_pdf(directory.path(), name);

        auto [ctx, doc] = open_fitz(path);
        CHECK(ctx != nullptr);
        CHECK(doc != nullptr);
        if (ctx && doc)
            CHECK(fz_count_pages(ctx, doc) == 1);
        close_fitz(ctx, doc);
    }
}


TEST_CASE("open_fitz returns no document for a missing file named in any script")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto [ctx, doc] = open_fitz(directory.path() / fs::path(std::u8string(name) + u8".pdf"));
        CHECK(ctx == nullptr);
        CHECK(doc == nullptr);
    }
}


// The bookmark titles are in the same script as the file name, so the test
// also checks that UTF-8 titles are stored in the PDF and read back unchanged.
TEST_CASE("add_bookmarks_to_pdf saves to a PDF whose name and directory are in any script")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto path = make_named_pdf(directory.path(), name);
        auto title = utf8_bytes(name);

        Bookmark folder(title + " folder");
        folder.add_child(Bookmark(title, 1));
        std::vector<Bookmark> bookmarks {folder, Bookmark(title + " 2", 1)};

        CHECK(add_bookmarks_to_pdf(path, bookmarks) == BookmarkResult::Success);
        CHECK(file_names(path.parent_path()) == std::vector<std::u8string> {path.filename().u8string()});

        bool opened = false;
        auto outline = read_outline(path, opened);
        REQUIRE(opened);
        REQUIRE(outline.size() == 2u);
        CHECK(outline[0].title == title + " folder");
        REQUIRE(outline[0].children.size() == 1u);
        CHECK(outline[0].children[0].title == title);
        CHECK(outline[0].children[0].page == 0);
        CHECK(outline[1].title == title + " 2");
        CHECK(outline[1].page == 0);
    }
}


TEST_CASE("add_bookmarks_to_pdf reports a missing file named in any script")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto path = directory.path() / fs::path(std::u8string(name) + u8".pdf");

        CHECK(add_bookmarks_to_pdf(path, {Bookmark("one", 1)}) != BookmarkResult::Success);
        CHECK_FALSE(file_exists(path));
    }
}


TEST_CASE("add_text_to_pdf saves to a PDF whose name and directory are in any script")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto path = make_named_pdf(directory.path(), name);
        auto text = utf8_bytes(name);

        CHECK(add_text_to_pdf(path, text, 1, 100, 100, 12, "Helvetica", 0, 0, 0) == TextResult::Success);
        CHECK(file_names(path.parent_path()) == std::vector<std::u8string> {path.filename().u8string()});

        bool opened = false;
        auto annotations = read_annotations(path, opened);
        REQUIRE(opened);
        REQUIRE(annotations.size() == 1u);
        CHECK(annotations[0].contents == text);
        CHECK(annotations[0].subtype == "FreeText");
    }
}


TEST_CASE("add_text_to_pdf reports a missing file named in any script")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto path = directory.path() / fs::path(std::u8string(name) + u8".pdf");

        CHECK(add_text_to_pdf(path, "one", 1, 100, 100, 12, "Helvetica", 0, 0, 0) == TextResult::DocumentOpenFailed);
        CHECK_FALSE(file_exists(path));
    }
}


#ifdef _WIN32
// A font file that mupdf cannot open gives all zero metrics, so a positive
// advance width shows that mupdf read the font at the path.
TEST_CASE("measure_glyph reads a font file whose name is in any script")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto font = copy_arial(directory.path(), name);
        REQUIRE_FALSE(font.empty());

        auto metrics = measure_glyph(font, "Arial", 'A', 12);
        CHECK(metrics.width > 0);
        CHECK(metrics.height > 0);
    }
}


TEST_CASE("add_freetext_with_custom_font reads the font and saves the PDF, both named in any script")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto path = make_named_pdf(directory.path(), name);
        auto font = copy_arial(directory.path(), name);
        REQUIRE_FALSE(font.empty());

        CHECK(add_freetext_with_custom_font(path, "A", 1, 100, 100, 20, 20, 12, "Arial", font, 0, 0, 0) ==
              TextResult::Success);
        CHECK(file_names(path.parent_path()) == std::vector<std::u8string> {path.filename().u8string()});

        bool opened = false;
        auto annotations = read_annotations(path, opened);
        REQUIRE(opened);
        REQUIRE(annotations.size() == 1u);
        CHECK(annotations[0].subtype == "FreeText");
    }
}
#endif
