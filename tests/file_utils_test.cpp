// Tests for file_utils. Included at the end of file_utils.cpp when
// MUSICREADER_TESTS is defined.

#pragma warning(push, 0)
#include "doctest.h"
#pragma warning(pop)

#include <filesystem>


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
    CHECK(has_extension(std::filesystem::path("music.pdf") / "one.mscz", ".mscz"));
    CHECK_FALSE(has_extension(std::filesystem::path("music.pdf") / "one", ".pdf"));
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
    std::filesystem::path directory("music");

    CHECK(join(directory, "one.pdf") == directory / "one.pdf");
    CHECK(join(directory, "one", ".pdf") == directory / "one.pdf");
    CHECK(join(directory, std::filesystem::path("one"), "_", "2", ".pdf") == directory / "one_2.pdf");
}


TEST_CASE("join keeps a non-ASCII path part unchanged")
{
    std::filesystem::path directory("music");
    std::filesystem::path stem(u8"\u00c9lan");

    CHECK(join(directory, stem, ".pdf").filename().u8string() == u8"\u00c9lan.pdf");
}
