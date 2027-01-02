#pragma once

#include <string>
#include <vector>
#include <filesystem>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <memory>
#pragma warning(push, 0)
#include <mupdf/fitz.h>
#pragma warning(pop)
#include <QPixmap>
#include <QObject>
#include "page.h"
#include "bookmark.h"
#include "annotation.h"
#include "performance_data.h"

struct fz_context;
struct fz_document;

class Document : public QObject {
    Q_OBJECT
public:
    explicit Document(std::filesystem::path filename);
    ~Document();

    // False when the PDF could not be opened or has no pages.
    bool is_valid() const { return page_count() > 0; }

    void set_is_temporary(bool is_temporary) { is_temporary_ = is_temporary; }
    bool is_temporary() const { return is_temporary_; }

    const std::filesystem::path& filename() const { return filename_; }

    // The file name without its directory, as UTF-8. Log messages identify the
    // document by it.
    std::string name() const;

    int page_count() const { return static_cast<int>(page_info_.size()); }

    Page get_page(int page_num, int width_px) const;
    // Writes the bookmarks to the PDF when they changed. False when the write failed.
    bool save();
    void wait_for_save();

    // Drops the changes that are not saved yet, so they are never written.
    void discard_changes();

    bool is_modified() const { return modified_; }

    // True when this process cannot write the PDF file. The bookmarks and
    // annotations of a read-only document cannot be changed.
    bool is_read_only() const { return read_only_; }

    std::pair<float, float> get_page_dimensions_points(int page_num) const;

    bool can_undo() const;
    bool can_redo() const;
    void undo();
    void redo();

    bool bookmarks_file_exists() const;

    bool reparent_bookmark(const Handle& handle, const Handle& new_parent_handle);
    bool unindent_bookmark(const Handle& handle);
    bool rename_bookmark(const Handle& handle, const std::string& title);
    bool remove_bookmark(const Handle& handle);

    std::pair<Handle, bool> add_bookmark(const std::string& title, int page_num);

    // Import/export bookmarks via the document's .mrd info file.
    bool set_bookmarks_from_file();
    bool save_bookmarks_to_file();

    std::vector<Bookmark>& bookmarks() { return bookmarks_; }
    std::vector<Annotation>& annotations() { return annotations_; }

    bool add_annotation(const Annotation& annotation);

    // Place a single SMuFL music glyph (Bravura) as a FreeText annotation with
    // a hand built appearance stream. baseline_x/y are click coordinates: x in
    // PDF points, y as baseline in PDF Y-up coords.
    bool add_music_symbol_annotation(int page_num,
                                     float baseline_x,
                                     float baseline_y,
                                     char32_t symbol_codepoint,
                                     float font_size,
                                     int r,
                                     int g,
                                     int b);
    // Change the font (family/size/color) of one existing annotation. Routes
    // to update_annotation_in_pdf for text annotations and to a delete and add again
    // for music symbols (where size/color require regenerating the /AP form).
    // The in memory handle is preserved so callers don't lose the selection.
    bool change_annotation_font(const Handle& handle, const FontInfo& new_font);
    bool remove_annotation(const Handle& handle);

    // Moves annotation handle in memory only, to baseline new_x, new_y in PDF points. The PDF file is written by
    // save_moved_annotation, or by the next change to the annotation, which writes its position with it. Every
    // annotation operation may be called while a move is not yet saved.
    void move_annotation_in_memory(const Handle& handle, float new_x, float new_y);

    // Writes the position of a moved annotation to the PDF file. Returns false if the write failed; true if it
    // succeeded, the annotation is not moved, or there is no annotation handle.
    bool save_moved_annotation(const Handle& handle);

    // In memory annotation preview: renders page with a temporary annotation without saving to disk.
    // Returns the rendered page as QImage with the preview annotation overlaid, width_px pixels wide, the same
    // size get_page renders for that width.
    QImage render_page_with_preview_annotation(int page_num, int width_px, const Annotation& preview_annotation);

    // The images a moved annotation is drawn from while it is dragged, width_px pixels wide as in get_page: the
    // page without the annotation, and the annotation alone on a transparent background, whose top left corner
    // is at origin in the page image. annotation is null when the annotation is not found in the PDF file.
    struct AnnotationDragImages {
        QImage page;
        QImage annotation;
        QPoint origin;
    };

    // Renders the AnnotationDragImages of annotation handle on page page_num. origin is the corner of the
    // annotation where the PDF file holds it, at file_x_ and file_rect_top_.
    AnnotationDragImages render_annotation_drag_images(int page_num, int width_px, const Handle& handle);


    const PerformanceData& performance_data() const { return performance_data_; }
    PerformanceData& performance_data() { return performance_data_; }

    // Writes performance data (page breaks, crops, metronome state) to the
    // .mrd info file. The full save() also persists bookmarks to the PDF.
    void save_performance_data();

signals:
    void bookmarks_loaded();

    // Sent when can_undo() or can_redo() may have changed.
    void undo_state_changed();

private:
    struct PageInfo {
        int page_num;
        float width_points;
        float height_points;
    };

    std::vector<PageInfo> page_info_;

    void initialize_document();

    // Pushes the current bookmarks onto the undo stack, before a bookmark change.
    void push_undo();

    // The DPI at which page page_num (1-based, valid) renders width_px pixels wide. Every render of a page uses it,
    // so a preview has the same pixel size as the displayed page.
    int render_dpi(int page_num, int width_px) const;

    static std::vector<Annotation> load_annotations_from_pdf(fz_context* ctx, fz_document* doc);
    void reload_annotations();
    Handle find_deepest_parent_for_page(int page_num, const std::vector<Bookmark>& bookmarks);
    Bookmark* find_bookmark(const Handle& handle);
    Annotation* find_annotation(const Handle& handle);

    // Each PDF annotation operation opens the PDF, modifies one annotation and saves it. An annotation is found in
    // the file at its file position, file_x_ and file_rect_top_.
    bool add_annotation_to_pdf(Annotation& ann); // Updates ann with final rect from PDF
    bool delete_annotation_from_pdf(const Annotation& ann);

    // Finds old_ann in the file and writes new_ann's position over it. preserve_appearance=true skips /AP
    // regeneration so an existing appearance stream (e.g. from Foxit) survives a move. Use false when
    // text/font/color actually changed: a text annotation is then laid out again at old_ann's baseline in memory,
    // and new_ann receives the baseline and rect written. On success new_ann's file position is the one written.
    bool update_annotation_in_pdf(const Annotation& old_ann, Annotation& new_ann, bool preserve_appearance = false);

    std::vector<Bookmark> bookmarks_;
    std::vector<Annotation> annotations_;
    std::filesystem::path filename_;

    bool modified_ = false;
    bool read_only_ = false;
    bool is_temporary_ = false;

    std::mutex save_state_mutex_;
    std::condition_variable save_cv_;
    std::atomic<bool> is_saving_ {false};
    std::atomic<bool> being_destroyed_ {false};

    std::vector<std::vector<Bookmark>> undo_stack_;
    std::vector<std::vector<Bookmark>> redo_stack_;

    std::recursive_mutex bookmark_mutex_;

    PerformanceData performance_data_;
};