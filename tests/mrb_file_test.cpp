// Tests for mrb_file.cpp. Included at the end of mrb_file.cpp when
// MUSICREADER_TESTS is defined, so the tests can call the file-local helpers.

#pragma warning(push, 0)
#include "doctest.h"
#pragma warning(pop)

#include <filesystem>
#include <string>

#include "temp_directory.h"
#include "unicode_names.h"

namespace fs = std::filesystem;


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

    fs::create_directory(directory.path() / "dir.pdf");
    write_file(directory.path() / "one.txt");
    write_file(directory.path() / "one");

    CHECK_FALSE(is_pdf(directory.path() / "dir.pdf"));
    CHECK_FALSE(is_pdf(directory.path() / "one.txt"));
    CHECK_FALSE(is_pdf(directory.path() / "one"));
    CHECK_FALSE(is_pdf(directory.path() / "missing.pdf"));
}


// The expected results below come from documentation\mrb_format.md. Each test
// writes book.mrb into a private directory, with empty files for the documents
// it names, and reads it with read_mrb.
namespace {

bool read_text(const fs::path& directory, const std::string& text, MRBSpecification& mrb, std::string& error)
{
    auto mrb_path = directory / "book.mrb";
    write_file(mrb_path, text);
    return read_mrb(mrb_path, mrb, error);
}

bool names_line(const std::string& error, int line)
{
    return error.find("line " + std::to_string(line)) != std::string::npos;
}

} // namespace


TEST_CASE("read_mrb reads the example in the format document")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    auto& dir = directory.path();
    for (auto name : {"overture.mscz", "march.mscz", "Theme = Variations.mscz", "#1 Prelude.mscz"})
        write_file(dir / name);

    // The example's line "a|b.pdf" is left out: '|' cannot be part of a file
    // name on Windows.
    auto text = "# Spring concert\n"
                "book_filename = spring.pdf\n"
                "outline = on\n"
                "\n"
                "overture\n"
                "march.mscz | Grand March\n"
                "Theme = Variations.mscz | Theme = Variations\n"
                "\"#1 Prelude.mscz\"\n";

    MRBSpecification mrb;
    std::string error;
    REQUIRE(read_text(dir, text, mrb, error));

    CHECK(mrb.mrb_path == dir / "book.mrb");
    CHECK(mrb.book_path == dir / "spring.pdf");
    CHECK(mrb.do_outline);
    REQUIRE(mrb.entries.size() == 4u);

    CHECK(mrb.entries[0].score_path == dir / "overture.mscz");
    CHECK(mrb.entries[0].bookmark_text == "overture");
    CHECK(mrb.entries[1].score_path == dir / "march.mscz");
    CHECK(mrb.entries[1].bookmark_text == "Grand March");
    CHECK(mrb.entries[2].score_path == dir / "Theme = Variations.mscz");
    CHECK(mrb.entries[2].bookmark_text == "Theme = Variations");
    CHECK(mrb.entries[3].score_path == dir / "#1 Prelude.mscz");
    CHECK(mrb.entries[3].bookmark_text == "#1 Prelude");

    for (const auto& entry : mrb.entries)
        CHECK(entry.convert_to_pdf);
}


TEST_CASE("read_mrb uses the defaults when there are no settings")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "one.pdf");

    MRBSpecification mrb;
    std::string error;
    REQUIRE(read_text(directory.path(), "one\n", mrb, error));

    CHECK(mrb.book_path == directory.path() / "book.pdf");
    CHECK(mrb.do_outline);
    REQUIRE(mrb.entries.size() == 1u);
    CHECK(mrb.entries[0].score_path == directory.path() / "one.pdf");
    CHECK(mrb.entries[0].bookmark_text == "one");
    CHECK_FALSE(mrb.entries[0].convert_to_pdf);
}


TEST_CASE("read_mrb reads outline on and off, with or without spaces")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "one.pdf");

    MRBSpecification mrb;
    std::string error;
    REQUIRE(read_text(directory.path(), "outline = off\none\n", mrb, error));
    CHECK_FALSE(mrb.do_outline);

    REQUIRE(read_text(directory.path(), "outline=off\none\n", mrb, error));
    CHECK_FALSE(mrb.do_outline);

    REQUIRE(read_text(directory.path(), "outline   =   on\none\n", mrb, error));
    CHECK(mrb.do_outline);
}


TEST_CASE("read_mrb rejects an outline value other than on or off")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "one.pdf");

    for (std::string value : {"maybe", "On", "OFF", "1", ""}) {
        MRBSpecification mrb;
        std::string error;
        CHECK_FALSE(read_text(directory.path(), "outline = " + value + "\none\n", mrb, error));
        CHECK(names_line(error, 1));
    }
}


TEST_CASE("read_mrb ignores comments, blank lines and spaces around a line")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "one.pdf");
    write_file(directory.path() / "two.pdf");

    MRBSpecification mrb;
    std::string error;
    REQUIRE(read_text(directory.path(), "# comment\n\n   \t\n  # indented comment\n   one   \n\ttwo\t\n", mrb, error));

    REQUIRE(mrb.entries.size() == 2u);
    CHECK(mrb.entries[0].score_path == directory.path() / "one.pdf");
    CHECK(mrb.entries[1].score_path == directory.path() / "two.pdf");
}


TEST_CASE("read_mrb reads a file with Windows line endings")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "one.pdf");
    write_file(directory.path() / "two.pdf");

    MRBSpecification mrb;
    std::string error;
    REQUIRE(read_text(directory.path(), "outline = off\r\none | First\r\ntwo\r\n", mrb, error));

    CHECK_FALSE(mrb.do_outline);
    REQUIRE(mrb.entries.size() == 2u);
    CHECK(mrb.entries[0].bookmark_text == "First");
    CHECK(mrb.entries[1].score_path == directory.path() / "two.pdf");
}


TEST_CASE("read_mrb trims spaces around an unquoted file name and bookmark")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "one.pdf");

    MRBSpecification mrb;
    std::string error;
    REQUIRE(read_text(directory.path(), "one   |   Grand March  \n", mrb, error));

    REQUIRE(mrb.entries.size() == 1u);
    CHECK(mrb.entries[0].score_path == directory.path() / "one.pdf");
    CHECK(mrb.entries[0].bookmark_text == "Grand March");
}


TEST_CASE("read_mrb uses the file name without extension for an empty bookmark")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "one.mscz");

    MRBSpecification mrb;
    std::string error;
    REQUIRE(read_text(directory.path(), "one.mscz |\n", mrb, error));

    REQUIRE(mrb.entries.size() == 1u);
    CHECK(mrb.entries[0].bookmark_text == "one");
}


TEST_CASE("read_mrb finds a bare name as a score before a PDF")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    auto& dir = directory.path();
    write_file(dir / "one.mscz");
    write_file(dir / "one.pdf");
    write_file(dir / "two.mscx");
    write_file(dir / "three.musicxml");
    write_file(dir / "four.pdf");

    MRBSpecification mrb;
    std::string error;
    REQUIRE(read_text(dir, "one\ntwo\nthree\nfour\n", mrb, error));

    REQUIRE(mrb.entries.size() == 4u);
    CHECK(mrb.entries[0].score_path == dir / "one.mscz");
    CHECK(mrb.entries[0].convert_to_pdf);
    CHECK(mrb.entries[1].score_path == dir / "two.mscx");
    CHECK(mrb.entries[2].score_path == dir / "three.musicxml");
    CHECK(mrb.entries[3].score_path == dir / "four.pdf");
    CHECK_FALSE(mrb.entries[3].convert_to_pdf);
}


TEST_CASE("read_mrb takes a name with an extension as written")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "one.mscz");
    write_file(directory.path() / "one.pdf");

    MRBSpecification mrb;
    std::string error;
    REQUIRE(read_text(directory.path(), "one.pdf\n", mrb, error));

    REQUIRE(mrb.entries.size() == 1u);
    CHECK(mrb.entries[0].score_path == directory.path() / "one.pdf");
    CHECK_FALSE(mrb.entries[0].convert_to_pdf);
}


TEST_CASE("read_mrb finds a bare name that contains a dot")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "Op. 17.mscz");

    MRBSpecification mrb;
    std::string error;
    REQUIRE(read_text(directory.path(), "Op. 17\n", mrb, error));

    REQUIRE(mrb.entries.size() == 1u);
    CHECK(mrb.entries[0].score_path == directory.path() / "Op. 17.mscz");
    CHECK(mrb.entries[0].bookmark_text == "Op. 17");
}


TEST_CASE("read_mrb rejects two scores with the same name")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "one.mscz");
    write_file(directory.path() / "one.mscx");

    MRBSpecification mrb;
    std::string error;
    CHECK_FALSE(read_text(directory.path(), "one\n", mrb, error));
    CHECK(names_line(error, 1));
}


TEST_CASE("read_mrb rejects a document that does not exist")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "one.txt");

    MRBSpecification mrb;
    std::string error;
    CHECK_FALSE(read_text(directory.path(), "missing\n", mrb, error));
    CHECK(names_line(error, 1));

    CHECK_FALSE(read_text(directory.path(), "missing.pdf\n", mrb, error));
    CHECK(names_line(error, 1));

    // A file that is not a score or PDF is not a document.
    CHECK_FALSE(read_text(directory.path(), "one\n", mrb, error));
}


TEST_CASE("read_mrb rejects a document name with a directory")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    fs::create_directory(directory.path() / "sub");
    write_file(directory.path() / "sub" / "one.mscz");
    write_file(directory.path() / "two.mscz");

    MRBSpecification mrb;
    std::string error;
    CHECK_FALSE(read_text(directory.path(), "sub/one.mscz\n", mrb, error));
    CHECK_FALSE(read_text(directory.path(), "sub\\one.mscz\n", mrb, error));
    CHECK_FALSE(read_text(directory.path(), "sub/../two.mscz\n", mrb, error));
}


TEST_CASE("read_mrb rejects a book_filename with a directory")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "one.pdf");

    MRBSpecification mrb;
    std::string error;
    CHECK_FALSE(read_text(directory.path(), "book_filename = sub/book.pdf\none\n", mrb, error));
    CHECK_FALSE(read_text(directory.path(), "book_filename = ../book.pdf\none\n", mrb, error));
}


TEST_CASE("read_mrb reads quoted text as written, with \"\" for one quote")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "one.pdf");

    MRBSpecification mrb;
    std::string error;
    auto text = "book_filename = \"my \"\"best\"\" book.pdf\"\n"
                "one | \"Part | Two\"\n"
                "one | \"say \"\"hi\"\"\"\n"
                "one | \"  padded  \"\n"
                "one | \"# not a comment\"\n";
    REQUIRE(read_text(directory.path(), text, mrb, error));

    CHECK(mrb.book_path == directory.path() / "my \"best\" book.pdf");
    REQUIRE(mrb.entries.size() == 4u);
    CHECK(mrb.entries[0].bookmark_text == "Part | Two");
    CHECK(mrb.entries[1].bookmark_text == "say \"hi\"");
    CHECK(mrb.entries[2].bookmark_text == "  padded  ");
    CHECK(mrb.entries[3].bookmark_text == "# not a comment");
}


TEST_CASE("read_mrb reads a quoted document name that would read as a setting")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "outline = x.pdf");

    MRBSpecification mrb;
    std::string error;
    REQUIRE(read_text(directory.path(), "\"outline = x.pdf\"\n", mrb, error));
    REQUIRE(mrb.entries.size() == 1u);
    CHECK(mrb.entries[0].score_path == directory.path() / "outline = x.pdf");

    // Without quotes the line is the outline setting, with a value that is
    // not on or off.
    CHECK_FALSE(read_text(directory.path(), "outline = x.pdf\n", mrb, error));
    CHECK(names_line(error, 1));
}


TEST_CASE("read_mrb reads a line that starts with a setting name but has no = as a document")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "outline notes.pdf");

    MRBSpecification mrb;
    std::string error;
    REQUIRE(read_text(directory.path(), "outline notes\n", mrb, error));
    REQUIRE(mrb.entries.size() == 1u);
    CHECK(mrb.entries[0].score_path == directory.path() / "outline notes.pdf");
}


TEST_CASE("read_mrb rejects bad quoting and names the line")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "one.pdf");

    for (std::string line : {"\"one.pdf", "\"one.pdf\" x", "one | \"Part", "one | \"Part\" Two"}) {
        MRBSpecification mrb;
        std::string error;
        CHECK_FALSE(read_text(directory.path(), "# comment\none\n" + line + "\n", mrb, error));
        CHECK(names_line(error, 3));
    }
}


TEST_CASE("read_mrb rejects a document line with more than a file name and a bookmark")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "one.pdf");

    MRBSpecification mrb;
    std::string error;
    CHECK_FALSE(read_text(directory.path(), "one | a | b\n", mrb, error));
    CHECK(names_line(error, 1));
}


TEST_CASE("read_mrb rejects a document line with no file name")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    MRBSpecification mrb;
    std::string error;
    CHECK_FALSE(read_text(directory.path(), "| Grand March\n", mrb, error));
    CHECK(names_line(error, 1));

    CHECK_FALSE(read_text(directory.path(), "\"\" | Grand March\n", mrb, error));
    CHECK(names_line(error, 1));
}


TEST_CASE("read_mrb rejects an unquoted book_filename that contains |")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "one.pdf");

    MRBSpecification mrb;
    std::string error;
    CHECK_FALSE(read_text(directory.path(), "book_filename = a|b.pdf\none\n", mrb, error));
    CHECK(names_line(error, 1));
}


TEST_CASE("read_mrb rejects a file with no documents")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    MRBSpecification mrb;
    std::string error;
    CHECK_FALSE(read_text(directory.path(), "", mrb, error));
    CHECK_FALSE(read_text(directory.path(), "# only a comment\noutline = off\n", mrb, error));
}


TEST_CASE("read_mrb rejects a .mrb file that does not exist")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    MRBSpecification mrb;
    std::string error;
    CHECK_FALSE(read_mrb(directory.path() / "missing.mrb", mrb, error));
    CHECK_FALSE(error.empty());
}


TEST_CASE("read_mrb replaces what an earlier read stored")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "one.pdf");
    write_file(directory.path() / "two.pdf");

    MRBSpecification mrb;
    std::string error;
    REQUIRE(read_text(directory.path(), "outline = off\none\ntwo\n", mrb, error));
    REQUIRE(read_text(directory.path(), "two\n", mrb, error));

    CHECK(mrb.do_outline);
    REQUIRE(mrb.entries.size() == 1u);
    CHECK(mrb.entries[0].score_path == directory.path() / "two.pdf");
}


#ifdef _WIN32
// Windows file systems ignore case, so a name in another case finds the file.
TEST_CASE("read_mrb finds a document written in another case")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / "one.mscz");

    MRBSpecification mrb;
    std::string error;
    REQUIRE(read_text(directory.path(), "ONE\nONE.MSCZ\n", mrb, error));
    REQUIRE(mrb.entries.size() == 2u);
    CHECK(mrb.entries[0].convert_to_pdf);
    CHECK(mrb.entries[1].convert_to_pdf);
}
#endif


// The tests below use names in many scripts. A .mrb file holds UTF-8 text, so
// each name is written into it as UTF-8 and must find the file whose name the
// file system stores in that script.
namespace {

// Creates the directory "<name> dir" in parent and returns its path.
fs::path named_directory(const fs::path& parent, std::u8string_view name)
{
    auto directory = parent / fs::path(std::u8string(name) + u8" dir");
    fs::create_directory(directory);
    return directory;
}

// The path of the file "<name><suffix>" in directory.
fs::path named_file(const fs::path& directory, std::u8string_view name, std::u8string_view suffix)
{
    return directory / fs::path(std::u8string(name) + std::u8string(suffix));
}

} // namespace


TEST_CASE("read_mrb reads a .mrb file whose name and directory are in any script")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto dir = named_directory(directory.path(), name);
        write_file(dir / "one.pdf");
        auto mrb_path = named_file(dir, name, u8".mrb");
        write_file(mrb_path, "one\n");

        MRBSpecification mrb;
        std::string error;
        REQUIRE(read_mrb(mrb_path, mrb, error));
        CHECK(mrb.mrb_path.native() == mrb_path.native());
        CHECK(mrb.book_path.native() == named_file(dir, name, u8".pdf").native());
        REQUIRE(mrb.entries.size() == 1u);
        CHECK(mrb.entries[0].score_path == dir / "one.pdf");
    }
}


TEST_CASE("read_mrb finds documents named in any script, with or without the extension")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto dir = named_directory(directory.path(), name);
        auto score = named_file(dir, name, u8".mscz");
        auto pdf = named_file(dir, name, u8" 2.pdf");
        write_file(score);
        write_file(pdf);

        auto text = utf8_bytes(name) + "\n" + utf8_bytes(name) + " 2.pdf\n";

        MRBSpecification mrb;
        std::string error;
        REQUIRE(read_text(dir, text, mrb, error));
        REQUIRE(mrb.entries.size() == 2u);

        CHECK(mrb.entries[0].score_path.native() == score.native());
        CHECK(mrb.entries[0].convert_to_pdf);
        CHECK(mrb.entries[0].bookmark_text == utf8_bytes(name));

        CHECK(mrb.entries[1].score_path.native() == pdf.native());
        CHECK_FALSE(mrb.entries[1].convert_to_pdf);
        CHECK(mrb.entries[1].bookmark_text == utf8_bytes(name) + " 2");
    }
}


TEST_CASE("read_mrb reads bookmark text, quoted names and book_filename in any script")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto dir = named_directory(directory.path(), name);
        write_file(named_file(dir, name, u8".mscz"));

        // '"' cannot be part of a Windows file name, so the "" pairs are in
        // the quoted bookmark text.
        auto text = "book_filename = \"" + utf8_bytes(name) + " book.pdf\"\n" + "\"" + utf8_bytes(name) +
                    ".mscz\" | \"" + utf8_bytes(name) + " \"\"one\"\"\"\n";

        MRBSpecification mrb;
        std::string error;
        REQUIRE(read_text(dir, text, mrb, error));
        CHECK(mrb.book_path.native() == named_file(dir, name, u8" book.pdf").native());
        REQUIRE(mrb.entries.size() == 1u);
        CHECK(mrb.entries[0].score_path.native() == named_file(dir, name, u8".mscz").native());
        CHECK(mrb.entries[0].bookmark_text == utf8_bytes(name) + " \"one\"");
    }
}


// A name that differs in one character from the file must not find it, so the
// name is compared as written, character for character.
TEST_CASE("read_mrb reports a missing document named in any script, and names it in UTF-8")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto dir = named_directory(directory.path(), name);
        write_file(named_file(dir, name, u8".mscz"));

        MRBSpecification mrb;
        std::string error;
        CHECK_FALSE(read_text(dir, utf8_bytes(name) + "x\n", mrb, error));
        CHECK(error.find(utf8_bytes(name) + "x") != std::string::npos);
    }
}


TEST_CASE("read_mrb reports two scores with one stem in any script as ambiguous, and names both in UTF-8")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto dir = named_directory(directory.path(), name);
        write_file(named_file(dir, name, u8".mscz"));
        write_file(named_file(dir, name, u8".musicxml"));

        MRBSpecification mrb;
        std::string error;
        CHECK_FALSE(read_text(dir, utf8_bytes(name) + "\n", mrb, error));
        CHECK(error.find(utf8_bytes(name) + ".mscz") != std::string::npos);
        CHECK(error.find(utf8_bytes(name) + ".musicxml") != std::string::npos);
    }
}


#ifdef _WIN32
// The composed and decomposed forms of a name are different names to Windows
// file systems, so a .mrb line in one form does not find a file in the other.
TEST_CASE("read_mrb does not treat the two Unicode normalization forms of a name as one")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());
    write_file(directory.path() / fs::path(u8"\u00c9tude.mscz"));

    MRBSpecification mrb;
    std::string error;
    REQUIRE(read_text(directory.path(), "\xC3\x89tude\n", mrb, error));
    CHECK(mrb.entries[0].score_path.filename().u8string() == u8"\u00c9tude.mscz");

    CHECK_FALSE(read_text(directory.path(), "E\xCC\x81tude\n", mrb, error));
}
#endif
