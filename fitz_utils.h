#pragma once

#pragma warning(push, 0)
#include <mupdf/fitz.h>
#pragma warning(pop)
#include <utility>
#include <string>
#include <vector>
#include <QImage>
#include "bookmark.h"
#include <filesystem>


struct pdf_document;
struct pdf_obj;

// cannot have constructor/destructor or unique_ptr, because being used inside __try
struct PixmapData {
    fz_context* ctx;
    fz_pixmap* data;
    int width;
    int height;
    int stride;
    int depth; // bytes per pixel
    int size;
    bool success;

    // The SEH exception code render_page_seh caught, or 0. Logged by the caller, because a function with __try
    // cannot hold the objects the logger creates.
    unsigned long seh_code;
};

std::pair<fz_context*, fz_document*> open_fitz(const std::filesystem::path& filename);
void close_fitz(fz_context* ctx, fz_document* doc);

// Render a page from a document to a QPixmap.
QImage::Format image_format(const PixmapData& data);
PixmapData render_page_seh(fz_context* ctx, fz_document* doc, int page_num, int dpi);


enum class BookmarkResult {
    Success,
    ContextCreationFailed,
    DocumentOpenFailed,
    NotPdfDocument,
    NoDocumentRoot,
    SaveFailed,
    MuPdfException
};

BookmarkResult add_bookmarks_to_pdf(const std::filesystem::path& pdf_filename, const std::vector<Bookmark>& bookmarks);


enum class TextResult {
    Success,
    ContextCreationFailed,
    DocumentOpenFailed,
    NotPdfDocument,
    PageNotFound,
    SaveFailed,
    MuPdfException
};

TextResult add_text_to_pdf(const std::filesystem::path& pdf_filename,
                           const std::string& text,
                           int page_num, // 1-based
                           float x,
                           float y, // in PDF points, (0,0) = bottom left
                           float font_size,
                           const std::string& font_name,
                           int r,
                           int g,
                           int b);

// Encode a single Unicode codepoint as UTF-8. Used for SMuFL PUA codepoints.
std::string codepoint_to_utf8(int codepoint);

// Measure a single glyph's advance width and total ink height in points,
// loading the font from disk on demand. Used to size music symbol annotations
// before placement so the on page rect matches what we draw.
struct GlyphMetrics {
    float width;
    float height;
    float ascent;
    float descent;
};
GlyphMetrics
measure_glyph(const std::filesystem::path& font_file, const std::string& font_family, int codepoint, float font_size);

// Measures a glyph of the font a music symbol in the PDF is drawn with: the copy of font_family that an existing
// symbol embeds, or the installed font_file when no symbol embeds one. Use this, not the font_file overload, to size
// a symbol for that PDF.
GlyphMetrics measure_glyph(const std::filesystem::path& pdf_filename,
                           const std::filesystem::path& font_file,
                           const std::string& font_family,
                           int codepoint,
                           float font_size);

// The same, for a PDF that is already open.
GlyphMetrics measure_glyph(fz_context* ctx,
                           pdf_document* pdf,
                           const std::filesystem::path& font_file,
                           const std::string& font_family,
                           int codepoint,
                           float font_size);

// True when annot is a FreeText annotation that add_freetext_with_custom_font wrote with font_family: the font its
// /DA names is, in its appearance, an embedded CID font of that family.
bool annotation_uses_cid_font(fz_context* ctx, pdf_obj* annot, const std::string& font_family);

// Add a FreeText annotation that uses an embedded CID font (e.g. Bravura SMuFL).
// MuPDF's own appearance writer hardcodes Base-14 fonts and silently rewrites
// unknown DA font names to Helvetica (see pdf-appearance.c full_font_name()).
// We bypass that by building the appearance stream by hand as a Form XObject
// whose /Resources carry the embedded font, then injecting it via
// pdf_set_annot_appearance. MuPDF marks the annotation as resynthesised and
// won't regenerate over our stream.
TextResult add_freetext_with_custom_font(const std::filesystem::path& pdf_filename,
                                         const std::string& text,
                                         int page_num, // 1-based
                                         float x,
                                         float y, // PDF points, (0,0) = bottom left, lower left of rect
                                         float width,
                                         float height,
                                         float font_size,
                                         const std::string& font_family,
                                         const std::filesystem::path& font_file, // TTF/OTF
                                         int r,
                                         int g,
                                         int b);

QImage qimage_from_pixmapdata(const PixmapData& data);
QImage render_page(fz_context* ctx, fz_document* doc, int page_num, int dpi);
