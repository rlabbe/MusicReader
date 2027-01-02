#pragma once

#include <QtWidgets>
#include <memory>
#include <optional>

#include "document.h"
#include "page.h"
#include "font_info.h"
#include "page_renderer.h"
#include "performance_mode.h"

class StatusBar;
class ConfigFile;
class InPlaceAnnotationEditor;
class MusicReader;
class BookmarkPanel;
class PageLabel;


// Submodes of the page break edit mode. EditBreaks is the existing behavior
// (drag horizontal break lines). EditPaperCrop edits top/bottom crop lines,
// EditPaperCropLR edits left/right crop lines.
enum class PageBreakSubMode {
    EditBreaks,
    EditPaperCrop,
    EditPaperCropLR,
};


// What the user is currently dragging during a page break edit operation.
// All drag kinds use a single normalized coordinate in drag_position_:
// vertical kinds use y (0.0-1.0 of page height), horizontal kinds use x
// (0.0-1.0 of page width).
enum class DragKind {
    None,
    Break,
    CropTop,
    CropBottom,
    CropLeft,
    CropRight,
};


class PDFViewer : public QWidget {
    Q_OBJECT

public:
    // The document is already open; page is the first page to show.
    PDFViewer(std::shared_ptr<Document> document,
              ConfigFile* config,
              int page,
              StatusBar* sbar,
              QWidget* parent,
              MusicReader* reader,
              BookmarkPanel* panel);

    ~PDFViewer();

    int page_count() const { return renderer_.page_count(); }
    int current_page() const { return page_.page_num; }
    int current_index() const { return renderer_.current_index(); }
    std::string current_page_display() const { return renderer_.current_page_display(); }
    std::vector<std::string> get_page_displays() const { return renderer_.get_all_page_displays(); }

    bool in_single_page_view() const;
    bool in_double_page_view() const { return !in_single_page_view(); }

    void get_page(int page_num);
    void goto_physical_page(int physical_page);

    // Moves to physical_page without drawing it. Call refresh() or
    // mark_dirty() afterward.
    void set_physical_page(int physical_page);

    void refresh();
    void refresh_if_dirty();
    void mark_dirty();

    void page_up();
    void page_down();
    void change_page(int step);
    void force_redraw();

    std::shared_ptr<Document> document() const { return document_; }
    void replace_document(std::shared_ptr<Document> document, int page);

    // Used when the page moves to another window: the viewer writes its page
    // information to the status bar of the window that shows it, and updates
    // the bookmark panel only when that window has one.
    void set_status_bar(StatusBar* bar) { status_bar_ = bar; }
    void set_bookmark_panel(BookmarkPanel* panel) { bookmark_panel_ = panel; }

    void set_text_annotation_mode(bool enabled);
    // While in annotation mode, set a SMuFL codepoint that the next click
    // should place as a music symbol. no_music_symbol clears the pending symbol
    // and reverts to normal text entry behavior. If a text edit is in progress
    // when this is called, it is committed first.
    void set_pending_music_symbol(char32_t symbol);
    char32_t pending_music_symbol() const { return pending_music_symbol_; }
    void set_page_break_edit_mode(bool enabled);
    void set_page_break_sub_mode(PageBreakSubMode mode);
    PerformanceMode::Mode performance_mode() const;
    bool in_page_break_edit_mode() const { return page_break_edit_mode_; }
    PageBreakSubMode page_break_sub_mode() const { return page_break_sub_mode_; }

    void clear_selection();

signals:
    void annotation_mode_changed(bool enabled);
    void page_break_edit_mode_changed(bool enabled);
    void page_break_sub_mode_changed(PageBreakSubMode mode);
    void page_changed(int page_num);
    void save_failed(const std::filesystem::path& filename);

protected:
    void keyPressEvent(QKeyEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    bool event(QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private slots:
    void on_annotation_text_finished(const QString& text);
    void on_annotation_text_cancelled();
    void on_annotation_text_changed(const QString& text);
    void delete_shortcut();

private:
    // The selection boxes of annotation, in pixels of page_.img: one for each
    // drawn page that shows part of it. Empty when no drawn page shows it.
    std::vector<QRect> calculate_annotation_bounding_boxes(const Annotation& annotation) const;

    Handle find_annotation_at_point(QMouseEvent* event) const;
    void select_annotation(const Handle& handle);
    void move_selected_annotation(int dx_pixels, int dy_pixels);
    void flush_pending_annotation_move();

    // Saves a move of the selected annotation to the PDF, without redrawing.
    // Returns false if the save failed; true if it succeeded or there was no
    // move to save.
    bool save_pending_annotation_move();

    // Ends the drawing of a drag: the page is drawn again from its own render.
    void drop_drag_images();
    void report_save_failure();


    // Where one page is drawn in page_.img. The render path copies the
    // rectangle source of the whole page image, rendered page_width pixels
    // wide at pixels_per_point, to the rectangle target of page_.img, at the
    // same size. Both rectangles are in pixels of their images.
    struct Placement {
        int page_num = 0;
        int page_width = 0;
        float pixels_per_point = 0.0f;
        QRect source;
        QRect target;
    };

    struct ClickTarget {
        int page_num = -1;
        float points_x = 0;
        float points_y = 0;
    };

    // The page and PDF point under the mouse. page_num is -1 when the mouse
    // is not over a page.
    ClickTarget get_click_target(QMouseEvent* event) const;

    // The placement that contains a point of page_.img, or nullptr.
    const Placement* placement_at(QPointF image_pos) const;

    // A copy of page_.img with every placement of page page_num drawn again
    // from render(width), which must return the whole page image width pixels
    // wide, as Document::get_page does. The result has the layout of page_.img.
    QPixmap compose_preview(int page_num, const std::function<QImage(int width)>& render) const;


    struct PageRender {
        PixmapPage p1;
        PixmapPage p2;
        QPixmap rendered;
        std::vector<Placement> placements;
    };

    // The placement of page p when its rectangle crop is drawn with its top
    // left corner at origin.
    Placement make_placement(const PixmapPage& p, const QRect& crop, QPoint origin) const;

    // Draws p1 and p2 side by side. When placements is given, it receives one
    // placement for each of the two pages.
    QPixmap compose_double_page(const PixmapPage& p1,
                                const PixmapPage& p2,
                                PageRenderer::SegmentRange seg1,
                                PageRenderer::SegmentRange seg2,
                                std::vector<Placement>* placements = nullptr) const;

    QRect compute_display_rect(const PixmapPage& p, PageRenderer::SegmentRange seg) const;
    PageRender make_double_page_entry(int index) const;
    PageRender make_single_page_entry(int index) const;

    void init_ui(int page);
    void update_scrollbar_visibility();
    void on_scrollbar_value_changed(int new_page);

    // Converts a normalized position on the whole page, 0 at the top or left
    // edge and 1 at the bottom or right edge, to a pixel coordinate of
    // page_.img along axis, through placement. Page breaks and paper crops
    // are stored as normalized positions.
    double normalized_to_image(const Placement& placement, Qt::Orientation axis, double normalized) const;

    // The inverse of normalized_to_image. Returns 0 for an empty placement.
    double image_to_normalized(const Placement& placement, Qt::Orientation axis, double image_pos) const;

    // Height in pixels of the whole page image placement was copied from.
    double whole_page_height(const Placement& placement) const;

    // The placement of the current page, which page break edit mode edits, or
    // nullptr when it is not drawn.
    const Placement* edited_placement() const;

    // The edited page's rectangle in label coordinates. Empty when no page is
    // edited. In two page view the other page and the separator are outside
    // it.
    QRect edited_page_rect() const;

    // A normalized position on the edited page as a label coordinate along
    // axis.
    int normalized_to_label(Qt::Orientation axis, double normalized) const;

    int label_pixmap_x_offset() const;
    // Offset of the pixmap inside the label, following the vertical alignment.
    // The label is taller than the page whenever the page is limited by width.
    int label_pixmap_y_offset() const;
    // The alignment offset that actually applies, in logical pixels. Same as
    // the two offsets above, except for the overflow case, where QLabel clips
    // the page and the offset ends up divided by the device pixel ratio.
    QPoint pixmap_offset() const;

    // Pixels of page_.img per logical pixel of the label. The label shows
    // page_.img at its device pixel ratio, or a preview scaled to the label.
    double page_image_scale() const;

    // Converts a point in this widget's coordinates to pixels of page_.img.
    QPointF to_page_image_point(QPointF widget_pos) const;

    // True when a point in this widget's coordinates is on the page image.
    // Clicks outside it do not edit page breaks or paper crops.
    bool is_inside_page(const QPoint& widget_pos) const;
    // True when a crop line of this kind belongs on this side of the page
    // middle: top and left crops above it, bottom and right crops below it.
    bool is_crop_position_valid(DragKind kind, double position) const;
    // Cursor of the current submode, shown while a drag would be kept.
    Qt::CursorShape page_break_cursor() const;
    // Width in real pixels that a page is drawn at. Pages are rendered at this
    // width, so nothing has to be scaled down for display.
    int display_width_px() const;
    // Label size in real pixels.
    QSize display_box_px() const;
    // Width to render the page at so that, after zoom to content cropping, the
    // visible area fills `box` instead of being scaled up. 0 when no wider
    // render is needed.
    int zoomed_render_width(const PixmapPage& page, PageRenderer::SegmentRange seg, QSize box) const;

    void update_image(const QString& message = QString());

    // A copy of page_.img without annotation, in every placement of its page.
    // It renders the drag images of each placement's width into drag_images_
    // on first use, so the rest of the drag draws without MuPDF.
    QPixmap compose_drag_background(const Annotation& annotation);

    // The annotation image of one placement, with its top left corner at
    // corner and clipped to clip, both in pixels of page_.img.
    struct DragSprite {
        const QImage* image;
        QPoint corner;
        QRect clip;
    };

    // The annotation images that draw annotation at its in memory position.
    std::vector<DragSprite> drag_sprites(const Annotation& annotation) const;

    // Paints the moved selected annotation and its selection box over the
    // drag background, in label coordinates.
    void paint_annotation_drag(QPainter& painter);

    // Paints the page break and paper crop lines over the page image.
    void paint_edit_overlays(QPainter& painter);
    // Repaints the band between two drag positions, so a drag does not redraw
    // the whole page.
    void repaint_drag(double old_position, double new_position);
    Qt::AlignmentFlag page_alignment() const;
    Qt::AlignmentFlag page_vertical_alignment() const;

    PageLabel* label_;
    StatusBar* status_bar_;
    QScrollBar* scrollbar_;
    QHBoxLayout* layout_;
    std::shared_ptr<Document> document_;
    PageRenderer renderer_;
    ConfigFile* config_;
    PixmapPage page_;

    // One placement for each page drawn in page_.img.
    std::vector<Placement> placements_;
    bool text_annotation_mode_ = false;
    char32_t pending_music_symbol_ = no_music_symbol;
    bool page_break_edit_mode_ = false;
    PageBreakSubMode page_break_sub_mode_ = PageBreakSubMode::EditBreaks;
    // When true, single page rendering ignores zoom_to_content so the full
    // (uncropped) page is shown. Used while editing paper crops so titles and
    // footers are visible to click on.
    bool force_full_page_ = false;
    DragKind drag_kind_ = DragKind::None;
    bool drag_is_existing_ = false;
    double drag_position_ = 0.0;
    double drag_original_position_ = 0.0;
    InPlaceAnnotationEditor* annotation_editor_;
    ClickTarget last_click_target_;
    QPoint last_click_display_pos_;             // Display coordinates of last click for crosshair
    std::optional<QPixmap> preview_page_image_; // page_.img with the preview annotation drawn in
    Handle selected_annotation_;
    bool selected_annotation_moved_ = false;

    // The drag images of the selected annotation, one for each whole page
    // image width a placement of its page is rendered at. Cleared when the
    // selection changes.
    std::map<int, Document::AnnotationDragImages> drag_images_;

    // page_.img without the moved annotation, shown while it is dragged.
    // Cleared with drag_images_.
    std::optional<QPixmap> drag_background_;
    bool dragging_annotation_ = false;

    // True once the mouse has moved far enough from the press to be a drag.
    bool drag_started_ = false;
    QPoint drag_start_pos_;
    // Set by the first resize. Before that the label has Qt's default size,
    // which would render a tiny page.
    bool laid_out_ = false;
    bool dirty_ = false;

    BookmarkPanel* bookmark_panel_ = nullptr;

    // set to true if calling code to set the scrollbar
    // programatically so we don't request a page (the
    // caller will be doing that). Checked in
    // on_scrollbar_value_changed().
    bool manual_scrollbar_change_ = false;
};
