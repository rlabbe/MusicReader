#pragma once

// File names in many scripts, for tests of every place a file name is
// converted. Apart from the first, no name can be written in the ANSI code page
// of a Western European Windows install, so a conversion through that code page
// damages it. The names hold no character Windows forbids in a file name.

#include <string>
#include <string_view>

struct unicode_name {
    const char* script;      // shown by doctest when a check fails
    std::u8string_view name; // UTF-8
};

inline constexpr unicode_name unicode_names[] = {
    {                  "Latin with accents",                          u8"\u00c9tude \u00e0 la fran\u00e7aise"},
    {                             "Chinese",                                                 u8"\u4e50\u8c31"},
    {                       "Japanese kana",                        u8"\u304c\u304f\u3075 \u30b9\u30b3\u30a2"},
    {                      "Japanese kanji",                                                 u8"\u697d\u8b5c"},
    {                              "Korean",                                                 u8"\uc545\ubcf4"},
    {                            "Cyrillic",                                     u8"\u041d\u043e\u0442\u044b"},
    {                               "Greek", u8"\u03a0\u03b1\u03c1\u03c4\u03b9\u03c4\u03bf\u03cd\u03c1\u03b1"},
    {               "Arabic, right to left",                                     u8"\u0646\u0648\u062a\u0629"},
    {               "Hebrew, right to left",                               u8"\u05ea\u05d5\u05d5\u05d9\u05dd"},
    {         "Devanagari, combining marks",                               u8"\u0938\u0902\u0917\u0940\u0924"},
    {               "Thai, combining marks",                                     u8"\u0e42\u0e19\u0e49\u0e15"},
    {"Outside the Basic Multilingual Plane",                                        u8"\U0001D11E \U0001F3B5"},
    {                       "Mixed scripts",                         u8"Bach \u5df4\u8d6b \u0411\u0430\u0445"},
};


// The UTF-8 bytes of text, as a std::string holds them in JSON and .mrb files.
inline std::string utf8_bytes(std::u8string_view text)
{
    return std::string(text.begin(), text.end());
}
