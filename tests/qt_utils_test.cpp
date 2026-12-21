// Tests for qt_utils.cpp. Included at the end of qt_utils.cpp when
// MUSICREADER_TESTS is defined.

#pragma warning(push, 0)
#include "doctest.h"
#pragma warning(pop)

#include <QDir>
#include <QFileInfo>
#include <filesystem>

#include "file_utils.h"
#include "temp_directory.h"
#include "unicode_names.h"

namespace fs = std::filesystem;


// QDir::separator() is Qt's own report of the platform separator, so it is the
// expected separator for every path Qt is given.
TEST_CASE("to_qstring writes the platform's own separator")
{
    auto expected = QString("music") + QDir::separator() + "one.pdf";

    CHECK(to_qstring(fs::path("music") / "one.pdf") == expected);
}


TEST_CASE("to_qstring keeps characters of every UTF-16 length")
{
    CHECK(to_qstring(fs::path(u"\u00c9lan.pdf")) == QString::fromUtf8("\xC3\x89lan.pdf"));
    CHECK(to_qstring(fs::path(u"\u97f3.pdf")) == QString::fromUtf8("\xE9\x9F\xB3.pdf"));
    CHECK(to_qstring(fs::path(u"\U0001D11E.pdf")) == QString::fromUtf8("\xF0\x9D\x84\x9E.pdf"));
}


TEST_CASE("to_qstring returns an empty string for an empty path")
{
    CHECK(to_qstring(fs::path()).isEmpty());
}


// Qt writes '/' on every platform. The result must hold the platform's own
// separator, so native() is compared: path::operator== treats '/' and '\' as
// the same separator on Windows and would hide the difference.
TEST_CASE("path_from_qstring converts Qt's '/' to the platform's own separator")
{
    auto expected = fs::path("music") / "one.pdf";

    CHECK(path_from_qstring("music/one.pdf").native() == expected.native());
}


#ifdef _WIN32
TEST_CASE("path_from_qstring converts an absolute Windows path from Qt")
{
    CHECK(path_from_qstring("C:/music/one.pdf").native() == L"C:\\music\\one.pdf");
    CHECK(path_from_qstring("C:\\music\\one.pdf").native() == L"C:\\music\\one.pdf");
}
#endif


TEST_CASE("path_from_qstring keeps characters of every UTF-16 length")
{
    CHECK(path_from_qstring(QString::fromUtf8("\xC3\x89lan.pdf")).u16string() == u"\u00c9lan.pdf");
    CHECK(path_from_qstring(QString::fromUtf8("\xE9\x9F\xB3.pdf")).u16string() == u"\u97f3.pdf");
    CHECK(path_from_qstring(QString::fromUtf8("\xF0\x9D\x84\x9E.pdf")).u16string() == u"\U0001D11E.pdf");
}


TEST_CASE("path_from_qstring returns an empty path for an empty string")
{
    CHECK(path_from_qstring(QString()).empty());
    CHECK(path_from_qstring("").empty());
}


// QString::fromUtf8 is Qt's own decoder, so it gives the expected QString for
// each name.
TEST_CASE("to_qstring and path_from_qstring keep names in every script")
{
    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto expected = QString::fromUtf8(utf8_bytes(name));
        auto path = fs::path(std::u8string(name));

        CHECK(to_qstring(path) == expected);
        CHECK(path_from_qstring(expected).u8string() == name);
    }
}


// The tests below check the conversions against the file system as Qt sees it.
// QFileInfo and QDir are the trusted reference.
TEST_CASE("Qt finds the file to_qstring names, in every script")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto sub = directory.path() / fs::path(std::u8string(name) + u8" dir");
        REQUIRE(fs::create_directory(sub));
        auto file = sub / fs::path(std::u8string(name) + u8".pdf");
        write_file(file);

        auto info = QFileInfo(to_qstring(file));
        CHECK(info.exists());
        CHECK(info.isFile());
        CHECK(info.fileName() == QString::fromUtf8(utf8_bytes(name) + ".pdf"));
        CHECK(QFileInfo(to_qstring(sub)).isDir());
    }
}


TEST_CASE("path_from_qstring names the file Qt lists, in every script")
{
    temp_directory directory;
    REQUIRE_FALSE(directory.path().empty());

    for (const auto& [script, name] : unicode_names) {
        INFO(script);
        auto sub = directory.path() / fs::path(std::u8string(name) + u8" dir");
        REQUIRE(fs::create_directory(sub));
        auto file = sub / fs::path(std::u8string(name) + u8".pdf");
        write_file(file);

        auto listing = QDir(to_qstring(sub)).entryInfoList(QDir::Files);
        REQUIRE(listing.size() == 1);

        // absoluteFilePath is written with '/', as every name from Qt is.
        auto path = path_from_qstring(listing[0].absoluteFilePath());
        CHECK(file_exists(path));
        CHECK(canonical_path(path) == canonical_path(file));
        CHECK(path.filename().u8string() == std::u8string(name) + u8".pdf");
    }
}
