#include "fitz_utils.h"
#include <mutex>
#include <format>
#include <algorithm>
#include "file_utils.h"
#include "utils.h"

#pragma warning(push, 1)
#include <mupdf/pdf.h>
#pragma warning(pop)

#include "logger.h"
#pragma warning(disable : 4611) // disable warning about _setjump not working with c++ destructors

using namespace std;
namespace fs = std::filesystem;

// Global MuPDF locking setup
static mutex mupdf_mutexes[FZ_LOCK_MAX];


static void lock_mutex(void* user, int lock)
{
    static_cast<mutex*>(user)[lock].lock();
}


static void unlock_mutex(void* user, int lock)
{
    static_cast<mutex*>(user)[lock].unlock();
}


static fz_locks_context get_locks_context()
{
    static fz_locks_context locks = {.user = mupdf_mutexes, .lock = lock_mutex, .unlock = unlock_mutex};
    return locks;
}


PixmapData render_page_seh(fz_context* ctx, fz_document* doc, int page_num, int dpi)
{
    PixmapData result {.ctx = ctx,
                       .data = nullptr,
                       .width = 0,
                       .height = 0,
                       .stride = 0,
                       .depth = 0,
                       .size = 0,
                       .success = false,
                       .seh_code = 0};

    if (!ctx || !doc)
        return result;

    __try {
        fz_matrix transform = fz_scale(dpi / 72.0f, dpi / 72.0f);
        result.data = fz_new_pixmap_from_page_number(ctx, doc, page_num, transform, fz_device_rgb(ctx), 0);
        if (!result.data)
            return result;

        result.width = fz_pixmap_width(ctx, result.data);
        result.height = fz_pixmap_height(ctx, result.data);
        result.stride = fz_pixmap_stride(ctx, result.data);
        result.size = result.stride * result.height;
        result.depth = fz_pixmap_components(ctx, result.data);
        result.success = true;

    } __except (EXCEPTION_EXECUTE_HANDLER) {
        result.seh_code = GetExceptionCode();
    }

    return result;
}


void close_fitz(fz_context* ctx, fz_document* doc)
{
    if (!ctx)
        return;

    fz_flush_warnings(ctx);
    if (doc)
        fz_drop_document(ctx, doc);
    fz_drop_context(ctx);
}


pair<fz_context*, fz_document*> open_fitz(const fs::path& filename)
{
    auto utf8_filename = path_to_utf8(filename);
    fz_locks_context locks = get_locks_context();
    fz_context* ctx = fz_new_context(nullptr, &locks, FZ_STORE_DEFAULT);
    if (!ctx) {
        logger::error("Cannot create a MuPDF context to open {}", utf8_filename);
        return {nullptr, nullptr};
    }
    fz_try(ctx)
    {
        // Pages are now rendered at the size they are displayed at, so nothing
        // smooths the raster afterwards; the rasterizer has to do it.
        fz_set_aa_level(ctx, 8);
        fz_register_document_handlers(ctx);
    }
    fz_catch(ctx)
    {
        // The message is stored in the context, so it is logged before the context is dropped.
        logger::error("Cannot set up MuPDF to open {}: {}", utf8_filename, fz_caught_message(ctx));
        close_fitz(ctx, nullptr);
        return {nullptr, nullptr};
    }
    fz_document* doc = nullptr;
    fz_try(ctx)
    {
        doc = fz_open_document(ctx, utf8_filename.c_str());
    }
    fz_catch(ctx)
    {
        logger::error("Cannot open {}: {}", utf8_filename, fz_caught_message(ctx));
        close_fitz(ctx, doc);
        return {nullptr, nullptr};
    }
    return {ctx, doc};
}


QImage::Format image_format(const PixmapData& data)
{
    if (!data.success || !data.data)
        return QImage::Format_Invalid;

    // Handle RGBA directly
    if (data.depth == 4)
        return QImage::Format_RGBA8888;

    unsigned char* samples = fz_pixmap_samples(data.ctx, data.data);

    // Already grayscale
    if (data.depth == 1) {
        for (int y = 0; y < data.height; y++) {
            for (int x = 0; x < data.width; x++) {
                int offset = y * data.stride + x;
                unsigned char val = samples[offset];
                if (val != 0 && val != 255)
                    return QImage::Format_Grayscale8;
            }
        }
        return QImage::Format_Mono;
    }

    // RGB format
    if (data.depth == 3) {
        bool is_mono = true;

        for (int y = 0; y < data.height; y++) {
            for (int x = 0; x < data.width; x++) {
                int offset = y * data.stride + x * 3;
                unsigned char r = samples[offset];
                unsigned char g = samples[offset + 1];
                unsigned char b = samples[offset + 2];

                // Not grayscale. Return RGB immediately
                if (r != g || g != b)
                    return QImage::Format_RGB888;

                // Track if it's monochrome
                if (r != 0 && r != 255)
                    is_mono = false;
            }
        }

        // If we get here, it's grayscale. Check if mono
        return is_mono ? QImage::Format_Mono : QImage::Format_Grayscale8;
    }

    // Default case
    return QImage::Format_RGB888;
}


BookmarkResult add_bookmarks_to_pdf(const fs::path& pdf_filename, const vector<Bookmark>& bookmarks)
{
    fz_context* ctx = nullptr;
    fz_document* fz_doc = nullptr;
    pdf_document* pdf = nullptr;

    ctx = fz_new_context(nullptr, nullptr, FZ_STORE_UNLIMITED);
    if (!ctx)
        return BookmarkResult::ContextCreationFailed;

    fz_register_document_handlers(ctx);

    auto utf8_filename = path_to_utf8(pdf_filename);
    fz_try(ctx)
    {
        fz_doc = fz_open_document(ctx, utf8_filename.c_str());
        if (!fz_doc) {
            fz_drop_context(ctx);
            return BookmarkResult::DocumentOpenFailed;
        }

        pdf = pdf_specifics(ctx, fz_doc);
        if (!pdf) {
            fz_drop_document(ctx, fz_doc);
            fz_drop_context(ctx);
            return BookmarkResult::NotPdfDocument;
        }

        // Get document root
        pdf_obj* root = pdf_dict_get(ctx, pdf_trailer(ctx, pdf), PDF_NAME(Root));
        if (!root) {
            fz_drop_document(ctx, fz_doc);
            fz_drop_context(ctx);
            return BookmarkResult::NoDocumentRoot;
        }

        // Remove existing outline if it exists
        pdf_obj* existing_outlines = pdf_dict_get(ctx, root, PDF_NAME(Outlines));
        if (existing_outlines)
            pdf_dict_del(ctx, root, PDF_NAME(Outlines));

        // If not empty vector, create new outline structure
        if (!bookmarks.empty()) {
            pdf_obj* outlines_dict = pdf_new_dict(ctx, pdf, 3);
            pdf_obj* outlines = pdf_add_object(ctx, pdf, outlines_dict);
            pdf_drop_obj(ctx, outlines_dict);

            pdf_dict_put(ctx, root, PDF_NAME(Outlines), outlines);
            pdf_dict_put(ctx, outlines, PDF_NAME(Type), PDF_NAME(Outlines));

            // Recursive function to create bookmark items
            function<pdf_obj*(const vector<Bookmark>&, pdf_obj*)> create_bookmarks = [&](const vector<Bookmark>& bmarks,
                                                                                         pdf_obj* parent) -> pdf_obj* {
                pdf_obj* first = nullptr;
                pdf_obj* last = nullptr;
                int count = 0;

                for (const auto& bookmark : bmarks) {
                    // Create bookmark item as indirect object
                    pdf_obj* item_dict = pdf_new_dict(ctx, pdf, 6);
                    pdf_obj* item = pdf_add_object(ctx, pdf, item_dict);
                    pdf_drop_obj(ctx, item_dict);

                    // Set title
                    pdf_dict_put_text_string(ctx, item, PDF_NAME(Title), bookmark.title_.c_str());

                    // Set destination if page number exists
                    if (bookmark.page_num_.has_value()) {
                        pdf_obj* dest_array = pdf_new_array(ctx, pdf, 2);
                        pdf_obj* page_ref = pdf_lookup_page_obj(ctx, pdf, bookmark.page_num_.value() - 1);
                        if (page_ref) {
                            pdf_array_push(ctx, dest_array, page_ref);
                            pdf_array_push(ctx, dest_array, PDF_NAME(Fit));
                            pdf_dict_put(ctx, item, PDF_NAME(Dest), dest_array);
                        }
                        pdf_drop_obj(ctx, dest_array);
                    }

                    // Set parent
                    pdf_dict_put(ctx, item, PDF_NAME(Parent), parent);

                    // Handle children
                    if (!bookmark.children_.empty()) {
                        pdf_obj* child_first = create_bookmarks(bookmark.children_, item);
                        if (child_first) {
                            pdf_dict_put(ctx, item, PDF_NAME(First), child_first);
                            // Find last child
                            pdf_obj* child_last = child_first;
                            while (pdf_dict_get(ctx, child_last, PDF_NAME(Next))) {
                                child_last = pdf_dict_get(ctx, child_last, PDF_NAME(Next));
                            }
                            pdf_dict_put(ctx, item, PDF_NAME(Last), child_last);
                            pdf_dict_put_int(ctx, item, PDF_NAME(Count), static_cast<int>(bookmark.children_.size()));
                        }
                    }

                    // Link siblings
                    if (!first) {
                        first = item;
                    } else {
                        pdf_dict_put(ctx, last, PDF_NAME(Next), item);
                        pdf_dict_put(ctx, item, PDF_NAME(Prev), last);
                    }
                    last = item;
                    count++;
                }

                // Update parent's count
                if (first) {
                    pdf_dict_put_int(ctx, parent, PDF_NAME(Count), count);
                }

                return first;
            };

            // Create all bookmarks
            pdf_obj* first_bookmark = create_bookmarks(bookmarks, outlines);
            if (first_bookmark) {
                pdf_dict_put(ctx, outlines, PDF_NAME(First), first_bookmark);

                // Find last top level bookmark
                pdf_obj* last_bookmark = first_bookmark;
                while (pdf_dict_get(ctx, last_bookmark, PDF_NAME(Next))) {
                    last_bookmark = pdf_dict_get(ctx, last_bookmark, PDF_NAME(Next));
                }
                pdf_dict_put(ctx, outlines, PDF_NAME(Last), last_bookmark);
            }
        }

        // Save document incrementally
        pdf_write_options opts = pdf_default_write_options;
        opts.do_incremental = 1;
        pdf_save_document(ctx, pdf, utf8_filename.c_str(), &opts);
    }
    fz_catch(ctx)
    {
        logger::error("MuPDF exception in add_bookmarks_to_pdf: {}", fz_caught_message(ctx));
        if (fz_doc)
            fz_drop_document(ctx, fz_doc);
        fz_drop_context(ctx);
        return BookmarkResult::MuPdfException;
    }

    if (fz_doc)
        fz_drop_document(ctx, fz_doc);
    fz_drop_context(ctx);
    return BookmarkResult::Success;
}

TextResult add_text_to_pdf(const fs::path& pdf_filename,
                           const string& text,
                           int page_num,
                           float x,
                           float y,
                           float font_size,
                           const string& font_name,
                           int r,
                           int g,
                           int b)
{
    fz_context* ctx = nullptr;
    fz_document* fz_doc = nullptr;
    pdf_document* pdf = nullptr;

    ctx = fz_new_context(nullptr, nullptr, FZ_STORE_UNLIMITED);
    if (!ctx) {
        logger::error("Failed to create MuPDF context");
        return TextResult::ContextCreationFailed;
    }
    fz_set_aa_level(ctx, 0);

    fz_register_document_handlers(ctx);

    // Open document
    auto utf8_filename = path_to_utf8(pdf_filename);
    auto document_name = path_to_utf8(pdf_filename.filename()); // for log messages
    fz_try(ctx)
    {
        fz_doc = fz_open_document(ctx, utf8_filename.c_str());
    }
    fz_catch(ctx)
    {
        logger::error("Failed to open PDF document '{}': {}", document_name, fz_caught_message(ctx));
        fz_drop_context(ctx);
        return TextResult::DocumentOpenFailed;
    }

    if (!fz_doc) {
        logger::error("Document handle is null after opening '{}'", document_name);
        fz_drop_context(ctx);
        return TextResult::DocumentOpenFailed;
    }

    // Get PDF specifics
    fz_try(ctx)
    {
        pdf = pdf_specifics(ctx, fz_doc);
    }
    fz_catch(ctx)
    {
        logger::error("Failed to get PDF specifics for '{}': {}", document_name, fz_caught_message(ctx));
        fz_drop_document(ctx, fz_doc);
        fz_drop_context(ctx);
        return TextResult::MuPdfException;
    }

    if (!pdf) {
        logger::error("Document '{}' is not a valid PDF", document_name);
        fz_drop_document(ctx, fz_doc);
        fz_drop_context(ctx);
        return TextResult::NotPdfDocument;
    }

    // Check page count and validate page number
    int page_count = 0;
    fz_try(ctx)
    {
        page_count = fz_count_pages(ctx, fz_doc);
    }
    fz_catch(ctx)
    {
        logger::error("Failed to count pages in '{}': {}", document_name, fz_caught_message(ctx));
        fz_drop_document(ctx, fz_doc);
        fz_drop_context(ctx);
        return TextResult::MuPdfException;
    }

    if (page_num < 1 || page_num > page_count) {
        logger::error("Page {} not found in '{}' (document has {} pages)", page_num, document_name, page_count);
        fz_drop_document(ctx, fz_doc);
        fz_drop_context(ctx);
        return TextResult::PageNotFound;
    }

    // Get page object
    pdf_obj* page_obj = nullptr;
    fz_try(ctx)
    {
        page_obj = pdf_lookup_page_obj(ctx, pdf, page_num - 1);
    }
    fz_catch(ctx)
    {
        logger::error("Failed to lookup page {} in '{}': {}", page_num, document_name, fz_caught_message(ctx));
        fz_drop_document(ctx, fz_doc);
        fz_drop_context(ctx);
        return TextResult::MuPdfException;
    }

    if (!page_obj) {
        logger::error("Page object {} is null in '{}'", page_num, document_name);
        fz_drop_document(ctx, fz_doc);
        fz_drop_context(ctx);
        return TextResult::PageNotFound;
    }

    // Create and configure annotation
    fz_try(ctx)
    {
        // Create annotation dictionary
        pdf_obj* annot_dict = pdf_new_dict(ctx, pdf, 10);
        pdf_obj* annot = pdf_add_object(ctx, pdf, annot_dict);
        pdf_drop_obj(ctx, annot_dict);

        // Set required annotation properties
        pdf_dict_put(ctx, annot, PDF_NAME(Type), PDF_NAME(Annot));
        pdf_dict_put(ctx, annot, PDF_NAME(Subtype), PDF_NAME(FreeText));

        // Set rectangle
        float width = font_size * text.length() * 0.6f;
        float height = font_size * 1.2f;
        pdf_obj* rect = pdf_new_array(ctx, pdf, 4);
        pdf_array_push_real(ctx, rect, x);
        pdf_array_push_real(ctx, rect, y);
        pdf_array_push_real(ctx, rect, x + width);
        pdf_array_push_real(ctx, rect, y + height);
        pdf_dict_put(ctx, annot, PDF_NAME(Rect), rect);
        pdf_drop_obj(ctx, rect);

        // Set content
        pdf_dict_put_text_string(ctx, annot, PDF_NAME(Contents), text.c_str());

        // Set page reference
        pdf_dict_put(ctx, annot, PDF_NAME(P), page_obj);

        // Set flags (print flag)
        pdf_dict_put_int(ctx, annot, PDF_NAME(F), 4);

        // Remove the C (color) property to avoid background color
        // The text color will be set in the DA string instead

        // Create default appearance string with text color only
        string da =
            format("/{} {:.1f} Tf {:.3f} {:.3f} {:.3f} rg", font_name, font_size, r / 255.0f, g / 255.0f, b / 255.0f);
        pdf_dict_put_text_string(ctx, annot, PDF_NAME(DA), da.c_str());

        // Set quadding (text alignment). 0 = left, 1 = center, 2 = right
        pdf_dict_put_int(ctx, annot, PDF_NAME(Q), 0);

        // Add border style to make background transparent
        pdf_obj* bs_dict = pdf_new_dict(ctx, pdf, 2);
        pdf_dict_put_int(ctx, bs_dict, PDF_NAME(W), 0); // Border width 0
        pdf_dict_put(ctx, annot, PDF_NAME(BS), bs_dict);
        pdf_drop_obj(ctx, bs_dict);

        // Add annotation to page annotations array
        pdf_obj* annots = pdf_dict_get(ctx, page_obj, PDF_NAME(Annots));
        if (!annots) {
            annots = pdf_new_array(ctx, pdf, 1);
            pdf_dict_put(ctx, page_obj, PDF_NAME(Annots), annots);
        }
        pdf_array_push(ctx, annots, annot);

        // Save document incrementally
        pdf_write_options opts = pdf_default_write_options;
        opts.do_incremental = 1;
        pdf_save_document(ctx, pdf, utf8_filename.c_str(), &opts);
    }
    fz_catch(ctx)
    {
        logger::error("Failed to add text annotation '{}' to page {} of '{}': {}", text, page_num, document_name,
                      fz_caught_message(ctx));
        fz_drop_document(ctx, fz_doc);
        fz_drop_context(ctx);
        return TextResult::MuPdfException;
    }

    logger::info("Successfully added text '{}' to page {} of '{}'", text, page_num, document_name);
    fz_drop_document(ctx, fz_doc);
    fz_drop_context(ctx);
    return TextResult::Success;
}


string codepoint_to_utf8(int cp)
{
    string s;
    if (cp < 0x80) {
        s.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        s.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        s.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        s.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        s.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    return s;
}


// The font key an annotation's /DA names, as in "/F1 12 Tf". Empty when /DA names none.
static string da_font_key(fz_context* ctx, pdf_obj* annot)
{
    string da = pdf_to_text_string(ctx, pdf_dict_get(ctx, annot, PDF_NAME(DA)));
    size_t start = da.find('/');
    if (start == string::npos)
        return {};
    size_t end = da.find_first_of(" /", start + 1);
    return da.substr(start + 1, end == string::npos ? string::npos : end - start - 1);
}


// The font an annotation's appearance stores under the key its /DA names, as the indirect reference stored there.
// Null when there is none.
static pdf_obj* annotation_font(fz_context* ctx, pdf_obj* annot)
{
    string key = da_font_key(ctx, annot);
    if (key.empty())
        return nullptr;
    pdf_obj* appearance = pdf_dict_get(ctx, pdf_dict_get(ctx, annot, PDF_NAME(AP)), PDF_NAME(N));
    pdf_obj* fonts = pdf_dict_get(ctx, pdf_dict_get(ctx, appearance, PDF_NAME(Resources)), PDF_NAME(Font));
    return pdf_dict_gets(ctx, fonts, key.c_str());
}


static bool is_cid_font(fz_context* ctx, pdf_obj* font, const string& font_family)
{
    return pdf_name_eq(ctx, pdf_dict_get(ctx, font, PDF_NAME(Subtype)), PDF_NAME(Type0)) &&
           font_family == pdf_to_name(ctx, pdf_dict_get(ctx, font, PDF_NAME(BaseFont)));
}


bool annotation_uses_cid_font(fz_context* ctx, pdf_obj* annot, const string& font_family)
{
    return is_cid_font(ctx, annotation_font(ctx, annot), font_family);
}


// Other programs rebuild a FreeText appearance from /DA, and they look up its font key in the document's AcroForm
// /DR font dictionary. This returns the first of F1, F2, ... that /DR does not hold for a different font, and stores
// font under it when /DR lacks it.
static string dr_font_key(fz_context* ctx, pdf_document* pdf, pdf_obj* font, const string& font_family)
{
    pdf_obj* root = pdf_dict_get(ctx, pdf_trailer(ctx, pdf), PDF_NAME(Root));
    pdf_obj* acro_form = pdf_dict_get(ctx, root, PDF_NAME(AcroForm));
    if (!acro_form) {
        // The specification requires /Fields in every AcroForm dictionary.
        acro_form = pdf_dict_put_dict(ctx, root, PDF_NAME(AcroForm), 2);
        pdf_obj* fields = pdf_new_array(ctx, pdf, 0);
        pdf_dict_put(ctx, acro_form, PDF_NAME(Fields), fields);
        pdf_drop_obj(ctx, fields);
    }
    pdf_obj* resources = pdf_dict_get(ctx, acro_form, PDF_NAME(DR));
    if (!resources)
        resources = pdf_dict_put_dict(ctx, acro_form, PDF_NAME(DR), 1);
    pdf_obj* fonts = pdf_dict_get(ctx, resources, PDF_NAME(Font));
    if (!fonts)
        fonts = pdf_dict_put_dict(ctx, resources, PDF_NAME(Font), 1);

    for (int n = 1;; ++n) {
        string key = format("F{}", n);
        pdf_obj* entry = pdf_dict_gets(ctx, fonts, key.c_str());
        if (!entry) {
            pdf_dict_puts(ctx, fonts, key.c_str(), font);
            return key;
        }
        if (is_cid_font(ctx, entry, font_family))
            return key;
    }
}


// pdf_add_cid_font embeds the whole font file again in every newly opened document, so each symbol would carry
// its own copy. This returns the copy an existing symbol already embeds, or null.
static pdf_obj* find_embedded_font(fz_context* ctx, pdf_document* pdf, const string& font_family)
{
    int page_count = pdf_count_pages(ctx, pdf);
    for (int i = 0; i < page_count; ++i) {
        pdf_obj* annots = pdf_dict_get(ctx, pdf_lookup_page_obj(ctx, pdf, i), PDF_NAME(Annots));
        int annot_count = pdf_array_len(ctx, annots);
        for (int j = 0; j < annot_count; ++j) {
            pdf_obj* font = annotation_font(ctx, pdf_array_get(ctx, annots, j));
            if (is_cid_font(ctx, font, font_family))
                return font;
        }
    }
    return nullptr;
}


// Loads the font file that a Type0 font object embeds. Null when it embeds none or the file cannot be loaded.
static fz_font* load_embedded_font(fz_context* ctx, pdf_obj* font, const string& font_family)
{
    pdf_obj* descendant = pdf_array_get(ctx, pdf_dict_get(ctx, font, PDF_NAME(DescendantFonts)), 0);
    pdf_obj* descriptor = pdf_dict_get(ctx, descendant, PDF_NAME(FontDescriptor));
    pdf_obj* font_file = pdf_dict_get(ctx, descriptor, PDF_NAME(FontFile3));
    if (!font_file)
        font_file = pdf_dict_get(ctx, descriptor, PDF_NAME(FontFile2));
    if (!font_file)
        return nullptr;

    fz_buffer* buffer = pdf_load_stream(ctx, font_file);
    fz_font* loaded = nullptr;
    fz_try(ctx)
    {
        loaded = fz_new_font_from_buffer(ctx, font_family.c_str(), buffer, 0, 1);
    }
    fz_always(ctx)
    {
        fz_drop_buffer(ctx, buffer);
    }
    fz_catch(ctx)
    {
        logger::warning("Cannot load the embedded {} font: {}", font_family, fz_caught_message(ctx));
        loaded = nullptr;
    }
    return loaded;
}


// The font a new music symbol in pdf is drawn with. Glyph indices are only valid for the font they came from, so
// when an existing symbol embeds a copy of font_family, the new symbol uses that copy, which is returned in
// embedded. Otherwise the font comes from the installed font_file and embedded is null.
static fz_font* load_symbol_font(fz_context* ctx,
                                 pdf_document* pdf,
                                 const string& font_family,
                                 const fs::path& font_file,
                                 pdf_obj** embedded)
{
    *embedded = find_embedded_font(ctx, pdf, font_family);
    if (*embedded) {
        if (fz_font* font = load_embedded_font(ctx, *embedded, font_family))
            return font;
        *embedded = nullptr;
    }
    return fz_new_font_from_file(ctx, font_family.c_str(), path_to_utf8(font_file).c_str(), 0, 1);
}


static GlyphMetrics glyph_metrics(fz_context* ctx, fz_font* font, int codepoint, float font_size)
{
    GlyphMetrics m {0.0f, 0.0f, 0.0f, 0.0f};
    int gid = fz_encode_character(ctx, font, codepoint);
    float advance = fz_advance_glyph(ctx, font, gid, 0);

    // Per-glyph ink box, not the whole font bbox. SMuFL fonts have a huge
    // font_bbox covering the largest possible glyph (8va lines, brackets);
    // a single flat or sharp occupies a tiny fraction of that.
    fz_rect gb = fz_bound_glyph(ctx, font, gid, fz_identity);
    m.width = advance * font_size;
    m.ascent = gb.y1 * font_size;
    m.descent = -gb.y0 * font_size;
    m.height = m.ascent + m.descent;
    return m;
}


GlyphMetrics measure_glyph(const fs::path& font_file, const string& font_family, int codepoint, float font_size)
{
    GlyphMetrics m {0.0f, 0.0f, 0.0f, 0.0f};

    fz_context* ctx = fz_new_context(nullptr, nullptr, FZ_STORE_UNLIMITED);
    if (!ctx)
        return m;

    fz_font* font = nullptr;
    auto utf8_font_file = path_to_utf8(font_file);
    fz_try(ctx)
    {
        font = fz_new_font_from_file(ctx, font_family.c_str(), utf8_font_file.c_str(), 0, 1);
        m = glyph_metrics(ctx, font, codepoint, font_size);
    }
    fz_catch(ctx)
    {
        logger::error("measure_glyph failed for U+{:04X} in '{}': {}", codepoint, font_family, fz_caught_message(ctx));
    }

    if (font)
        fz_drop_font(ctx, font);
    fz_drop_context(ctx);
    return m;
}


GlyphMetrics measure_glyph(fz_context* ctx,
                           pdf_document* pdf,
                           const fs::path& font_file,
                           const string& font_family,
                           int codepoint,
                           float font_size)
{
    GlyphMetrics m {0.0f, 0.0f, 0.0f, 0.0f};
    fz_font* font = nullptr;
    fz_try(ctx)
    {
        pdf_obj* embedded = nullptr;
        font = load_symbol_font(ctx, pdf, font_family, font_file, &embedded);
        m = glyph_metrics(ctx, font, codepoint, font_size);
    }
    fz_always(ctx)
    {
        fz_drop_font(ctx, font);
    }
    fz_catch(ctx)
    {
        logger::error("measure_glyph failed for U+{:04X} in '{}': {}", codepoint, font_family, fz_caught_message(ctx));
    }
    return m;
}


GlyphMetrics measure_glyph(const fs::path& pdf_filename,
                           const fs::path& font_file,
                           const string& font_family,
                           int codepoint,
                           float font_size)
{
    auto [ctx, doc] = open_fitz(pdf_filename);
    if (!ctx || !doc) {
        close_fitz(ctx, doc);
        return {0.0f, 0.0f, 0.0f, 0.0f};
    }

    pdf_document* pdf = pdf_specifics(ctx, doc);
    GlyphMetrics m = pdf ? measure_glyph(ctx, pdf, font_file, font_family, codepoint, font_size)
                         : GlyphMetrics {0.0f, 0.0f, 0.0f, 0.0f};
    close_fitz(ctx, doc);
    return m;
}


TextResult add_freetext_with_custom_font(const fs::path& pdf_filename,
                                         const string& text,
                                         int page_num,
                                         float x,
                                         float y,
                                         float width,
                                         float height,
                                         float font_size,
                                         const string& font_family,
                                         const fs::path& font_file,
                                         int r,
                                         int g,
                                         int b)
{
    fz_context* ctx = fz_new_context(nullptr, nullptr, FZ_STORE_UNLIMITED);
    if (!ctx)
        return TextResult::ContextCreationFailed;

    fz_register_document_handlers(ctx);

    fz_document* fz_doc = nullptr;
    pdf_document* pdf = nullptr;
    fz_font* fz_font_obj = nullptr;
    pdf_page* page = nullptr;
    pdf_annot* annot = nullptr;
    pdf_obj* res = nullptr;
    pdf_obj* added_font = nullptr;
    fz_buffer* buf = nullptr;

    auto utf8_filename = path_to_utf8(pdf_filename);
    auto document_name = path_to_utf8(pdf_filename.filename()); // for log messages

    fz_try(ctx)
    {
        fz_doc = fz_open_document(ctx, utf8_filename.c_str());
        pdf = pdf_specifics(ctx, fz_doc);
        if (!pdf)
            fz_throw(ctx, FZ_ERROR_ARGUMENT, "Not a PDF document");

        int page_count = fz_count_pages(ctx, fz_doc);
        if (page_num < 1 || page_num > page_count)
            fz_throw(ctx, FZ_ERROR_ARGUMENT, "Page not found");

        page = pdf_load_page(ctx, pdf, page_num - 1);

        pdf_obj* embedded_font = nullptr;
        fz_font_obj = load_symbol_font(ctx, pdf, font_family, font_file, &embedded_font);

        // The embedded font holds the whole font file and the glyph indices come from it, so one copy serves every
        // symbol.
        pdf_obj* font_ref = embedded_font;
        if (!font_ref) {
            added_font = pdf_add_cid_font(ctx, pdf, fz_font_obj);
            font_ref = added_font;
        }

        // /DA, the appearance stream and /DR all name the font with the same key.
        string font_key = dr_font_key(ctx, pdf, font_ref, font_family);

        // Form XObject's own resource dict carries the embedded CID font so
        // viewers that don't consult page /Resources for annotation APs still resolve it.
        res = pdf_new_dict(ctx, pdf, 1);
        pdf_obj* res_font = pdf_dict_put_dict(ctx, res, PDF_NAME(Font), 1);
        pdf_dict_puts(ctx, res_font, font_key.c_str(), font_ref);

        // SMuFL fonts have a huge bbox for the whole font. For tight rects (a single
        // sharp shouldn't be sized like an 8va bracket), walk the actual text
        // and union the per-glyph ink bounds.
        float ascent = 0.0f, descent = 0.0f;
        {
            const char* p = text.c_str();
            const char* end = p + text.size();
            bool any = false;
            while (p < end) {
                int rune = 0;
                int n = fz_chartorune(&rune, p);
                int gid = fz_encode_character(ctx, fz_font_obj, rune);
                fz_rect gb = fz_bound_glyph(ctx, fz_font_obj, gid, fz_identity);
                float a = gb.y1 * font_size;
                float d = -gb.y0 * font_size;
                if (!any) {
                    ascent = a;
                    descent = d;
                    any = true;
                } else {
                    ascent = max(ascent, a);
                    descent = max(descent, d);
                }
                p += n;
            }
        }
        float ink_height = ascent + descent;

        // Build the appearance stream. Origin (0,0) is bottom left of bbox;
        // baseline sits one descent above the bottom so descenders fit.
        buf = fz_new_buffer(ctx, 256);
        fz_append_string(ctx, buf, "q\n");
        fz_append_printf(ctx, buf, "%.3f %.3f %.3f rg\n", r / 255.0f, g / 255.0f, b / 255.0f);
        fz_append_string(ctx, buf, "BT\n");
        fz_append_printf(ctx, buf, "/%s %.2f Tf\n", font_key.c_str(), font_size);
        fz_append_printf(ctx, buf, "0 %.2f Td\n", descent);
        fz_append_string(ctx, buf, "<");
        const char* p = text.c_str();
        const char* end = p + text.size();
        while (p < end) {
            int rune = 0;
            int n = fz_chartorune(&rune, p);
            int gid = fz_encode_character(ctx, fz_font_obj, rune);
            // CID fonts use 2 byte glyph indices in show strings.
            fz_append_printf(ctx, buf, "%04x", gid);
            p += n;
        }
        fz_append_string(ctx, buf, "> Tj\n");
        fz_append_string(ctx, buf, "ET\n");
        fz_append_string(ctx, buf, "Q\n");

        // Expand the on page rect height to fit the font's ink box if the
        // caller's height is too small. Width is left to the caller.
        float final_height = max(height, ink_height);

        annot = pdf_create_annot(ctx, page, PDF_ANNOT_FREE_TEXT);
        fz_rect rect = fz_make_rect(x, y, x + width, y + final_height);
        pdf_set_annot_rect(ctx, annot, rect);
        pdf_set_annot_contents(ctx, annot, text.c_str());
        pdf_set_annot_border(ctx, annot, 0);

        // Write /DA so any future edit by Acrobat/Foxit has a font hint.
        // mupdf's own writer would map this back to Helvetica, but we override
        // its appearance below before that ever runs.
        string da =
            format("/{} {:.2f} Tf {:.3f} {:.3f} {:.3f} rg", font_key, font_size, r / 255.0f, g / 255.0f, b / 255.0f);
        pdf_dict_put_string(ctx, pdf_annot_obj(ctx, annot), PDF_NAME(DA), da.c_str(), da.size());

        // Inject our hand built form. mupdf calls pdf_set_annot_resynthesised
        // internally so its appearance writer leaves us alone.
        // Bbox must match the rect dimensions so the form maps 1:1 (no scaling).
        fz_rect bbox = fz_make_rect(0, 0, width, final_height);
        pdf_set_annot_appearance(ctx, annot, "N", nullptr, fz_identity, bbox, res, buf);

        pdf_write_options opts = pdf_default_write_options;
        opts.do_incremental = 1;

        // Without this the first symbol stores the whole font file uncompressed.
        opts.do_compress_fonts = 1;
        pdf_save_document(ctx, pdf, utf8_filename.c_str(), &opts);
    }
    fz_catch(ctx)
    {
        logger::error("Failed to add custom font annotation to '{}': {}", document_name, fz_caught_message(ctx));
        if (annot)
            pdf_drop_annot(ctx, annot);
        if (page)
            pdf_drop_page(ctx, page);
        if (res)
            pdf_drop_obj(ctx, res);
        if (added_font)
            pdf_drop_obj(ctx, added_font);
        if (buf)
            fz_drop_buffer(ctx, buf);
        if (fz_font_obj)
            fz_drop_font(ctx, fz_font_obj);
        if (fz_doc)
            fz_drop_document(ctx, fz_doc);
        fz_drop_context(ctx);
        return TextResult::MuPdfException;
    }

    if (annot)
        pdf_drop_annot(ctx, annot);
    if (page)
        pdf_drop_page(ctx, page);
    if (res)
        pdf_drop_obj(ctx, res);
    if (added_font)
        pdf_drop_obj(ctx, added_font);
    if (buf)
        fz_drop_buffer(ctx, buf);
    if (fz_font_obj)
        fz_drop_font(ctx, fz_font_obj);
    if (fz_doc)
        fz_drop_document(ctx, fz_doc);
    fz_drop_context(ctx);
    return TextResult::Success;
}


QImage qimage_from_pixmapdata(const PixmapData& data)
{
    unsigned char* samples = fz_pixmap_samples(data.ctx, data.data);

    // Determine the optimal format based on actual image content
    QImage::Format format = image_format(data);

    // Source is always RGB from mupdf, but we convert to grayscale if content is grayscale
    QImage source_img(samples, data.width, data.height, data.stride, QImage::Format_RGB888);

    if (format == QImage::Format_Grayscale8 || format == QImage::Format_Mono) {
        return source_img.convertToFormat(QImage::Format_Grayscale8);
    }

    return source_img.copy();
}


QImage render_page(fz_context* ctx, fz_document* doc, int page_num, int dpi)
{
    PixmapData data = render_page_seh(ctx, doc, page_num, dpi);
    if (!data.success) {
        if (data.seh_code)
            logger::error("Exception {:#010x} while rendering page {} at {} dpi", data.seh_code, page_num + 1, dpi);
        else
            logger::error("Rendering page {} at {} dpi produced no image", page_num + 1, dpi);
        return QImage();
    }

    QImage img = qimage_from_pixmapdata(data);
    fz_drop_pixmap(ctx, data.data);
    return img;
}


#ifdef MUSICREADER_TESTS
#include "tests/fitz_utils_test.cpp"
#endif
