#include "document.h"
#include <QGuiApplication>
#include <QScreen>
#include <QFont>
#include <QFontMetricsF>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <optional>
#include <qpainter.h>
#include <Windows.h>
#include <shlobj.h>
#include "logger.h"
#include "fitz_utils.h"
#include "annotation_coords.h"
#include "bookmark.h"
#include "document_info.h"
#include "file_utils.h"
#pragma warning(push, 1)
#include <mupdf/pdf.h>
#pragma warning(pop)
#include "exception_logger.h"
#include <fstream>
#include <qmessagebox.h>

using namespace std;
namespace fs = std::filesystem;


Document::Document(fs::path filename)
    : filename_(canonical_path(filename))
{
    TRACE_FUNCTION_MSG("{}", name());

    initialize_document();
}


Document::~Document()
{
    TRACE_FUNCTION_MSG("{}", name());

    if (is_temporary()) {
        fs::remove(filename_);
        return;
    }

    if (!modified_)
        return;

    // Wait for any in-progress save to complete before we save final state
    {
        unique_lock<mutex> lock(save_state_mutex_);
        save_cv_.wait(lock, [this]() {
            return !is_saving_;
        });
        being_destroyed_ = true;
    }
    // Lock released before save() to avoid deadlock (save() also acquires save_state_mutex_)

    // Do final save directly here since save() checks being_destroyed_ and would skip
    vector<Bookmark> bookmarks_copy;
    {
        lock_guard<recursive_mutex> lock(bookmark_mutex_);
        bookmarks_copy = bookmarks_;
    }

    add_bookmarks_to_pdf(filename_, bookmarks_copy);
    save_performance_data();
}


string Document::name() const
{
    return path_to_utf8(filename_.filename());
}


Page Document::get_page(int page_num, int width_px) const
{
    SAFE_METHOD;
    TRACE_FUNCTION_MSG("Requesting page {} of {}, width={}", page_num, name(), width_px);

    auto count = page_count();

    if (page_num < 1 || page_num > count) {
        // this should never happen
        logger::error(format("Invalid page number: {} for {}", page_num, name()));
        if (count == 0)
            return Page(page_num);
        else
            page_num = 1;
    }

    int dpi = render_dpi(page_num, width_px);

    auto [ctx, doc] = open_fitz(filename_);
    if (!ctx || !doc)
        return Page(page_num);

    QImage img;
    fz_try(ctx)
    {
        img = render_page(ctx, doc, page_num - 1, dpi);
    }
    fz_catch(ctx)
    {
        logger::error("MuPDF exception loading page {}: {}", page_num, fz_caught_message(ctx));
        close_fitz(ctx, doc);
        return Page(page_num);
    }

    close_fitz(ctx, doc);

    if (img.isNull())
        return Page(page_num);

    return Page(img, zoom_border(find_content_edges(img), img.width(), img.height()), page_num, false);
}


int Document::render_dpi(int page_num, int width_px) const
{
    float width_points = page_info_[page_num - 1].width_points;
    return static_cast<int>(static_cast<float>(width_px) * 72.0f / width_points + 0.5f);
}


void Document::initialize_document()
{
    SAFE_METHOD;
    TRACE_FUNCTION_MSG("Initializing {}", name());

    modified_ = false;

    // Opening for append writes nothing; it fails when this process cannot write the file.
    read_only_ = !ofstream(filename_, ios::app).is_open();

    auto [ctx, doc] = open_fitz(filename_);
    if (!ctx || !doc) {
        logger::error("Failed to open document: {}", name());
        return;
    }

    int total_pages = 0;

    fz_try(ctx)
    {
        total_pages = fz_count_pages(ctx, doc);
    }
    fz_catch(ctx)
    {
        logger::error("MuPDF exception while counting pages {}: {}", name(), fz_caught_message(ctx));
        total_pages = 0;
    }

    if (total_pages == 0) {
        logger::debug("Document has no pages: {}", name());
        close_fitz(ctx, doc);
        return;
    }

    fz_try(ctx)
    {
        fz_outline* outline = fz_load_outline(ctx, doc);
        if (outline)
            bookmarks_ = convert_outline_to_bookmarks(outline);
        fz_drop_outline(ctx, outline);
        annotations_ = load_annotations_from_pdf(ctx, doc);
    }
    fz_catch(ctx)
    {
        logger::error("MuPDF exception while loading bookmarks {}: {}", name(), string(fz_caught_message(ctx)));
        bookmarks_.clear();
        modified_ = !read_only_; // this will make it save the bookmarks changes at the end of this function
    }

    page_info_.resize(total_pages);
    for (int i = 0; i < total_pages; ++i) {
        fz_page* page = nullptr;
        fz_try(ctx)
        {
            page = fz_load_page(ctx, doc, i);
            fz_rect bounds = fz_bound_page(ctx, page);
            page_info_[i] = {i + 1, bounds.x1 - bounds.x0, bounds.y1 - bounds.y0};
            fz_drop_page(ctx, page);
        }
        fz_catch(ctx)
        {
            if (page)
                fz_drop_page(ctx, page);
            page_info_[i] = {i + 1, 612.0f, 792.0f}; // Default letter size
        }
    }

    close_fitz(ctx, doc);

    performance_data_ = document_info::read_performance(filename_);

    // If we got an exception loading bookmarks, we want to save the document without them.
    if (modified_)
        save();

    emit bookmarks_loaded();
}


pair<float, float> Document::get_page_dimensions_points(int page_num) const
{
    SAFE_METHOD;

    if (page_num < 1 || page_num > static_cast<int>(page_info_.size()))
        return {0.0f, 0.0f};

    const auto& info = page_info_[page_num - 1];
    return {info.width_points, info.height_points};
}


Bookmark* Document::find_bookmark(const Handle& handle)
{
    SAFE_METHOD;
    TRACE_CALL;

    for (auto& bookmark : bookmarks_) {
        if (bookmark.handle_ == handle)
            return &bookmark;
        auto child = bookmark.find(handle);
        if (child)
            return child;
    }
    return nullptr;
}


bool Document::reparent_bookmark(const Handle& handle, const Handle& new_parent_handle)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (read_only_)
        return false;

    lock_guard<recursive_mutex> lock(bookmark_mutex_);

    auto* found = find_bookmark(handle);
    if (!found)
        return false;

    push_undo();

    // Copied because the original is removed from the tree below
    Bookmark bookmark = *found;

    // Remove from current parent if it had one
    if (bookmark.parent_handle_) {
        auto* old_parent = find_bookmark(bookmark.parent_handle_);
        if (old_parent)
            old_parent->remove_child(bookmark.handle_);
    } else {
        auto it = remove_if(bookmarks_.begin(), bookmarks_.end(), [&](const Bookmark& b) {
            return b.handle_ == bookmark.handle_;
        });
        bookmarks_.erase(it, bookmarks_.end());
    }

    // Assign to new parent or move to top level
    if (new_parent_handle) {
        auto* new_parent = find_bookmark(new_parent_handle);
        if (!new_parent)
            return false;
        new_parent->add_child(bookmark);
        bookmark.parent_handle_ = new_parent_handle;
        sort(new_parent->children_.begin(), new_parent->children_.end(), bookmark_sort);
    } else {
        bookmark.parent_handle_.clear();
        bookmarks_.push_back(move(bookmark));
        sort(bookmarks_.begin(), bookmarks_.end(), bookmark_sort);
    }
    modified_ = true;
    return true;
}

bool Document::unindent_bookmark(const Handle& handle)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    lock_guard<recursive_mutex> lock(bookmark_mutex_);
    if (read_only_ || bookmarks_.empty())
        return false;

    auto bookmark_ptr = find_bookmark(handle);
    if (!bookmark_ptr)
        return false;

    // make a copy before we start deleting things!
    Bookmark bookmark = *bookmark_ptr;

    if (!bookmark.parent_handle_)
        return false; // Already top level, can't unindent

    push_undo();

    auto parent = find_bookmark(bookmark.parent_handle_);
    if (!parent)
        return false;

    // Remove the bookmark from its current parent
    if (!parent->remove_child(handle))
        return false;

    // Unindent means: become a sibling of your current parent
    // So new parent is your current parent's parent
    Handle new_parent_handle = parent->parent_handle_;
    bookmark.parent_handle_ = new_parent_handle;

    if (new_parent_handle) {
        // Insert as child of grandparent, right after current parent
        auto* grandparent = find_bookmark(new_parent_handle);
        if (!grandparent)
            return false;

        auto parent_it = find_if(grandparent->children_.begin(), grandparent->children_.end(), [&](const Bookmark& b) {
            return b.handle_ == parent->handle_;
        });

        if (parent_it != grandparent->children_.end())
            grandparent->children_.insert(parent_it + 1, bookmark);
        else
            grandparent->children_.push_back(bookmark);
    } else {
        // Parent was top level, so insert at top level right after parent
        auto parent_it = find_if(bookmarks_.begin(), bookmarks_.end(), [&](const Bookmark& b) {
            return b.handle_ == parent->handle_;
        });

        if (parent_it != bookmarks_.end())
            bookmarks_.insert(parent_it + 1, bookmark);
        else
            bookmarks_.push_back(bookmark);
    }

    modified_ = true;
    return true;
}

bool Document::rename_bookmark(const Handle& handle, const string& title)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    lock_guard<recursive_mutex> lock(bookmark_mutex_);
    if (read_only_ || bookmarks_.empty())
        return false;

    auto bookmark = find_bookmark(handle);
    if (bookmark && bookmark->title_ != title) {
        push_undo();
        bookmark->title_ = title;
        modified_ = true;
        return true;
    }
    return false;
}


bool Document::remove_bookmark(const Handle& handle)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    lock_guard<recursive_mutex> lock(bookmark_mutex_);
    if (read_only_ || bookmarks_.empty())
        return false;

    for (auto it = bookmarks_.begin(); it != bookmarks_.end(); ++it) {
        if (it->handle_ == handle) {
            push_undo();
            bookmarks_.erase(it);
            modified_ = true;
            return true;
        }
        if (it->remove_child(handle)) {
            push_undo();
            modified_ = true;
            return true;
        }
    }
    return false;
}


pair<Handle, bool> Document::add_bookmark(const string& title, int page_num)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (read_only_)
        return {Handle(), false};

    push_undo();

    Bookmark new_bookmark(title, page_num);

    // Find deepest appropriate parent in hierarchy
    Handle best_parent = find_deepest_parent_for_page(page_num, bookmarks_);

    if (best_parent) {
        new_bookmark.parent_handle_ = best_parent;
        auto parent = find_bookmark(best_parent);
        auto insert_pos = upper_bound(parent->children_.begin(), parent->children_.end(), new_bookmark, bookmark_sort);
        parent->children_.insert(insert_pos, new_bookmark);
    } else {
        // Add to top level
        auto insert_pos = upper_bound(bookmarks_.begin(), bookmarks_.end(), new_bookmark, bookmark_sort);
        bookmarks_.insert(insert_pos, new_bookmark);
    }

    modified_ = true;
    return {new_bookmark.handle_, true};
}

Handle Document::find_deepest_parent_for_page(int page_num, const vector<Bookmark>& bookmarks)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    // Flatten all bookmarks into page order with their parents
    vector<pair<int, Handle>> flattened;
    flatten_bookmarks(bookmarks, Handle(), flattened);

    // Find where page_num fits in the sequence
    for (const auto& [page, parent] : flattened) {
        if (page >= page_num) {
            // Found first bookmark with page >= page_num
            // New bookmark should have same parent
            return parent;
        }
    }

    // Page number is higher than all existing bookmarks
    // Use same parent as last bookmark, or top level if empty
    if (!flattened.empty())
        return flattened.back().second;

    return Handle(); // Top level
}


bool Document::save()
{
    SAFE_METHOD;

    // Don't allow save if we're being destroyed or not modified
    if (being_destroyed_ || !modified_)
        return true;

    {
        lock_guard<mutex> lock(save_state_mutex_);
        if (is_saving_ || !modified_)
            return true;
        is_saving_ = true;
    }
    TRACE_FUNCTION;

    vector<Bookmark> bookmarks_copy;
    {
        lock_guard<recursive_mutex> lock(bookmark_mutex_);
        bookmarks_copy = bookmarks_;
        modified_ = false;
    }

    BookmarkResult bookmark_result = add_bookmarks_to_pdf(filename_, bookmarks_copy);
    bool success = (bookmark_result == BookmarkResult::Success);

    if (!success) {
        logger::error("Failed to save bookmarks to {}: error code {}", name(), static_cast<int>(bookmark_result));
    }

    // Save performance data (independent of PDF save success)
    save_performance_data();

    if (!success) {
        // Restore modified state if save failed
        lock_guard<recursive_mutex> lock(bookmark_mutex_);
        modified_ = true;
    }

    {
        lock_guard<mutex> lock(save_state_mutex_);
        is_saving_ = false;
    }
    save_cv_.notify_all();

    return success;
}


void Document::save_performance_data()
{
    document_info::write_performance(filename_, performance_data_);
}


void Document::wait_for_save()
{
    unique_lock<mutex> lock(save_state_mutex_);
    save_cv_.wait(lock, [this]() {
        return !is_saving_;
    });
}


void Document::discard_changes()
{
    // A save that is running sets modified_ again when it fails, so it has to
    // end first.
    unique_lock<mutex> lock(save_state_mutex_);
    save_cv_.wait(lock, [this]() {
        return !is_saving_;
    });
    lock_guard<recursive_mutex> bookmark_lock(bookmark_mutex_);
    modified_ = false;
}


void Document::push_undo()
{
    undo_stack_.push_back(bookmarks_);
    emit undo_state_changed();
}


bool Document::can_undo() const
{
    return !undo_stack_.empty();
}


bool Document::can_redo() const
{
    return !redo_stack_.empty();
}


void Document::undo()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    lock_guard<recursive_mutex> lock(bookmark_mutex_);

    if (undo_stack_.empty())
        return;

    redo_stack_.push_back(bookmarks_);
    bookmarks_ = move(undo_stack_.back());
    undo_stack_.pop_back();

    modified_ = true;
    emit undo_state_changed();
}


void Document::redo()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    lock_guard<recursive_mutex> lock(bookmark_mutex_);

    if (redo_stack_.empty())
        return;

    undo_stack_.push_back(bookmarks_);
    bookmarks_ = move(redo_stack_.back());
    redo_stack_.pop_back();

    modified_ = true;
    emit undo_state_changed();
}


Annotation* Document::find_annotation(const Handle& handle)
{
    SAFE_METHOD;
    TRACE_FUNCTION;


    for (auto& annotation : annotations_) {
        if (annotation.handle_ == handle)
            return &annotation;
    }
    return nullptr;
}

bool Document::add_music_symbol_annotation(int page_num,
                                           float baseline_x,
                                           float baseline_y,
                                           char32_t symbol_codepoint,
                                           float font_size,
                                           int r,
                                           int g,
                                           int b)
{
    SAFE_METHOD;
    TRACE_FUNCTION_MSG("page={} cp=U+{:04X} size={}", page_num, static_cast<int>(symbol_codepoint), font_size);

    auto bravura = lookup_font_file("Bravura");
    if (!bravura) {
        logger::error("Bravura font not found in registry; cannot place music symbol");
        return false;
    }

    GlyphMetrics m = measure_glyph(filename_, *bravura, "Bravura", symbol_codepoint, font_size);
    if (m.width <= 0.0f || m.height <= 0.0f) {
        logger::error("Glyph U+{:04X} has zero metrics in Bravura", static_cast<int>(symbol_codepoint));
        return false;
    }

    if (page_num < 1 || page_num > static_cast<int>(page_info_.size()))
        return false;
    float page_height = page_info_[page_num - 1].height_points;

    // baseline_y is in PDF Y-up coords (matches Annotation.y_ convention).
    // Convert to screen coords for the on page rect: rect top sits one ascent
    // above the baseline.
    float baseline_screen_y = page_height - baseline_y;
    float rect_top_screen = baseline_screen_y - m.ascent;
    float rect_left = baseline_x;

    TextResult tr =
        add_freetext_with_custom_font(filename_, codepoint_to_utf8(symbol_codepoint), page_num, rect_left,
                                      rect_top_screen, m.width, m.height, font_size, "Bravura", *bravura, r, g, b);
    if (tr != TextResult::Success) {
        logger::error("Failed to write music symbol U+{:04X} to PDF, code={}", static_cast<int>(symbol_codepoint),
                      static_cast<int>(tr));
        return false;
    }

    FontInfo font_info {
        .family = "Bravura", .size = font_size, .color = {r, g, b}
    };
    Annotation ann {
        codepoint_to_utf8(symbol_codepoint), page_num, baseline_x, baseline_y, m.width, m.height, font_info};
    ann.is_music_symbol_ = true;
    ann.symbol_ = symbol_codepoint;
    // Mirror the saved /Rect: top in PDF Y-up = baseline + ascent.
    ann.rect_top_pdf_ = baseline_y + m.ascent;
    ann.set_file_position();

    {
        lock_guard<recursive_mutex> lock(bookmark_mutex_);
        annotations_.push_back(ann);
    }

    return true;
}


bool Document::change_annotation_font(const Handle& handle, const FontInfo& new_font)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    optional<Annotation> old_ann;
    bool is_music = false;
    char32_t codepoint = no_music_symbol;
    float baseline_x = 0.0f, baseline_y = 0.0f;
    int page_num = 0;
    {
        lock_guard<recursive_mutex> lock(bookmark_mutex_);
        auto* annotation = find_annotation(handle);
        if (!annotation)
            return false;

        old_ann = *annotation;
        is_music = annotation->is_music_symbol_;
        codepoint = annotation->symbol_;
        baseline_x = annotation->x_;
        baseline_y = annotation->y_;
        page_num = annotation->page_num_;
    }

    if (!is_music) {
        // update_annotation_in_pdf lays the text out in the new font and
        // returns the rect it wrote, which the in memory annotation takes.
        Annotation new_ann = *old_ann;
        new_ann.font_info_ = new_font;
        bool ok = update_annotation_in_pdf(*old_ann, new_ann);
        if (ok) {
            lock_guard<recursive_mutex> lock(bookmark_mutex_);
            auto* annotation = find_annotation(handle);
            if (annotation) {
                annotation->font_info_ = new_font;
                annotation->y_ = new_ann.y_;
                annotation->width_ = new_ann.width_;
                annotation->height_ = new_ann.height_;
                annotation->rect_top_pdf_ = new_ann.rect_top_pdf_;
                annotation->file_x_ = new_ann.file_x_;
                annotation->file_rect_top_ = new_ann.file_rect_top_;
            }
        }
        return ok;
    }

    // Delete the old music symbol annotation and add a new one. The /AP form
    // encodes font size and color. Keep the in memory handle.
    if (codepoint == 0) {
        logger::error("change_annotation_font: music symbol has no codepoint, can't recreate");
        return false;
    }

    auto bravura = lookup_font_file("Bravura");
    if (!bravura) {
        logger::error("change_annotation_font: Bravura font not found");
        return false;
    }

    // Everything that can fail before the replacement is written is checked while the old symbol is still in the PDF.
    GlyphMetrics m = measure_glyph(filename_, *bravura, "Bravura", codepoint, new_font.size);
    if (m.width <= 0.0f || m.height <= 0.0f)
        return false;

    if (page_num < 1 || page_num > static_cast<int>(page_info_.size()))
        return false;

    if (!delete_annotation_from_pdf(*old_ann)) {
        logger::error("change_annotation_font: failed to delete old music annotation");
        return false;
    }
    float page_height = page_info_[page_num - 1].height_points;
    float baseline_screen_y = page_height - baseline_y;
    float rect_top_screen = baseline_screen_y - m.ascent;

    auto [nr, ng, nb] = new_font.color;
    TextResult tr =
        add_freetext_with_custom_font(filename_, codepoint_to_utf8(codepoint), page_num, baseline_x, rect_top_screen,
                                      m.width, m.height, new_font.size, "Bravura", *bravura, nr, ng, nb);
    if (tr != TextResult::Success) {
        logger::error("change_annotation_font: failed to write replacement music annotation");
        return false;
    }

    {
        lock_guard<recursive_mutex> lock(bookmark_mutex_);
        auto* annotation = find_annotation(handle);
        if (annotation) {
            annotation->font_info_ = new_font;
            annotation->font_info_.family = "Bravura"; // music symbols are always Bravura
            annotation->width_ = m.width;
            annotation->height_ = m.height;
            annotation->rect_top_pdf_ = baseline_y + m.ascent;
            // The symbol was written again at the position in memory, so a move not yet saved is saved with it.
            annotation->set_file_position();
        }
    }

    return true;
}


bool Document::add_annotation(const Annotation& annotation)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    Annotation ann_copy = annotation;

    bool save_success = add_annotation_to_pdf(ann_copy);

    if (save_success) {
        lock_guard<recursive_mutex> lock(bookmark_mutex_);
        annotations_.push_back(ann_copy); // Use copy with updated rect from PDF
    }

    return save_success;
}

bool Document::remove_annotation(const Handle& handle)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    optional<Annotation> ann_copy;
    {
        lock_guard<recursive_mutex> lock(bookmark_mutex_);

        // Find and copy the annotation before removal
        auto it = find_if(annotations_.begin(), annotations_.end(), [&](const Annotation& a) {
            return a.handle_ == handle;
        });
        if (it == annotations_.end()) {
            logger::error("remove_annotation: annotation not found with handle {}", static_cast<int>(handle));
            return false;
        }

        ann_copy = *it;
        annotations_.erase(it);
    }

    bool save_success = delete_annotation_from_pdf(*ann_copy);
    return save_success;
}

void Document::move_annotation_in_memory(const Handle& handle, float new_x, float new_y)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    lock_guard<recursive_mutex> lock(bookmark_mutex_);

    auto* annotation = find_annotation(handle);
    if (!annotation)
        return;

    // rect_top_pdf_ is the source of truth for the saved rect (used by both the
    // selection box drawer and the bounding/hit test geometry); shift it with
    // the baseline so they stay in sync for music symbols and text alike.
    annotation->rect_top_pdf_ += (new_y - annotation->y_);

    annotation->x_ = new_x;
    annotation->y_ = new_y;
}


bool Document::save_moved_annotation(const Handle& handle)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    optional<Annotation> old_ann;
    {
        lock_guard<recursive_mutex> lock(bookmark_mutex_);

        auto* annotation = find_annotation(handle);
        if (!annotation || !annotation->is_moved())
            return true;
        old_ann = *annotation;
    }

    Annotation new_ann = *old_ann;
    if (!update_annotation_in_pdf(*old_ann, new_ann, /*preserve_appearance=*/true))
        return false;

    lock_guard<recursive_mutex> lock(bookmark_mutex_);
    if (auto* annotation = find_annotation(handle)) {
        annotation->file_x_ = new_ann.file_x_;
        annotation->file_rect_top_ = new_ann.file_rect_top_;
    }
    return true;
}


// Appends UTF-8 text to buf as a PDF literal string in WinAnsiEncoding, the encoding of the Base-14 fonts the
// preview and move renders declare. A character WinAnsiEncoding lacks is drawn as '?'.
static void append_winansi_string(fz_context* ctx, fz_buffer* buf, const string& text)
{
    fz_append_string(ctx, buf, "(");
    const char* p = text.c_str();
    while (*p) {
        int rune = 0;
        p += fz_chartorune(&rune, p);
        int c = fz_windows_1252_from_unicode(rune);
        if (c < 0)
            c = '?';
        if (c == '(' || c == ')' || c == '\\')
            fz_append_printf(ctx, buf, "\\%c", c);
        else
            fz_append_printf(ctx, buf, "%c", c);
    }
    fz_append_string(ctx, buf, ")");
}


// Ink extent above and below the baseline, and advance width, of text in the Base-14 face of font, in PDF
// points. All 0 for text with no glyphs.
struct TextMetrics {
    float ink_ascent = 0.0f;
    float ink_descent = 0.0f;
    float width = 0.0f;
};

// A MuPDF exception is a longjmp, which runs no destructors. A font name held across MuPDF calls is therefore
// copied into a fixed buffer, which has none.
static array<char, 32> base14_name(const FontInfo& font)
{
    array<char, 32> name {};
    string normalized = normalize_to_base14_font(font.family);
    normalized.copy(name.data(), name.size() - 1);
    return name;
}

static TextMetrics measure_text(fz_context* ctx, const string& text, const FontInfo& font)
{
    TextMetrics metrics;
    array<char, 32> face_name = base14_name(font);
    fz_font* face = nullptr;
    fz_var(face);
    fz_try(ctx)
    {
        // Null for a name that is not a Base-14 font; the text then measures 0.
        face = fz_new_base14_font(ctx, face_name.data());
        const char* p = text.c_str();
        const char* end = face ? p + text.size() : p;
        bool any = false;
        while (p < end) {
            int rune = 0;
            int n = fz_chartorune(&rune, p);
            int gid = fz_encode_character(ctx, face, rune);
            fz_rect gb = fz_bound_glyph(ctx, face, gid, fz_identity);
            float a = gb.y1 * font.size;
            float d = -gb.y0 * font.size;
            metrics.width += fz_advance_glyph(ctx, face, gid, false) * font.size;
            if (!any) {
                metrics.ink_ascent = a;
                metrics.ink_descent = d;
                any = true;
            } else {
                metrics.ink_ascent = max(metrics.ink_ascent, a);
                metrics.ink_descent = max(metrics.ink_descent, d);
            }
            p += n;
        }
    }
    fz_always(ctx)
    {
        fz_drop_font(ctx, face);
    }
    fz_catch(ctx)
    {
        fz_rethrow(ctx);
    }
    return metrics;
}


// The rectangle write_text_annotation gave the text, in PDF points: its width and height, and the ink ascent,
// the distance from the baseline up to the /Rect top.
struct TextLayout {
    float ink_ascent = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
};

// Writes text in font to the FreeText annotation annot, with its baseline starting at x, baseline_y (PDF points,
// y up) on a page page_height points tall: a /Rect that fits the ink, /Contents, /DA, and an appearance stream
// drawn with the Base-14 face of font. Text with no glyphs gets a rect font.size tall and fallback_width wide.
// Adding, previewing and refonting a text annotation all lay it out here, so they draw the same text.
static TextLayout write_text_annotation(fz_context* ctx,
                                        pdf_document* pdf,
                                        pdf_annot* annot,
                                        const string& text,
                                        const FontInfo& font,
                                        float x,
                                        float baseline_y,
                                        float page_height,
                                        float fallback_width)
{
    // The names and /DA string are made before any MuPDF call, in fixed buffers, so a MuPDF throw leaks nothing.
    auto [cr, cg, cb] = font.color;
    float color[3] = {cr / 255.0f, cg / 255.0f, cb / 255.0f};
    array<char, 32> face_name = base14_name(font);
    array<char, 128> da {};
    size_t da_size = 0;
    {
        string mupdf_font_name = pdf_font_to_mupdf_font(font.family);
        da_size = format_to_n(da.data(), da.size() - 1, "/{} {:.2f} Tf {:.3f} {:.3f} {:.3f} rg", mupdf_font_name,
                              font.size, color[0], color[1], color[2])
                      .size;
        da_size = min(da_size, da.size() - 1);
    }

    TextMetrics metrics = measure_text(ctx, text, font);

    // Per-glyph ink bounds give a tight rect. pdf_update_annot sizes the rect from the font's declared bbox,
    // which for synthesised Base-14 fonts can be 2-3x the visual glyph height.
    TextLayout layout;
    layout.ink_ascent = metrics.ink_ascent;
    layout.height = metrics.ink_ascent + metrics.ink_descent;
    if (layout.height <= 0.0f)
        layout.height = font.size;
    layout.width = metrics.width > 0.0f ? metrics.width : fallback_width;

    float rect_y0 = page_height - baseline_y - metrics.ink_ascent;
    pdf_set_annot_rect(ctx, annot, fz_make_rect(x, rect_y0, x + layout.width, rect_y0 + layout.height));
    pdf_set_annot_contents(ctx, annot, text.c_str());

    // /DA for compatibility with other PDF editors.
    pdf_dict_put_string(ctx, pdf_annot_obj(ctx, annot), PDF_NAME(DA), da.data(), da_size);

    fz_buffer* ap_buf = nullptr;
    pdf_obj* ap_res = nullptr;
    fz_var(ap_buf);
    fz_var(ap_res);
    fz_try(ctx)
    {
        // The form's origin is the rect's bottom left, ink_descent below the baseline, so the text is drawn
        // at form y = ink_descent.
        ap_buf = fz_new_buffer(ctx, 256);
        fz_append_string(ctx, ap_buf, "q\n");
        fz_append_printf(ctx, ap_buf, "%.3f %.3f %.3f rg\n", color[0], color[1], color[2]);
        fz_append_string(ctx, ap_buf, "BT\n");
        fz_append_printf(ctx, ap_buf, "/F1 %.2f Tf\n", font.size);
        fz_append_printf(ctx, ap_buf, "0 %.2f Td\n", metrics.ink_descent);
        append_winansi_string(ctx, ap_buf, text);
        fz_append_string(ctx, ap_buf, " Tj\n");
        fz_append_string(ctx, ap_buf, "ET\n");
        fz_append_string(ctx, ap_buf, "Q\n");

        // Resource dict: a simple /Type1 font pointing at the Base-14 font. Each dict is made inside its parent,
        // so ap_res owns it from the start.
        ap_res = pdf_new_dict(ctx, pdf, 1);
        pdf_obj* ap_res_font = pdf_dict_put_dict(ctx, ap_res, PDF_NAME(Font), 1);
        pdf_obj* ap_font_dict = pdf_dict_puts_dict(ctx, ap_res_font, "F1", 4);
        pdf_dict_put(ctx, ap_font_dict, PDF_NAME(Type), PDF_NAME(Font));
        pdf_dict_put(ctx, ap_font_dict, PDF_NAME(Subtype), PDF_NAME(Type1));
        pdf_dict_put_name(ctx, ap_font_dict, PDF_NAME(BaseFont), face_name.data());
        pdf_dict_put(ctx, ap_font_dict, PDF_NAME(Encoding), PDF_NAME(WinAnsiEncoding));

        fz_rect bbox = fz_make_rect(0, 0, layout.width, layout.height);
        pdf_set_annot_appearance(ctx, annot, "N", nullptr, fz_identity, bbox, ap_res, ap_buf);
    }
    fz_always(ctx)
    {
        fz_drop_buffer(ctx, ap_buf);
        pdf_drop_obj(ctx, ap_res);
    }
    fz_catch(ctx)
    {
        fz_rethrow(ctx);
    }
    return layout;
}


// The FreeText annotation of page, page_height points tall, that is ann in the PDF file: its /Rect is at ann's
// file position, within 1 point, and its /Contents is ann's text. A music symbol matches by position alone: SMuFL
// codepoints do not reliably round trip through PDF text strings, and a single glyph at an exact rect is unique
// enough. Null if there is none. The page holds the reference.
static pdf_annot* find_annotation_in_file(fz_context* ctx, pdf_page* page, float page_height, const Annotation& ann)
{
    constexpr float tolerance = 1.0f;
    float rect_y0 = page_height - ann.file_rect_top_;
    for (pdf_annot* annot = pdf_first_annot(ctx, page); annot; annot = pdf_next_annot(ctx, annot)) {
        if (pdf_annot_type(ctx, annot) != PDF_ANNOT_FREE_TEXT)
            continue;
        fz_rect rect = pdf_annot_rect(ctx, annot);
        if (abs(rect.x0 - ann.file_x_) >= tolerance || abs(rect.y0 - rect_y0) >= tolerance)
            continue;
        const char* contents = pdf_annot_contents(ctx, annot);
        if (ann.is_music_symbol_ || (contents && ann.text_ == contents))
            return annot;
    }
    return nullptr;
}


QImage Document::render_page_with_preview_annotation(int page_num, int width_px, const Annotation& preview_annotation)
{
    SAFE_METHOD;
    TRACE_CALL;

    if (page_num < 1 || page_num > page_count())
        return QImage();

    auto [ctx, doc] = open_fitz(filename_);
    if (!ctx || !doc)
        return QImage();

    pdf_document* pdf = pdf_specifics(ctx, doc);
    if (!pdf) {
        close_fitz(ctx, doc);
        return QImage();
    }

    QImage result;
    pdf_page* page = nullptr;
    fz_try(ctx)
    {
        page = pdf_load_page(ctx, pdf, page_num - 1);
    }
    fz_catch(ctx)
    {
        logger::error("MuPDF exception loading page {} for preview: {}", page_num, fz_caught_message(ctx));
        close_fitz(ctx, doc);
        return QImage();
    }

    if (!page) {
        close_fitz(ctx, doc);
        return QImage();
    }

    // pdf_create_annot returns a reference the caller drops; pdf_delete_annot drops only the page's reference.
    pdf_annot* annot = nullptr;
    fz_var(annot);
    fz_try(ctx)
    {
        fz_rect page_bounds = fz_bound_page(ctx, (fz_page*)page);
        float page_height = page_bounds.y1 - page_bounds.y0;
        annot = pdf_create_annot(ctx, page, PDF_ANNOT_FREE_TEXT);
        write_text_annotation(ctx, pdf, annot, preview_annotation.text_, preview_annotation.font_info_,
                              preview_annotation.x_, preview_annotation.y_, page_height, preview_annotation.width_);

        // Now render the page (including the in memory annotation)
        float scale = render_dpi(page_num, width_px) / 72.0f;
        fz_matrix transform = fz_scale(scale, scale);
        fz_pixmap* pixmap = fz_new_pixmap_from_page(ctx, (fz_page*)page, transform, fz_device_rgb(ctx), 0);

        if (pixmap) {
            int width = fz_pixmap_width(ctx, pixmap);
            int height = fz_pixmap_height(ctx, pixmap);
            unsigned char* samples = fz_pixmap_samples(ctx, pixmap);
            int stride = fz_pixmap_stride(ctx, pixmap);

            QImage img(samples, width, height, stride, QImage::Format_RGB888);
            result = img.copy();

            fz_drop_pixmap(ctx, pixmap);
        }

        // Delete the temporary annotation before closing.
        pdf_delete_annot(ctx, page, annot);
    }
    fz_always(ctx)
    {
        pdf_drop_annot(ctx, annot);
        pdf_drop_page(ctx, page);
    }
    fz_catch(ctx)
    {
        logger::error("MuPDF exception rendering preview annotation on page {}: {}", page_num, fz_caught_message(ctx));
    }

    close_fitz(ctx, doc);
    return result;
}


Document::AnnotationDragImages Document::render_annotation_drag_images(int page_num, int width_px, const Handle& handle)
{
    SAFE_METHOD;
    TRACE_CALL;

    if (page_num < 1 || page_num > page_count())
        return {};

    // Find the annotation in our list (for font info, dimensions, text)
    const Annotation* ann = nullptr;
    for (const auto& a : annotations_) {
        if (a.handle_ == handle) {
            ann = &a;
            break;
        }
    }
    if (!ann || ann->page_num_ != page_num)
        return {};

    auto [ctx, doc] = open_fitz(filename_);
    if (!ctx || !doc)
        return {};

    pdf_document* pdf = pdf_specifics(ctx, doc);
    if (!pdf) {
        close_fitz(ctx, doc);
        return {};
    }

    AnnotationDragImages result;
    pdf_page* page = nullptr;
    fz_try(ctx)
    {
        page = pdf_load_page(ctx, pdf, page_num - 1);
    }
    fz_catch(ctx)
    {
        logger::error("MuPDF exception loading page {} for move preview: {}", page_num, fz_caught_message(ctx));
        close_fitz(ctx, doc);
        return {};
    }

    if (!page) {
        close_fitz(ctx, doc);
        return {};
    }

    fz_pixmap* annotation_pixmap = nullptr;
    fz_pixmap* page_pixmap = nullptr;
    fz_var(annotation_pixmap);
    fz_var(page_pixmap);
    fz_try(ctx)
    {
        fz_rect page_bounds = fz_bound_page(ctx, (fz_page*)page);
        float page_height = page_bounds.y1 - page_bounds.y0;
        pdf_annot* target = find_annotation_in_file(ctx, page, page_height, *ann);

        // The same transform as get_page, so both images match its pixels.
        float scale = render_dpi(page_num, width_px) / 72.0f;
        fz_matrix transform = fz_scale(scale, scale);

        if (target) {
            // The annotation alone, with its own appearance stream, on a
            // transparent background. The pixmap's x and y are its top left
            // corner in the page image.
            annotation_pixmap = pdf_new_pixmap_from_annot(ctx, target, transform, fz_device_rgb(ctx), nullptr, 1);
            QImage annotation(fz_pixmap_samples(ctx, annotation_pixmap), fz_pixmap_width(ctx, annotation_pixmap),
                              fz_pixmap_height(ctx, annotation_pixmap), fz_pixmap_stride(ctx, annotation_pixmap),
                              QImage::Format_RGBA8888_Premultiplied);
            result.annotation = annotation.copy();
            result.origin = QPoint(fz_pixmap_x(ctx, annotation_pixmap), fz_pixmap_y(ctx, annotation_pixmap));

            // Hide it for the page render. pdf_set_annot_flags requests a new
            // appearance, which a hidden annotation does not need.
            pdf_set_annot_flags(ctx, target, pdf_annot_flags(ctx, target) | PDF_ANNOT_IS_HIDDEN);
            pdf_set_annot_resynthesised(ctx, target);
        } else {
            logger::error("Annotation not found in PDF for move preview: '{}' at ({}, {})", ann->text_, ann->file_x_,
                          ann->file_rect_top_);
        }

        page_pixmap = fz_new_pixmap_from_page(ctx, (fz_page*)page, transform, fz_device_rgb(ctx), 0);
        QImage page_image(fz_pixmap_samples(ctx, page_pixmap), fz_pixmap_width(ctx, page_pixmap),
                          fz_pixmap_height(ctx, page_pixmap), fz_pixmap_stride(ctx, page_pixmap),
                          QImage::Format_RGB888);
        result.page = page_image.copy();
    }
    fz_always(ctx)
    {
        fz_drop_pixmap(ctx, annotation_pixmap);
        fz_drop_pixmap(ctx, page_pixmap);
        pdf_drop_page(ctx, page);
    }
    fz_catch(ctx)
    {
        logger::error("MuPDF exception rendering moved annotation on page {}: {}", page_num, fz_caught_message(ctx));
        result = {};
    }

    // Don't save. Just close. The in memory changes are discarded.
    close_fitz(ctx, doc);
    return result;
}


vector<Annotation> Document::load_annotations_from_pdf(fz_context* ctx, fz_document* doc)
{
    SAFE_METHOD;
    TRACE_CALL;

    vector<Annotation> annotations;
    if (!ctx || !doc)
        return annotations;

    pdf_document* pdf = pdf_specifics(ctx, doc);
    if (!pdf)
        return annotations;

    fz_try(ctx)
    {
        int page_count = fz_count_pages(ctx, doc);

        for (int page_idx = 0; page_idx < page_count; ++page_idx) {
            pdf_page* page = pdf_load_page(ctx, pdf, page_idx);
            if (!page)
                continue;

            // Use pdf_first_annot/pdf_next_annot to get only CURRENT annotations
            // (properly handles incremental saves and xref resolution)
            pdf_annot* annot = pdf_first_annot(ctx, page);
            while (annot) {
                if (pdf_annot_type(ctx, annot) == PDF_ANNOT_FREE_TEXT) {
                    // Get annotation object from the annot handle
                    pdf_obj* annot_obj = pdf_annot_obj(ctx, annot);

                    // Extract annotation properties
                    pdf_obj* rect = pdf_dict_get(ctx, annot_obj, PDF_NAME(Rect));
                    pdf_obj* contents = pdf_dict_get(ctx, annot_obj, PDF_NAME(Contents));

                    if (rect && contents) {
                        // PDF rect format: [x0, y0, x1, y1] = [left, bottom, right, top]
                        float x0 = pdf_array_get_real(ctx, rect, 0); // left
                        float y0 = pdf_array_get_real(ctx, rect, 1); // bottom
                        float x1 = pdf_array_get_real(ctx, rect, 2); // right
                        float y1 = pdf_array_get_real(ctx, rect, 3); // top

                        float x = x0;           // left edge
                        float width = x1 - x0;  // right - left
                        float height = y1 - y0; // top - bottom
                        const char* text = pdf_to_text_string(ctx, contents);

                        // Extract font, size, and color from default appearance
                        string font_name;
                        float font_size = 12.0f;
                        int r = 0, g = 0, b = 0;

                        // Parse DA (Default Appearance) string
                        pdf_obj* da = pdf_dict_get(ctx, annot_obj, PDF_NAME(DA));
                        if (da) {
                            const char* da_str = pdf_to_text_string(ctx, da);
                            if (da_str) {
                                // Parse DA string format: "/FontName FontSize Tf r g b rg"
                                string da_string(da_str);

                                // Extract font name (starts with /)
                                size_t font_start = da_string.find('/');
                                if (font_start != string::npos) {
                                    size_t font_end = da_string.find(' ', font_start);
                                    if (font_end != string::npos) {
                                        font_name = da_string.substr(font_start + 1, font_end - font_start - 1);
                                    }
                                }

                                // /DA comes from any program that wrote the PDF, so a number that does not parse
                                // keeps its default instead of throwing through MuPDF's fz_try.
                                auto parse_float = [](string_view text, float& value) {
                                    while (!text.empty() && text.front() == ' ')
                                        text.remove_prefix(1);
                                    return from_chars(text.data(), text.data() + text.size(), value).ec == errc();
                                };

                                // Extract font size (number before "Tf")
                                size_t tf_pos = da_string.find("Tf");
                                if (tf_pos != string::npos) {
                                    size_t size_start = da_string.rfind(' ', tf_pos - 1);
                                    if (size_start != string::npos) {
                                        size_start = da_string.rfind(' ', size_start - 1);
                                        if (size_start != string::npos) {
                                            string size_str = da_string.substr(size_start + 1, tf_pos - size_start - 1);
                                            float parsed_size = 0.0f;
                                            if (parse_float(size_str, parsed_size))
                                                font_size = parsed_size;
                                        }
                                    }
                                }

                                // Extract color (three numbers before "rg")
                                size_t rg_pos = da_string.find("rg");
                                if (rg_pos != string::npos) {
                                    // Find the three color values before "rg"
                                    istringstream iss(da_string.substr(0, rg_pos));
                                    string token;
                                    vector<string> tokens;
                                    while (iss >> token) {
                                        tokens.push_back(token);
                                    }
                                    float rf = 0.0f, gf = 0.0f, bf = 0.0f;
                                    if (tokens.size() >= 3 && parse_float(tokens[tokens.size() - 3], rf) &&
                                        parse_float(tokens[tokens.size() - 2], gf) &&
                                        parse_float(tokens[tokens.size() - 1], bf)) {
                                        r = static_cast<int>(rf * 255);
                                        g = static_cast<int>(gf * 255);
                                        b = static_cast<int>(bf * 255);
                                    }
                                }
                            }
                        }

                        // A music symbol is recognized by the embedded Bravura font in its appearance, which
                        // recovers the is_music_symbol_ flag after a save and reload.
                        bool is_music = annotation_uses_cid_font(ctx, annot_obj, "Bravura");

                        if ((text && strlen(text) > 0) || is_music) {
                            FontInfo loaded_font;
                            if (is_music)
                                loaded_font.family = "Bravura";
                            else if (!font_name.empty())
                                loaded_font.family = font_name;
                            loaded_font.size = font_size;
                            loaded_font.color = {r, g, b};

                            // For music symbols recover the SMuFL codepoint from /Contents
                            // so per-glyph metrics (fz_bound_glyph) work after a reload.
                            int recovered_codepoint = 0;
                            if (is_music && text && text[0] != '\0')
                                fz_chartorune(&recovered_codepoint, text);

                            // For music symbols the rect top sits one per-glyph ascent
                            // above the baseline (Base-14 formula assumes ascent == font_size).
                            AnnotationCoordinates coords;
                            float baseline_y;
                            if (is_music) {
                                auto bravura = lookup_font_file("Bravura");
                                if (bravura && recovered_codepoint != 0) {
                                    GlyphMetrics m =
                                        measure_glyph(ctx, pdf, *bravura, "Bravura", recovered_codepoint, font_size);
                                    baseline_y = y1 - m.ascent;
                                } else {
                                    baseline_y = coords.rect_top_to_baseline_pdf(y1, font_size);
                                }
                            } else {
                                baseline_y = coords.rect_top_to_baseline_pdf(y1, font_size);
                            }

                            Annotation annotation(text ? string(text) : string(), page_idx + 1, x, baseline_y, width,
                                                  height, loaded_font);
                            annotation.is_music_symbol_ = is_music;
                            annotation.symbol_ = static_cast<char32_t>(recovered_codepoint);
                            annotation.rect_top_pdf_ = y1;
                            annotation.set_file_position();
                            annotations.push_back(annotation);
                        }
                    }
                }

                annot = pdf_next_annot(ctx, annot);
            }

            pdf_drop_page(ctx, page);
        }
    }
    fz_catch(ctx)
    {
        logger::error("Error loading annotations: {}", fz_caught_message(ctx));
    }

    return annotations;
}


void Document::reload_annotations()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    auto [ctx, doc] = open_fitz(filename_);
    if (!ctx || !doc) {
        logger::error("Failed to open document for annotation reload: {}", name());
        return;
    }

    vector<Annotation> loaded = load_annotations_from_pdf(ctx, doc);
    close_fitz(ctx, doc);

    lock_guard<recursive_mutex> lock(bookmark_mutex_);
    annotations_ = move(loaded);

    logger::debug("Reloaded {} annotations from PDF", annotations_.size());
}


bool Document::add_annotation_to_pdf(Annotation& ann)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    auto [ctx, doc] = open_fitz(filename_);
    if (!ctx || !doc) {
        logger::error("Failed to open document for adding annotation: {}", name());
        return false;
    }

    pdf_document* pdf = pdf_specifics(ctx, doc);
    if (!pdf) {
        logger::error("Not a PDF document: {}", name());
        close_fitz(ctx, doc);
        return false;
    }

    bool success = false;
    auto utf8_filename = path_to_utf8(filename_);
    pdf_page* page = nullptr;
    pdf_annot* annot = nullptr;
    fz_var(page);
    fz_var(annot);
    fz_try(ctx)
    {
        int page_idx = ann.page_num_ - 1;
        page = pdf_load_page(ctx, pdf, page_idx);
        if (!page) {
            logger::error("Failed to load page {} for annotation", ann.page_num_);
            fz_throw(ctx, FZ_ERROR_ARGUMENT, "Failed to load page");
        }

        fz_rect page_bounds = fz_bound_page(ctx, (fz_page*)page);
        float page_height = page_bounds.y1 - page_bounds.y0;
        annot = pdf_create_annot(ctx, page, PDF_ANNOT_FREE_TEXT);
        TextLayout layout =
            write_text_annotation(ctx, pdf, annot, ann.text_, ann.font_info_, ann.x_, ann.y_, page_height, ann.width_);

        ann.width_ = layout.width;
        ann.height_ = layout.height;
        ann.rect_top_pdf_ = ann.y_ + layout.ink_ascent;
        ann.set_file_position();

        pdf_drop_annot(ctx, annot);
        annot = nullptr;
        pdf_drop_page(ctx, page);
        page = nullptr;

        pdf_write_options opts = pdf_default_write_options;
        opts.do_incremental = 1;
        pdf_save_document(ctx, pdf, utf8_filename.c_str(), &opts);

        success = true;
    }
    fz_always(ctx)
    {
        pdf_drop_annot(ctx, annot);
        pdf_drop_page(ctx, page);
    }
    fz_catch(ctx)
    {
        logger::error("MuPDF exception adding annotation: {}", fz_caught_message(ctx));
    }

    close_fitz(ctx, doc);
    return success;
}


bool Document::delete_annotation_from_pdf(const Annotation& ann)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    auto [ctx, doc] = open_fitz(filename_);
    if (!ctx || !doc) {
        logger::error("Failed to open document for deleting annotation: {}", name());
        return false;
    }

    pdf_document* pdf = pdf_specifics(ctx, doc);
    if (!pdf) {
        logger::error("Not a PDF document: {}", name());
        close_fitz(ctx, doc);
        return false;
    }

    bool success = false;
    auto utf8_filename = path_to_utf8(filename_);
    fz_try(ctx)
    {
        int page_idx = ann.page_num_ - 1;
        pdf_page* page = pdf_load_page(ctx, pdf, page_idx);
        if (!page) {
            logger::error("Failed to load page {} for annotation deletion", ann.page_num_);
            fz_throw(ctx, FZ_ERROR_ARGUMENT, "Failed to load page");
        }

        fz_rect page_bounds = fz_bound_page(ctx, (fz_page*)page);
        float page_height = page_bounds.y1 - page_bounds.y0;
        pdf_annot* target = find_annotation_in_file(ctx, page, page_height, ann);
        bool found = target != nullptr;
        if (found)
            pdf_delete_annot(ctx, page, target);

        pdf_drop_page(ctx, page);

        // Nothing was deleted, so nothing is saved, and the caller is told.
        if (!found) {
            logger::error("Annotation not found in PDF for deletion: '{}' at ({}, {})", ann.text_, ann.file_x_,
                          ann.file_rect_top_);
            fz_throw(ctx, FZ_ERROR_ARGUMENT, "Annotation not found");
        }

        pdf_write_options opts = pdf_default_write_options;
        opts.do_incremental = 1;
        pdf_save_document(ctx, pdf, utf8_filename.c_str(), &opts);

        success = true;
    }
    fz_catch(ctx)
    {
        logger::error("MuPDF exception deleting annotation: {}", fz_caught_message(ctx));
    }

    close_fitz(ctx, doc);
    return success;
}


bool Document::update_annotation_in_pdf(const Annotation& old_ann, Annotation& new_ann, bool preserve_appearance)
{
    SAFE_METHOD;
    TRACE_CALL;

    auto [ctx, doc] = open_fitz(filename_);
    if (!ctx || !doc) {
        logger::error("Failed to open document for updating annotation: {}", name());
        return false;
    }

    pdf_document* pdf = pdf_specifics(ctx, doc);
    if (!pdf) {
        logger::error("Not a PDF document: {}", name());
        close_fitz(ctx, doc);
        return false;
    }

    bool success = false;
    auto utf8_filename = path_to_utf8(filename_);
    pdf_page* page = nullptr;
    fz_var(page);
    fz_try(ctx)
    {
        int page_idx = old_ann.page_num_ - 1;
        page = pdf_load_page(ctx, pdf, page_idx);
        if (!page) {
            logger::error("Failed to load page {} for annotation update", old_ann.page_num_);
            fz_throw(ctx, FZ_ERROR_ARGUMENT, "Failed to load page");
        }

        fz_rect page_bounds = fz_bound_page(ctx, (fz_page*)page);
        float page_height = page_bounds.y1 - page_bounds.y0;
        pdf_annot* target = find_annotation_in_file(ctx, page, page_height, old_ann);
        if (!target) {
            logger::error("Annotation not found in PDF for update: '{}' at ({}, {})", old_ann.text_, old_ann.file_x_,
                          old_ann.file_rect_top_);
            fz_throw(ctx, FZ_ERROR_ARGUMENT, "Annotation not found");
        }

        if (!new_ann.is_music_symbol_ && !preserve_appearance) {
            // Lay the text out again as add does, so the rect fits the new font. The baseline stays where the
            // old text has it in memory: its /Rect top less its ink ascent.
            float baseline_y = old_ann.rect_top_pdf_ - measure_text(ctx, old_ann.text_, old_ann.font_info_).ink_ascent;
            TextLayout layout = write_text_annotation(ctx, pdf, target, new_ann.text_, new_ann.font_info_, new_ann.x_,
                                                      baseline_y, page_height, new_ann.width_);
            new_ann.y_ = baseline_y;
            new_ann.width_ = layout.width;
            new_ann.height_ = layout.height;
            new_ann.rect_top_pdf_ = baseline_y + layout.ink_ascent;
        } else {
            float new_rect_y0 = page_height - new_ann.rect_top_pdf_;
            float new_rect_y1 = new_rect_y0 + new_ann.height_;
            pdf_set_annot_rect(ctx, target,
                               fz_make_rect(new_ann.x_, new_rect_y0, new_ann.x_ + new_ann.width_, new_rect_y1));

            // For music symbols and preserve_appearance moves we leave /AP,
            // /Contents and /DA untouched. pdf_set_annot_rect requested a new
            // appearance; clearing the request keeps the existing form, whose
            // bbox maps to the new /Rect, so the glyph (or third party rendered
            // text) follows the move intact.
            pdf_set_annot_resynthesised(ctx, target);
        }

        pdf_drop_page(ctx, page);
        page = nullptr;

        pdf_write_options opts = pdf_default_write_options;
        opts.do_incremental = 1;
        pdf_save_document(ctx, pdf, utf8_filename.c_str(), &opts);

        new_ann.set_file_position();
        success = true;
    }
    fz_always(ctx)
    {
        pdf_drop_page(ctx, page);
    }
    fz_catch(ctx)
    {
        logger::error("MuPDF exception updating annotation: {}", fz_caught_message(ctx));
    }

    close_fitz(ctx, doc);
    return success;
}

// Generate txt filename from pdf filename
bool Document::bookmarks_file_exists() const
{
    return document_info::has_bookmarks(filename_);
}


bool Document::set_bookmarks_from_file()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (read_only_)
        return false;

    vector<Bookmark> loaded;
    try {
        loaded = document_info::read_bookmarks(filename_);
    } catch (const exception& e) {
        logger::error("Failed to read bookmarks from info file for {}: {}", name(), e.what());
        return false;
    }
    if (loaded.empty()) {
        logger::warning("No bookmarks found in info file for {}", name());
        return false;
    }

    // Reject the import outright if any bookmark points outside the document.
    int pages = page_count();
    function<bool(const vector<Bookmark>&)> pages_in_range = [&](const vector<Bookmark>& list) {
        for (const auto& bm : list) {
            if (bm.page_num_.has_value() && (bm.page_num_.value() < 1 || bm.page_num_.value() > pages))
                return false;
            if (!pages_in_range(bm.children_))
                return false;
        }
        return true;
    };
    if (!pages_in_range(loaded)) {
        logger::error("Info file bookmarks for {} reference pages outside the document", name());
        return false;
    }

    lock_guard<recursive_mutex> lock(bookmark_mutex_);
    push_undo();
    bookmarks_ = move(loaded);
    modified_ = true;
    emit bookmarks_loaded();
    logger::info("Loaded bookmarks from info file for {}", name());
    return true;
}


bool Document::save_bookmarks_to_file()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    vector<Bookmark> bookmarks_copy;
    {
        lock_guard<recursive_mutex> lock(bookmark_mutex_);
        if (bookmarks_.empty())
            return false;
        bookmarks_copy = bookmarks_;
    }
    return document_info::write_bookmarks(filename_, bookmarks_copy);
}
