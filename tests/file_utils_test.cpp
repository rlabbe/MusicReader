// Tests for file_utils. Included at the end of file_utils.cpp when
// MUSICREADER_TESTS is defined.

#pragma warning(push, 0)
#include "doctest.h"
#pragma warning(pop)

#include <filesystem>
#include <string>

#include "temp_directory.h"
#include "unicode_names.h"

namespace fs = std::filesystem;


TEST_CASE("has_extension accepts the extension with or without the dot")
{
    CHECK(has_extension("one.pdf", ".pdf"));
    CHECK(has_extension("one.pdf", "pdf"));
}


TEST_CASE("has_extension ignores ASCII case on both sides")
{
    CHECK(has_extension("one.PDF", ".pdf"));
    CHECK(has_extension("one.pdf", ".PDF"));
    CHECK(has_extension("one.Pdf", "pDF"));
}


TEST_CASE("has_extension compares only the last extension")
{
    CHECK(has_extension("one.tmp.pdf", ".pdf"));
    CHECK_FALSE(has_extension("one.tmp.pdf", ".tmp"));
    CHECK_FALSE(has_extension("one.tmp.pdf", ".tmp.pdf"));
}


TEST_CASE("has_extension rejects other extensions")
{
    CHECK_FALSE(has_extension("one.pdf", ".pd"));
    CHECK_FALSE(has_extension("one.pdf", ".pdfx"));
    CHECK_FALSE(has_extension("one.mscz", ".pdf"));
    CHECK_FALSE(has_extension("one.pdf", ""));
}


TEST_CASE("has_extension handles a path with no extension")
{
    CHECK_FALSE(has_extension("one", ".pdf"));
    CHECK_FALSE(has_extension("", ".pdf"));
    CHECK(has_extension("one", ""));

    // A leading dot starts a file name, not an extension.
    CHECK_FALSE(has_extension(".pdf", ".pdf"));
}


TEST_CASE("has_extension looks only at the file name")
{
    CHECK(has_extension(fs::path("music.pdf") / "one.mscz", ".mscz"));
    CHECK_FALSE(has_extension(fs::path("music.pdf") / "one", ".pdf"));
}


TEST_CASE("trim removes leading and trailing spaces, tabs and carriage returns")
{
    CHECK(trim("one") == "one");
    CHECK(trim("  one") == "one");
    CHECK(trim("one  ") == "one");
    CHECK(trim(" \t\rone \t\r") == "one");
}


TEST_CASE("trim keeps whitespace inside the text")
{
    CHECK(trim("  one two\tthree  ") == "one two\tthree");
}


TEST_CASE("trim leaves other whitespace alone")
{
    CHECK(trim("\none\n") == "\none\n");
    CHECK(trim("\vone\f") == "\vone\f");
}


TEST_CASE("trim returns an empty string for blank text")
{
    CHECK(trim("") == "");
    CHECK(trim(" ") == "");
    CHECK(trim(" \t\r \t\r") == "");
}


TEST_CASE("join puts the concatenated parts in the directory")
{
    fs::path directory("music");

    CHECK(join(directory, "one.pdf") == directory / "one.pdf");
    CHECK(join(directory, "one", ".pdf") == directory / "one.pdf");
    CHECK(join(directory, fs::path("one"), "_", "2", ".pdf") == directory / "one_2.pdf");
}


TEST_CASE("join keeps a non-ASCII path part unchanged")
{
    fs::path directory("music");
    fs::path stem(u8"\u00c9lan");

    CHECK(join(directory, stem, ".pdf").filename().u8string() == u8"\u00c9lan.pdf");
}


TEST_CASE("is_score accepts every score extension, ignoring ASCII case")
{
    CHECK(is_score("one.mscz"));
    CHECK(is_score("one.mscx"));
    CHECK(is_score("one.musicxml"));
    CHECK(is_score("one.MSCZ"));
    CHECK(is_score("one.MusicXML"));
}


TEST_CASE("is_score rejects PDFs, other extensions and names with no extension")
{
    CHECK_FALSE(is_score("one.pdf"));
    CHECK_FALSE(is_score("one.mxl"));
    CHECK_FALSE(is_score("one.xml"));
    CHECK_FALSE(is_score("one.mscz.pdf"));
    CHECK_FALSE(is_score("one"));
    CHECK_FALSE(is_score(""));
}


// UTF-8 is the encoding of every name stored in a JSON or .mrb file, so each
// conversion is checked against the UTF-8 bytes of known characters: one, two,
// three and four bytes long. The four-byte character is outside the Basic
// Multilingual Plane and is stored as two UTF-16 code units.
TEST_CASE("path_from_utf8 decodes UTF-8 of every length")
{
    CHECK(path_from_utf8("one.pdf").u16string() == u"one.pdf");
    CHECK(path_from_utf8("\xC3\x89lan.pdf").u16string() == u"\u00c9lan.pdf");
    CHECK(path_from_utf8("\xE9\x9F\xB3.pdf").u16string() == u"\u97f3.pdf");
    CHECK(path_from_utf8("\xF0\x9D\x84\x9E.pdf").u16string() == u"\U0001D11E.pdf");
}


TEST_CASE("path_to_utf8 encodes UTF-8 of every length")
{
    CHECK(path_to_utf8(fs::path(u"one.pdf")) == "one.pdf");
    CHECK(path_to_utf8(fs::path(u"\u00c9lan.pdf")) == "\xC3\x89lan.pdf");
    CHECK(path_to_utf8(fs::path(u"\u97f3.pdf")) == "\xE9\x9F\xB3.pdf");
    CHECK(path_to_utf8(fs::path(u"\U0001D11E.pdf")) == "\xF0\x9D\x84\x9E.pdf");
}


TEST_CASE("path_from_utf8 and path_to_utf8 return empty for empty input")
{
    CHECK(path_from_utf8("").empty());
    CHECK(path_to_utf8(fs::path()).empty());
}


TEST_CASE("path_to_utf8 writes the platform's own separator")
{
    auto separator = std::string(1, static_cast<char>(fs::path::preferred_separator));

    CHECK(path_to_utf8(fs::path("music") / "one.pdf") == "music" + separator + "one.pdf");
}


TEST_CASE("path_to_utf8 reverses path_from_utf8 for non-ASCII names")
{
    auto name = std::string("\xC3\x89lan \xE9\x9F\xB3 \xF0\x9D\x84\x9E.pdf");

    CHECK(path_to_utf8(path_from_utf8(name)) == name);
}


TEST_CASE("file_exists is true for an existing file or directory")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    write_file(directory.path() / "one.pdf");
    fs::create_directory(directory.path() / "sub");

    CHECK(file_exists(directory.path() / "one.pdf"));
    CHECK(file_exists(directory.path() / "sub"));
    CHECK(file_exists(directory.path()));
}


TEST_CASE("file_exists is false for a missing path, without throwing")
{
    static_assert(noexcept(file_exists(fs::path())));

    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "one.pdf");

    CHECK_FALSE(file_exists(directory.path() / "missing.pdf"));
    CHECK_FALSE(file_exists(directory.path() / "missing" / "two.pdf"));
    CHECK_FALSE(file_exists(directory.path() / "one.pdf" / "child.pdf"));
    CHECK_FALSE(file_exists(fs::path()));
}


TEST_CASE("canonical_path returns an empty path for an empty path")
{
    CHECK(canonical_path(fs::path()).empty());
}


TEST_CASE("canonical_path makes a relative path absolute, even when no part of it exists")
{
    auto relative = fs::path("musicreader_missing_directory") / "one.pdf";
    auto expected = fs::canonical(fs::current_path()) / relative;

    auto result = canonical_path(relative);
    CHECK(result.is_absolute());
    CHECK(result.native() == expected.native());
}


TEST_CASE("canonical_path removes . and .. elements")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "one.pdf");
    fs::create_directory(directory.path() / "sub");
    auto expected = fs::canonical(directory.path() / "one.pdf");

    CHECK(canonical_path(directory.path() / "sub" / ".." / "one.pdf").native() == expected.native());
    CHECK(canonical_path(directory.path() / "." / "one.pdf").native() == expected.native());
    CHECK(canonical_path(directory.path() / "missing" / ".." / "one.pdf").native() == expected.native());
}


TEST_CASE("canonical_path writes the platform's own separators")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "one.pdf");
    auto expected = fs::canonical(directory.path() / "one.pdf");

    // generic_u16string writes '/' on every platform.
    auto generic = fs::path((directory.path() / "one.pdf").generic_u16string());

    CHECK(canonical_path(generic).native() == expected.native());
}


TEST_CASE("canonical_path keeps the part of the path that does not exist")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    auto expected = fs::canonical(directory.path()) / "missing" / "two.pdf";

    CHECK(canonical_path(directory.path() / "missing" / "two.pdf").native() == expected.native());
}


TEST_CASE("canonical_path gives two spellings of one file the same result")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "one.pdf");

    auto spelled = directory.path() / "sub" / ".." / "one.pdf";
    CHECK(canonical_path(spelled) == canonical_path(directory.path() / "one.pdf"));
    CHECK(canonical_path(canonical_path(spelled)) == canonical_path(spelled));
}


#ifdef _WIN32
// Windows file systems ignore case, so a name written in another case names
// the same file, and canonical_path spells it as the directory stores it.
TEST_CASE("canonical_path spells an existing file as the file system stores it")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "One.pdf");

    CHECK(canonical_path(directory.path() / "ONE.PDF").filename().native() == L"One.pdf");
    CHECK(canonical_path(directory.path() / "one.pdf") == canonical_path(directory.path() / "One.pdf"));
}


// Case is ignored for every script the file system's case table covers, not
// only ASCII.
TEST_CASE("canonical_path spells a Cyrillic file name as the file system stores it")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / fs::path(u8"\u041d\u043e\u0442\u044b.pdf"));

    auto upper = directory.path() / fs::path(u8"\u041d\u041e\u0422\u042b.PDF");
    CHECK(canonical_path(upper).filename().u8string() == u8"\u041d\u043e\u0442\u044b.pdf");
}
#endif


// The tests below check every conversion against the file system itself. A
// file is created through one conversion, and the name the file system then
// reports is compared with the expected name. std::filesystem's own char8_t
// conversions are the trusted reference.
TEST_CASE("path_from_utf8 names the file the UTF-8 text spells, in every script")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    int index = 0;
    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto sub = directory.path() / std::to_string(index++);
        REQUIRE(fs::create_directory(sub));

        write_file(sub / path_from_utf8(utf8_bytes(name) + ".pdf"));

        auto entries = std::vector<fs::path>();
        for (const auto& entry : fs::directory_iterator(sub))
            entries.push_back(entry.path().filename());
        REQUIRE(entries.size() == 1u);
        CHECK(entries[0].u8string() == std::u8string(name) + u8".pdf");
    }
}


TEST_CASE("path_to_utf8 gives the UTF-8 of the name the file system reports, in every script")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    int index = 0;
    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto sub = directory.path() / std::to_string(index++);
        REQUIRE(fs::create_directory(sub));
        write_file(sub / fs::path(std::u8string(name) + u8".pdf"));

        for (const auto& entry : fs::directory_iterator(sub))
            CHECK(path_to_utf8(entry.path().filename()) == utf8_bytes(name) + ".pdf");
    }
}


TEST_CASE("file_exists finds files and directories with names in every script")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto sub = directory.path() / fs::path(std::u8string(name) + u8" dir");
        REQUIRE(fs::create_directory(sub));
        auto file = sub / fs::path(std::u8string(name) + u8".pdf");
        write_file(file);

        CHECK(file_exists(sub));
        CHECK(file_exists(file));
        CHECK_FALSE(file_exists(sub / fs::path(std::u8string(name) + u8".mscz")));
    }
}


TEST_CASE("canonical_path keeps names in every script, in the file and its directory")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto sub = directory.path() / fs::path(std::u8string(name) + u8" dir");
        REQUIRE(fs::create_directory(sub));
        auto file = sub / fs::path(std::u8string(name) + u8".pdf");
        write_file(file);
        auto expected = fs::canonical(file);

        auto result = canonical_path(file);
        CHECK(result.native() == expected.native());
        CHECK(result.filename().u8string() == std::u8string(name) + u8".pdf");
        CHECK(result.parent_path().filename().u8string() == std::u8string(name) + u8" dir");

        CHECK(canonical_path(sub / "." / file.filename()).native() == expected.native());
        CHECK(canonical_path(sub / "missing" / ".." / file.filename()).native() == expected.native());

        auto missing = sub / fs::path(std::u8string(name) + u8".mscz");
        CHECK(canonical_path(missing).native() == (fs::canonical(sub) / missing.filename()).native());
    }
}


// Unicode can write a letter with an accent as one code point (NFC) or as the
// letter followed by a combining accent (NFD). The conversions must keep the
// form they are given, so the name reaches the file system as written.
TEST_CASE("path_from_utf8 and path_to_utf8 keep the Unicode normalization form")
{
    auto composed = std::string("\xC3\x89tude");    // U+00C9
    auto decomposed = std::string("E\xCC\x81tude"); // U+0045 U+0301

    CHECK(path_from_utf8(composed).u16string() == u"\u00c9tude");
    CHECK(path_from_utf8(decomposed).u16string() == u"E\u0301tude");
    CHECK(path_to_utf8(path_from_utf8(composed)) == composed);
    CHECK(path_to_utf8(path_from_utf8(decomposed)) == decomposed);
}
