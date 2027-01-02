#pragma once

#include <string>
#include "font_info.h"
#include "handle.h"

constexpr char32_t no_music_symbol = 0;


class Annotation {
public:
    Annotation(const std::string& text,
               int page_num,
               float x,
               float y,
               float width,
               float height,
               const FontInfo& font_info);

    Handle handle_;
    int page_num_;
    float x_, y_;
    std::string text_;
    FontInfo font_info_;
    float width_, height_;
    bool visible_ = true;

    // Music symbol annotations are placed/edited via the Bravura SMuFL path
    // (add_freetext_with_custom_font) rather than the standard Base-14 FreeText
    // writer. symbol_codepoint_ is the single SMuFL PUA codepoint (e.g. U+E262
    // for sharp). no_music_symbol for normal text annotations.
    bool is_music_symbol_ = false;
    char32_t symbol_ = no_music_symbol;

    // Top edge of the /Rect at the annotation's position in memory, in PDF Y-up
    // coordinates. For music symbols we hit test and draw the selection box
    // using this rect directly (same as Foxit/Acrobat) instead of synthesising
    // bounds from baseline + per-glyph metrics, which can diverge from the
    // saved /Rect across versions.
    float rect_top_pdf_ = 0.0f;

    // Left edge and top of the /Rect as the PDF file holds it, in PDF Y-up
    // coordinates. Document finds the annotation in the file by these. They
    // differ from x_ and rect_top_pdf_ while a move is not yet saved.
    float file_x_ = 0.0f;
    float file_rect_top_ = 0.0f;

    // True while the position in memory differs from the position in the file.
    bool is_moved() const { return x_ != file_x_ || rect_top_pdf_ != file_rect_top_; }

    // Records that the file holds the annotation at its position in memory.
    void set_file_position()
    {
        file_x_ = x_;
        file_rect_top_ = rect_top_pdf_;
    }
};
