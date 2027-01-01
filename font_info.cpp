#include "font_info.h"
#include "file_utils.h"
#include "logger.h"
#include "qt_utils.h"
#include <Windows.h>
#include <ShlObj.h>
#include <filesystem>
#include <algorithm>
#include <QString>

using namespace std;
namespace fs = std::filesystem;


float next_standard_font_size(float current, bool larger)
{
    auto begin = standard_font_sizes.begin();
    auto end = standard_font_sizes.end();
    if (larger) {
        // First entry strictly greater than current.
        auto it = upper_bound(begin, end, current);
        return (it == end) ? *(end - 1) : *it;
    } else {
        // Largest entry strictly less than current.
        auto it = lower_bound(begin, end, current);
        return (it == begin) ? *begin : *(it - 1);
    }
}

#pragma warning(push, 0)
#include <mupdf/fitz.h>
#pragma warning(pop)


QString pdf_font_to_qt_font(const string& pdf_font)
{
    if (pdf_font.starts_with("Courier") || pdf_font.starts_with("Cour"))
        return "Courier New";
    else if (pdf_font.starts_with("Helvetica") || pdf_font.starts_with("Helv"))
        return "Arial";
    else if (pdf_font.starts_with("Times") || pdf_font.starts_with("TiRo"))
        return "Times New Roman";
    else if (pdf_font == "Symbol")
        return "Symbol";
    else if (pdf_font == "ZapfDingbats")
        return "Wingdings";
    else
        return QString::fromStdString(pdf_font); // Unknown, use as is
}


string pdf_font_to_mupdf_font(const string& pdf_font)
{
    if (pdf_font.starts_with("Courier"))
        return "Cour";
    else if (pdf_font.starts_with("Helvetica"))
        return "Helv";
    else if (pdf_font.starts_with("Times"))
        return "TiRo";
    else if (pdf_font == "Symbol")
        return "Symb";
    else if (pdf_font == "ZapfDingbats")
        return "ZaDb";
    else
        return "Helv"; // Default fallback
}


string qt_font_to_pdf_font(const QString& qt_font, bool bold, bool italic)
{
    if (qt_font == "Courier New") {
        if (bold && italic)
            return "Courier-BoldOblique";
        if (bold)
            return "Courier-Bold";
        if (italic)
            return "Courier-Oblique";
        return "Courier";
    } else if (qt_font == "Arial") {
        if (bold && italic)
            return "Helvetica-BoldOblique";
        if (bold)
            return "Helvetica-Bold";
        if (italic)
            return "Helvetica-Oblique";
        return "Helvetica";
    } else if (qt_font == "Times New Roman") {
        if (bold && italic)
            return "Times-BoldItalic";
        if (bold)
            return "Times-Bold";
        if (italic)
            return "Times-Italic";
        return "Times-Roman";
    } else if (qt_font == "Symbol")
        return "Symbol";
    else if (qt_font == "Wingdings")
        return "ZapfDingbats";
    else
        return qt_font.toStdString();
}


// Search a single Fonts registry hive (HKLM = system, HKCU = per-user).
// HKCU entries typically store an absolute path; HKLM stores a bare filename
// to be resolved against the system Fonts directory.
static optional<fs::path> lookup_font_in_hive(HKEY hive, const string& font_family, const fs::path& system_fonts_dir)
{
    HKEY hkey;
    LONG result = RegOpenKeyExW(hive, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Fonts", 0, KEY_READ, &hkey);
    if (result != ERROR_SUCCESS)
        return nullopt;

    optional<fs::path> found_file;
    DWORD index = 0;
    wchar_t value_name[512];
    BYTE value_data[1024];

    QString search_family = QString::fromStdString(font_family);

    while (true) {
        DWORD name_size = sizeof(value_name) / sizeof(wchar_t);
        DWORD data_size = sizeof(value_data);
        DWORD type;

        result = RegEnumValueW(hkey, index, value_name, &name_size, nullptr, &type, value_data, &data_size);

        if (result == ERROR_NO_MORE_ITEMS)
            break;

        if (result != ERROR_SUCCESS || type != REG_SZ) {
            index++;
            continue;
        }

        QString reg_font_name = QString::fromWCharArray(value_name);

        // Registry string data need not end in a null, so its length comes from data_size. A stored null is dropped.
        auto file_length = static_cast<qsizetype>(data_size / sizeof(wchar_t));
        QString reg_font_file = QString::fromWCharArray(reinterpret_cast<const wchar_t*>(value_data), file_length);
        if (reg_font_file.endsWith(QChar(u'\0')))
            reg_font_file.chop(1);

        if (reg_font_name.contains(search_family, Qt::CaseInsensitive)) {
            auto candidate = path_from_qstring(reg_font_file);
            if (!candidate.is_absolute())
                candidate = system_fonts_dir / candidate;

            if (file_exists(candidate)) {
                found_file = candidate;
                break;
            }
        }

        index++;
    }

    RegCloseKey(hkey);
    return found_file;
}


optional<fs::path> lookup_font_file(const string& font_family)
{
    TRACE_FUNCTION_MSG("Looking up font: {}", font_family);

    wchar_t fonts_path[MAX_PATH];
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_FONTS, nullptr, 0, fonts_path))) {
        logger::error("Failed to get Windows Fonts directory");
        return nullopt;
    }

    fs::path fonts_dir(fonts_path);

    // System wide install first, then per user (no admin) install.
    if (auto f = lookup_font_in_hive(HKEY_LOCAL_MACHINE, font_family, fonts_dir))
        return f;
    if (auto f = lookup_font_in_hive(HKEY_CURRENT_USER, font_family, fonts_dir))
        return f;

    logger::warning("Font '{}' not found in Windows Registry", font_family);
    return nullopt;
}

string normalize_to_base14_font(const string& pdf_font_name)
{
    // Handle short MuPDF font names and map to proper Base-14 names. The style names of a family are tested before
    // the family prefix, which would also match them.
    if (pdf_font_name == "Helv-Bold" || pdf_font_name == "Helvetica-Bold")
        return "Helvetica-Bold";
    if (pdf_font_name == "Helv-Oblique" || pdf_font_name == "Helvetica-Oblique")
        return "Helvetica-Oblique";
    if (pdf_font_name == "Helv-BoldOblique" || pdf_font_name == "Helvetica-BoldOblique")
        return "Helvetica-BoldOblique";
    if (pdf_font_name == "Helv" || pdf_font_name.starts_with("Helvetica"))
        return "Helvetica";

    if (pdf_font_name == "Cour-Bold" || pdf_font_name == "Courier-Bold")
        return "Courier-Bold";
    if (pdf_font_name == "Cour-Oblique" || pdf_font_name == "Courier-Oblique")
        return "Courier-Oblique";
    if (pdf_font_name == "Cour-BoldOblique" || pdf_font_name == "Courier-BoldOblique")
        return "Courier-BoldOblique";
    if (pdf_font_name == "Cour" || pdf_font_name.starts_with("Courier"))
        return "Courier";

    if (pdf_font_name == "TiRo-Bold" || pdf_font_name == "Times-Bold")
        return "Times-Bold";
    if (pdf_font_name == "TiRo-Italic" || pdf_font_name == "Times-Italic")
        return "Times-Italic";
    if (pdf_font_name == "TiRo-BoldItalic" || pdf_font_name == "Times-BoldItalic")
        return "Times-BoldItalic";
    if (pdf_font_name == "TiRo" || pdf_font_name.starts_with("Times"))
        return "Times-Roman";

    if (pdf_font_name == "Symb" || pdf_font_name == "Symbol")
        return "Symbol";
    if (pdf_font_name == "ZaDb" || pdf_font_name == "ZapfDingbats")
        return "ZapfDingbats";

    // Default to Helvetica for unknown fonts
    return "Helvetica";
}

float text_width(const string& pdf_font_name, float font_size, const string& text)
{
    string base14_name = normalize_to_base14_font(pdf_font_name);
    fz_context* ctx = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
    if (!ctx) {
        logger::error("text_width: failed to create context");
        return 0.0f;
    }

    float width = 0.0f;
    fz_font* font = nullptr;

    fz_try(ctx)
    {
        font = fz_new_base14_font(ctx, base14_name.c_str());
        if (!font) {
            logger::error("text_width: failed to load font '{}'", base14_name);
        } else {
            // Measure each UTF-8 character. fz_advance_glyph returns width in em units (1.0 = font_size)
            const char* s = text.c_str();
            while (*s) {
                int rune = 0;
                s += fz_chartorune(&rune, s);
                int glyph = fz_encode_character(ctx, font, rune);
                width += fz_advance_glyph(ctx, font, glyph, 0);
            }
            // Scale by font size to get points
            width *= font_size;
        }
    }
    fz_always(ctx)
    {
        if (font)
            fz_drop_font(ctx, font);
    }
    fz_catch(ctx)
    {
        logger::error("text_width: exception measuring text");
    }

    fz_drop_context(ctx);
    return width;
}

float text_height(const string& pdf_font_name, float font_size)
{
    string base14_name = normalize_to_base14_font(pdf_font_name);
    fz_context* ctx = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
    if (!ctx) {
        logger::error("text_height: failed to create context");
        return font_size; // Fallback
    }

    float height = font_size; // Fallback
    fz_font* font = nullptr;

    fz_try(ctx)
    {
        font = fz_new_base14_font(ctx, base14_name.c_str());
        if (!font) {
            logger::error("text_height: failed to load font '{}'", base14_name);
        } else {
            // ascender and descender are in em units
            // Note: descender is typically negative
            float ascender = fz_font_ascender(ctx, font);
            float descender = fz_font_descender(ctx, font);
            height = (ascender - descender) * font_size;
        }
    }
    fz_always(ctx)
    {
        if (font)
            fz_drop_font(ctx, font);
    }
    fz_catch(ctx)
    {
        logger::error("text_height: exception getting font metrics");
    }

    fz_drop_context(ctx);
    return height;
}

float font_ascent(const string& pdf_font_name, float font_size)
{
    string base14_name = normalize_to_base14_font(pdf_font_name);
    fz_context* ctx = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
    if (!ctx) {
        logger::error("font_ascent: failed to create context");
        return font_size * 0.8f; // Reasonable fallback
    }

    float ascent = font_size * 0.8f;
    fz_font* font = nullptr;

    fz_try(ctx)
    {
        font = fz_new_base14_font(ctx, base14_name.c_str());
        if (!font) {
            logger::error("font_ascent: failed to load font '{}'", base14_name);
        } else {
            ascent = fz_font_ascender(ctx, font) * font_size;
        }
    }
    fz_always(ctx)
    {
        if (font)
            fz_drop_font(ctx, font);
    }
    fz_catch(ctx)
    {
        logger::error("font_ascent: exception getting font metrics");
    }

    fz_drop_context(ctx);
    return ascent;
}

float font_descent(const string& pdf_font_name, float font_size)
{
    string base14_name = normalize_to_base14_font(pdf_font_name);
    fz_context* ctx = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
    if (!ctx) {
        logger::error("font_descent: failed to create context");
        return font_size * 0.2f; // Reasonable fallback
    }

    float descent = font_size * 0.2f;
    fz_font* font = nullptr;

    fz_try(ctx)
    {
        font = fz_new_base14_font(ctx, base14_name.c_str());
        if (!font) {
            logger::error("font_descent: failed to load font '{}'", base14_name);
        } else {
            // descender is negative in MuPDF, return as positive
            descent = -fz_font_descender(ctx, font) * font_size;
        }
    }
    fz_always(ctx)
    {
        if (font)
            fz_drop_font(ctx, font);
    }
    fz_catch(ctx)
    {
        logger::error("font_descent: exception getting font metrics");
    }

    fz_drop_context(ctx);
    return descent;
}
