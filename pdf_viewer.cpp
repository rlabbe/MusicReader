#include "pdf_viewer.h"
#include <functional>
#include <thread>
#include <iostream>
#include "border.h"
#include "logger.h"
#include "status_bar.h"
#include "config_file.h"
#include "log_timer.h"
#include "exception_logger.h"
#include "requires.h"
#include "fitz_utils.h"
#include "in_place_annotation_editor.h"
#include "music_reader.h"
#include "bookmark_panel.h"

#ifdef Q_OS_WIN
#include <Windows.h>
#endif

using namespace std;


namespace {

// Pages are handed to the label in device pixels, while mouse events and widget
// geometry are in logical pixels. Anything that mixes the two has to convert.
QSize logical_size(const QPixmap& pixmap)
{
    qreal dpr = pixmap.devicePixelRatio();
    return QSize(qRound(static_cast<qreal>(pixmap.width()) / dpr), qRound(static_cast<qreal>(pixmap.height()) / dpr));
}

// In PDF points, the padding added to a music symbol's rectangle for the
// selection box and the click test. Text annotations use the stored rectangle.
constexpr float music_selection_pad_pt = 2.0f;

} // namespace


// The page image, with the page break and paper crop lines painted over it.
// Keeping those lines out of the pixmap means a drag repaints a thin band
// instead of rebuilding and repainting the whole page image.
class PageLabel : public QLabel {
public:
    using QLabel::QLabel;

    function<void(QPainter&)> paint_overlay_;

protected:
    void paintEvent(QPaintEvent* event) override
    {
        QLabel::paintEvent(event);

        if (!paint_overlay_)
            return;

        QPainter painter(this);
        paint_overlay_(painter);
    }
};


PDFViewer::PDFViewer(shared_ptr<Document> document,
                     ConfigFile* config,
                     int page,
                     StatusBar* sbar,
                     QWidget* parent,
                     MusicReader* reader,
                     BookmarkPanel* panel)
    : QWidget(parent)
    , document_(document)
    , status_bar_(sbar)
    , config_(config)
    , bookmark_panel_(panel)
    , renderer_(document.get())
{
    setFocusPolicy(Qt::StrongFocus);

    // Qt sends gesture events only to a widget that grabs the gesture.
    grabGesture(Qt::SwipeGesture);
    init_ui(page);

    // Convert physical page number to index and navigate
    renderer_.goto_physical_page(page);
    get_page(renderer_.current_index());

    connect(this, &PDFViewer::annotation_mode_changed, reader, &MusicReader::on_annotation_mode_changed);
    connect(this, &PDFViewer::save_failed, reader, &MusicReader::on_save_failed);
}


PDFViewer::~PDFViewer()
{
    REQUIRES(document_);
    // Saves a pending annotation move without redrawing the page. A redraw
    // calls BookmarkPanel::select_page, which reads the main window's tab
    // widget, and that widget may already be partly destroyed.
    if (!save_pending_annotation_move())
        logger::error("~PDFViewer: could not save the moved annotation in {}", document_->filename().string());
    document_->save();
}


bool PDFViewer::in_single_page_view() const
{
    SAFE_METHOD;
    REQUIRES_RET(config_, true);

    return page_break_edit_mode_ || config_->page_view_count() == 1 || page_count() == 1;
}

void PDFViewer::mark_dirty()
{
    TRACE_CALL;
    dirty_ = true;
}

void PDFViewer::refresh_if_dirty()
{
    SAFE_METHOD;
    TRACE_CALL;

    if (dirty_) {
        dirty_ = false;
        refresh();
    }
}


void PDFViewer::refresh()
{
    SAFE_METHOD;
    TRACE_FUNCTION;
    REQUIRES(document_);

    // Finish any in progress annotation editing when mode changes
    if (annotation_editor_->isVisible())
        annotation_editor_->clearFocus();

    // Clear any annotation selection when mode changes (zoom, page view, performance mode)
    clear_selection();

    const int count = renderer_.page_count();
    if (count == 0)
        return;

    int current_idx = renderer_.current_index();

    const bool is_double = in_double_page_view();

    PageRender entry = is_double ? make_double_page_entry(current_idx) : make_single_page_entry(current_idx);

    int physical_page = entry.p1.page_num;

    page_ = PixmapPage(entry.rendered, physical_page, is_double);
    placements_ = std::move(entry.placements);

    update_image();

    if (bookmark_panel_)
        bookmark_panel_->select_page(physical_page);

    manual_scrollbar_change_ = true;
    scrollbar_->setMaximum(count);
    scrollbar_->setValue(current_idx);
    manual_scrollbar_change_ = false;

    update_scrollbar_visibility();

    emit page_changed(current_idx);
}


void PDFViewer::page_up()
{
    SAFE_METHOD;
    TRACE_FUNCTION;
    bool single_page = in_single_page_view() || config_->page_step_size() == 1;
    change_page(single_page ? -1 : -2);
}


void PDFViewer::page_down()
{
    SAFE_METHOD;
    TRACE_FUNCTION;
    bool single_page = in_single_page_view() || config_->page_step_size() == 1;
    change_page(single_page ? 1 : 2);
}


void PDFViewer::change_page(int step)
{
    SAFE_METHOD;
    TRACE_FUNCTION;
    REQUIRES(scrollbar_);

    int count = renderer_.page_count();
    int current = renderer_.current_index();
    int new_index = qBound(1, current + step, count);

    // don't go to last page if even number of pages
    if (new_index == count && in_double_page_view() && count % 2 == 0)
        new_index = count - 1;

    manual_scrollbar_change_ = true;
    scrollbar_->setValue(new_index);
    manual_scrollbar_change_ = false;

    get_page(new_index);
}


void PDFViewer::replace_document(shared_ptr<Document> document, int page)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (!document || document == document_)
        return;
    document_ = document;
    renderer_.replace_document(document_.get());
    // Reloading the same file preserves the page layout (breaks and crops are
    // persisted in the .mrd file), so the current virtual index still
    // identifies the same position, including the segment in performance
    // mode. Fall back to the physical page number only if that index no
    // longer exists.
    int count = renderer_.page_count();
    int index = renderer_.current_index();
    if (index < 1 || index > count) {
        renderer_.goto_physical_page(page);
        index = qBound(1, renderer_.current_index(), count);
    }

    get_page(index);

    // Paint immediately so the new page is on screen before this returns.
    label_->repaint();
}


void PDFViewer::keyPressEvent(QKeyEvent* event)
{
    SAFE_METHOD;
    TRACE_FUNCTION;
    auto key = event->key();

    logger::debug("keyPressEvent: key={}, selected_annotation_={}", key, static_cast<int>(selected_annotation_));

    if (key == Qt::Key_Delete || key == Qt::Key_Backspace) {
        if (selected_annotation_) {
            if (document_->remove_annotation(selected_annotation_)) {
                clear_selection();
                get_page(renderer_.current_index());
            } else
                report_save_failure();
            event->accept();
            return;
        }
    }

    if (key == Qt::Key_Escape && selected_annotation_) {
        // Clear selection on Escape
        clear_selection();
        event->accept();
        return;
    }

    if (key == Qt::Key_Escape && text_annotation_mode_) {
        // Exit annotation mode on Escape
        text_annotation_mode_ = false;
        setCursor(Qt::ArrowCursor);
        emit annotation_mode_changed(false);
        event->accept();
        return;
    }

    // 'x' inside page break edit mode toggles the paper crop submode (top/bottom).
    if (page_break_edit_mode_ && key == Qt::Key_X) {
        set_page_break_sub_mode(page_break_sub_mode_ == PageBreakSubMode::EditPaperCrop
                                    ? PageBreakSubMode::EditBreaks
                                    : PageBreakSubMode::EditPaperCrop);
        event->accept();
        return;
    }

    // 'z' inside page break edit mode toggles the paper crop submode (left/right).
    if (page_break_edit_mode_ && key == Qt::Key_Z) {
        set_page_break_sub_mode(page_break_sub_mode_ == PageBreakSubMode::EditPaperCropLR
                                    ? PageBreakSubMode::EditBreaks
                                    : PageBreakSubMode::EditPaperCropLR);
        event->accept();
        return;
    }

    // Arrow keys move selected annotation, otherwise navigate pages
    constexpr int move_pixels = 2;
    if (selected_annotation_) {
        switch (key) {
            case Qt::Key_Up:
                move_selected_annotation(0, -move_pixels);
                event->accept();
                return;
            case Qt::Key_Down:
                move_selected_annotation(0, move_pixels);
                event->accept();
                return;
            case Qt::Key_Left:
                move_selected_annotation(-move_pixels, 0);
                event->accept();
                return;
            case Qt::Key_Right:
                move_selected_annotation(move_pixels, 0);
                event->accept();
                return;
            case Qt::Key_Plus:
            case Qt::Key_Equal: // unshifted '+' on US keyboards
            case Qt::Key_Minus: {
                const Annotation* current = nullptr;
                for (const auto& a : document_->annotations())
                    if (a.handle_ == selected_annotation_) {
                        current = &a;
                        break;
                    }
                if (current) {
                    bool larger = (key != Qt::Key_Minus);
                    FontInfo new_font = current->font_info_;
                    new_font.size = next_standard_font_size(new_font.size, larger);
                    if (new_font.size != current->font_info_.size) {
                        if (document_->change_annotation_font(selected_annotation_, new_font))
                            get_page(renderer_.current_index());
                        else
                            report_save_failure();
                    }
                }
                event->accept();
                return;
            }
            default: break;
        }
    }

    switch (key) {
        case Qt::Key_PageUp:
        case Qt::Key_Up:
            page_up();
            event->accept();
            break;
        case Qt::Key_PageDown:
        case Qt::Key_Down:
        case Qt::Key_Space:
            page_down();
            event->accept();
            break;
        case Qt::Key_Left:
            change_page(-1);
            event->accept();
            break;
        case Qt::Key_Right:
            change_page(1);
            event->accept();
            break;
        default: QWidget::keyPressEvent(event);
    }
}


void PDFViewer::wheelEvent(QWheelEvent* event)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    // A horizontal scroll or a touchpad's end-of-scroll event has no
    // vertical delta and turns no page.
    int delta = event->angleDelta().y();
    if (delta > 0)
        page_up();
    else if (delta < 0)
        page_down();
}


bool PDFViewer::event(QEvent* event)
{
    SAFE_METHOD;

    if (event->type() == QEvent::Gesture) {
        TRACE_FUNCTION;

        auto* gesture_event = static_cast<QGestureEvent*>(event);
        auto* swipe = static_cast<QSwipeGesture*>(gesture_event->gesture(Qt::SwipeGesture));
        if (!swipe)
            return QWidget::event(event);

        // A swipe sends an event for each update; the page turns once,
        // when it finishes. A swipe with no horizontal direction turns
        // no page.
        if (swipe->state() == Qt::GestureFinished) {
            if (swipe->horizontalDirection() == QSwipeGesture::Left)
                page_down();
            else if (swipe->horizontalDirection() == QSwipeGesture::Right)
                page_up();
        }
        gesture_event->accept(swipe);
        return true;
    }
    return QWidget::event(event);
}


void PDFViewer::resizeEvent(QResizeEvent* event)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    QWidget::resizeEvent(event);
    if (width() > 0 && height() > 0)
        laid_out_ = true;
    if (!document_ || renderer_.page_count() == 0)
        return;
    if (display_width_px() <= 0)
        return;

    // The page image is rendered at the width it is displayed at, so a new
    // window size needs a new render. Rescaling the old one would only blur it.
    get_page(renderer_.current_index());
}


void PDFViewer::init_ui(int page)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    // Initialize renderer to requested page
    renderer_.goto_physical_page(page);

    layout_ = new QHBoxLayout(this);

    // Remove extra spacing/margins
    layout_->setContentsMargins(0, 4, 0, 4);
    layout_->setSpacing(0);

    scrollbar_ = new QScrollBar(Qt::Vertical, this);
    scrollbar_->setMinimum(1);
    scrollbar_->setMaximum(page_count());
    manual_scrollbar_change_ = true;
    scrollbar_->setValue(renderer_.current_index());
    manual_scrollbar_change_ = false;

    connect(scrollbar_, &QScrollBar::valueChanged, this, &PDFViewer::on_scrollbar_value_changed);

    label_ = new PageLabel(this);
    label_->paint_overlay_ = [this](QPainter& painter) {
        paint_edit_overlays(painter);
        paint_annotation_drag(painter);
    };
    label_->setStyleSheet("border: 0px;");

    label_->setAlignment(page_vertical_alignment() | page_alignment());
    label_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    label_->setMinimumSize(1, 1); // Prevent weird shrinking issues
    label_->setScaledContents(false);
    label_->setContentsMargins(0, 0, 0, 0);

    layout_->addWidget(label_, 1); // Stretch document display
    layout_->addWidget(scrollbar_);

    annotation_editor_ = new InPlaceAnnotationEditor(config_, this);
    connect(annotation_editor_, &InPlaceAnnotationEditor::editing_finished, this,
            &PDFViewer::on_annotation_text_finished);
    connect(annotation_editor_, &InPlaceAnnotationEditor::editing_cancelled, this,
            &PDFViewer::on_annotation_text_cancelled);
    connect(annotation_editor_, &InPlaceAnnotationEditor::text_changed_for_preview, this,
            &PDFViewer::on_annotation_text_changed);
    connect(annotation_editor_, &InPlaceAnnotationEditor::escape_pressed, this, [this]() {
        text_annotation_mode_ = false;
        setCursor(Qt::ArrowCursor);
        emit annotation_mode_changed(false);
    });

    setLayout(layout_);
    update_scrollbar_visibility();

    // Use WidgetWithChildren context so Delete only fires when PDFViewer or its children have focus
    QShortcut* delete_shortcut = new QShortcut(QKeySequence::Delete, this);
    delete_shortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(delete_shortcut, &QShortcut::activated, this, &PDFViewer::delete_shortcut);
}


void PDFViewer::delete_shortcut()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (selected_annotation_ && document_) {
        // If annotation was moved, save the move first so we delete at the correct PDF position
        flush_pending_annotation_move();
        if (!selected_annotation_) // the move was not saved
            return;

        logger::debug("Deleting annotation with handle {}", static_cast<int>(selected_annotation_));
        if (document_->remove_annotation(selected_annotation_)) {
            clear_selection();
            get_page(renderer_.current_index());
        } else
            report_save_failure();
    } else {
        logger::debug("delete_shortcut called but no selection");
    }
}


void PDFViewer::on_scrollbar_value_changed(int new_index)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (manual_scrollbar_change_)
        return;

    if (new_index != renderer_.current_index())
        get_page(new_index);
}


void PDFViewer::update_scrollbar_visibility()
{
    SAFE_METHOD;
    TRACE_CALL;
    REQUIRES(scrollbar_);
    REQUIRES(document_);

    bool all_pages_shown = false;
    int page_count = document_->page_count();

    if (page_count == 1)
        all_pages_shown = true;
    else if (page_count == 2 && !in_single_page_view())
        all_pages_shown = true;

    scrollbar_->setVisible(!all_pages_shown);
}


// Compute the crop QRect for a single page image, taking the user paper crop
// and the segment range into account. The returned rect is in the image's
// pixel space.
//
// seg is the full page normalized vertical range [0..1] that this image
// actually covers. For a full page or normal (nonperformance) mode this is
// [0, 1]; for a split segment (e.g. "14b") it is the slice of the full page
// that the image represents. Crop positions are stored in full page
// normalized coordinates, so they must be translated into the segment local
// coordinate space before being converted to pixels. A crop line that lies
// outside the segment's range doesn't apply to this segment.
static QRect compute_page_crop_rect(const PixmapPage& p,
                                    const PaperCrop* crop,
                                    PageRenderer::SegmentRange seg,
                                    int margin,
                                    bool use_border)
{
    const int w = p.width();
    const int h = p.height();

    bool apply_top = false;
    bool apply_bottom = false;
    bool apply_left = false;
    bool apply_right = false;
    int crop_top_px = 0;
    int crop_bottom_px = h;
    int crop_left_px = 0;
    int crop_right_px = w;

    if (crop) {
        // Top/bottom crops must be remapped through the segment range because
        // performance mode segments subdivide the page vertically.
        const double seg_span = seg.bottom - seg.top;
        if (seg_span > 0.0) {
            if (crop->top) {
                const double local = (*crop->top - seg.top) / seg_span;
                if (local > 0.0 && local < 1.0) {
                    apply_top = true;
                    crop_top_px = clamp(static_cast<int>(local * h), 0, h);
                }
            }
            if (crop->bottom) {
                const double local = (*crop->bottom - seg.top) / seg_span;
                if (local > 0.0 && local < 1.0) {
                    apply_bottom = true;
                    crop_bottom_px = clamp(static_cast<int>(local * h), 0, h);
                }
            }
        }

        // Left and right crops map directly. Segments don't subdivide horizontally.
        if (crop->left) {
            apply_left = true;
            crop_left_px = clamp(static_cast<int>(*crop->left * w), 0, w);
        }
        if (crop->right) {
            apply_right = true;
            crop_right_px = clamp(static_cast<int>(*crop->right * w), 0, w);
        }
    }

    int left, right, top, bottom;
    if (use_border) {
        left = apply_left ? crop_left_px : max(0, p.border.left - margin);
        right = apply_right ? crop_right_px : min(w, p.border.right + margin);
        top = apply_top ? crop_top_px : max(0, p.border.top - margin);
        bottom = apply_bottom ? crop_bottom_px : min(h, p.border.bottom + margin);

        // QPixmap::copy() treats an empty rect as "copy whole pixmap", so fall
        // back to the segment bound on the uncropped side when the content
        // border and user crop don't overlap.
        if (top >= bottom) {
            if (!apply_top)
                top = 0;
            if (!apply_bottom)
                bottom = h;
        }
        if (left >= right) {
            if (!apply_left)
                left = 0;
            if (!apply_right)
                right = w;
        }
    } else {
        left = apply_left ? crop_left_px : 0;
        right = apply_right ? crop_right_px : w;
        top = apply_top ? crop_top_px : 0;
        bottom = apply_bottom ? crop_bottom_px : h;
    }

    return QRect(left, top, max(1, right - left), max(1, bottom - top));
}


QRect PDFViewer::compute_display_rect(const PixmapPage& p, PageRenderer::SegmentRange seg) const
{
    const int w = p.width();
    const int h = p.height();

    // While editing paper crops, show the raw full page so the user can click
    // anywhere in the real page extent.
    if (force_full_page_)
        return QRect(0, 0, w, h);

    const bool zoom = config_->zoom_to_content();
    const bool perf = PerformanceMode::is_performance();
    if (!zoom && !perf)
        return QRect(0, 0, w, h);

    const PaperCrop* crop = document_->performance_data().get_paper_crop(p.page_num);
    if (!zoom && !crop)
        return QRect(0, 0, w, h);

    return compute_page_crop_rect(p, crop, seg, config_->border_margin(), zoom);
}


PDFViewer::PageRender PDFViewer::make_double_page_entry(int index) const
{
    SAFE_METHOD;
    TRACE_FUNCTION_MSG("index={}", index);

    if (!config_ || !document_)
        return {};

    PageRender entry;

    // Get page at this index from renderer
    int base_width = display_width_px();
    Page page1 = renderer_.get_page_at_index(index, base_width);
    entry.p1 = PixmapPage(page1);

    // Get page at next index if it exists
    int count = renderer_.page_count();
    PageRenderer::SegmentRange seg2;
    if (index + 1 <= count) {
        Page page2 = renderer_.get_page_at_index(index + 1, base_width);
        entry.p2 = PixmapPage(page2);
        seg2 = renderer_.get_segment_range(index + 1);
    } else
        copy_blank_image(entry.p1, entry.p2);

    PageRenderer::SegmentRange seg1 = renderer_.get_segment_range(index);

    // Same as single page: each half of the window is what the zoomed crop has
    // to fill.
    QSize box = display_box_px();
    QSize half(box.width() / 2, box.height());
    int wider1 = zoomed_render_width(entry.p1, seg1, half);
    if (wider1 > base_width) {
        Page zoomed = renderer_.get_page_at_index(index, wider1);
        if (!zoomed.is_empty())
            entry.p1 = PixmapPage(zoomed);
    }
    int wider2 = zoomed_render_width(entry.p2, seg2, half);
    if (wider2 > base_width) {
        Page zoomed = renderer_.get_page_at_index(index + 1, wider2);
        if (!zoomed.is_empty())
            entry.p2 = PixmapPage(zoomed);
    }

    if (!entry.p1.is_empty() && !entry.p2.is_empty()) {
        entry.rendered = compose_double_page(entry.p1, entry.p2, seg1, seg2, &entry.placements);

        // The blank page after an odd last page is not a page of the PDF.
        if (index + 1 > count)
            entry.placements.pop_back();
    }

    return entry;
}


PDFViewer::PageRender PDFViewer::make_single_page_entry(int index) const
{
    SAFE_METHOD;
    TRACE_FUNCTION_MSG("index={}", index);

    if (!config_ || !document_)
        return {};

    PageRender entry;

    // Get page at this index from renderer
    int base_width = display_width_px();
    Page page = renderer_.get_page_at_index(index, base_width);
    entry.p1 = page;

    if (entry.p1.is_empty())
        return entry;

    PageRenderer::SegmentRange seg = renderer_.get_segment_range(index);

    // Zoom to content keeps only the ink area, so the page has to be drawn
    // larger for that area to fill the window. The crop is only known once the
    // page exists, hence the second render.
    int wider = zoomed_render_width(entry.p1, seg, display_box_px());
    if (wider > base_width) {
        Page zoomed = renderer_.get_page_at_index(index, wider);
        if (!zoomed.is_empty())
            entry.p1 = PixmapPage(zoomed);
    }

    const QRect rect = compute_display_rect(entry.p1, seg);
    entry.rendered = (rect == entry.p1.img.rect()) ? entry.p1.as_pixmap() : entry.p1.img.copy(rect);
    entry.placements = {make_placement(entry.p1, rect, QPoint(0, 0))};
    return entry;
}


PDFViewer::Placement PDFViewer::make_placement(const PixmapPage& p, const QRect& crop, QPoint origin) const
{
    // crop is in the pixels of p, which is a segment in performance mode;
    // top_row moves it to the whole page image.
    auto [width_points, height_points] = document_->get_page_dimensions_points(p.page_num);
    float pixels_per_point = width_points > 0.0f ? static_cast<float>(p.width()) / width_points : 0.0f;
    return {p.page_num, p.width(), pixels_per_point, crop.translated(0, p.top_row), QRect(origin, crop.size())};
}


void PDFViewer::goto_physical_page(int page_num)
{
    SAFE_METHOD;
    TRACE_FUNCTION_MSG("page_num={}", page_num);
    REQUIRES(document_);

    // Map physical page to index and navigate there
    renderer_.goto_physical_page(page_num);
    int index = renderer_.current_index();
    get_page(index);
}


void PDFViewer::get_page(int index)
{
    SAFE_METHOD;
    TRACE_FUNCTION_MSG("index={}", index);
    REQUIRES(document_);

    const int count = renderer_.page_count();
    if (count == 0)
        return;
    if (index < 1 || index > count)
        return;

    // Clear any annotation selection when changing pages
    clear_selection();

    // Update renderer position
    renderer_.goto_index(index);

    // Until the viewer has been laid out, the label still has Qt's default
    // size and a render here would produce a tiny page. The first resize does
    // the real render.
    if (!laid_out_)
        return;

    const bool is_double = in_double_page_view();

    PageRender entry = is_double ? make_double_page_entry(index) : make_single_page_entry(index);

    // Get physical page from the entry
    int physical_page = entry.p1.page_num;

    page_.img = entry.rendered;
    page_.page_num = physical_page;
    page_.double_page = is_double;
    placements_ = std::move(entry.placements);

    update_image();

    if (bookmark_panel_)
        bookmark_panel_->select_page(physical_page);

    manual_scrollbar_change_ = true;
    scrollbar_->setValue(index);
    manual_scrollbar_change_ = false;

    emit page_changed(index);
}


QPixmap PDFViewer::compose_double_page(const PixmapPage& p1,
                                       const PixmapPage& p2,
                                       PageRenderer::SegmentRange seg1,
                                       PageRenderer::SegmentRange seg2,
                                       vector<Placement>* placements) const
{
    SAFE_METHOD;
    TRACE_FUNCTION;
    REQUIRES_RET(config_, QPixmap());

    QRect p1_crop = compute_display_rect(p1, seg1);
    QRect p2_crop = compute_display_rect(p2, seg2);

    int line_width = 8;
    int combined_width = p1_crop.width() + p2_crop.width() + line_width;
    int max_height = max(p1_crop.height(), p2_crop.height());

    QPixmap combined_image(combined_width, max_height);
    combined_image.fill(Qt::white);

    QPoint p1_origin(0, (max_height - p1_crop.height()) / 2);
    QPoint p2_origin(p1_crop.width() + line_width, (max_height - p2_crop.height()) / 2);

    QPainter painter(&combined_image);
    painter.drawPixmap(p1_origin, p1.img, p1_crop);
    painter.drawPixmap(p2_origin, p2.img, p2_crop);
    painter.setPen(QPen(Qt::black, line_width));
    painter.drawLine(p1_crop.width() + line_width / 2, 0, p1_crop.width() + line_width / 2, max_height);
    painter.end();

    if (placements)
        *placements = {make_placement(p1, p1_crop, p1_origin), make_placement(p2, p2_crop, p2_origin)};

    return combined_image;
}


int PDFViewer::normalized_to_display_y(double normalized_pos, int display_height) const
{
    // An uncropped page image fills the display, so the normalized position is
    // the mapping. Reading the page here would render it again.
    if (!config_->zoom_to_content() || force_full_page_)
        return static_cast<int>(normalized_pos * display_height);

    // Get the FULL uncropped page to get proper dimensions and border
    Page full_page = document_->get_page(current_page(), display_width_px());
    int full_height = full_page.height();
    int break_y_full = static_cast<int>(normalized_pos * full_height);

    // When zoomed, the displayed image is cropped to border
    int border_top = full_page.border.top;
    int border_height = full_page.border.bottom - full_page.border.top;
    int break_y_cropped = break_y_full - border_top;
    return static_cast<int>((static_cast<float>(break_y_cropped) / border_height) * display_height);
}


double PDFViewer::display_y_to_normalized(int display_y, int display_height) const
{
    float click_ratio = static_cast<float>(display_y) / display_height;

    // An uncropped page image fills the display, so the ratio is the position.
    if (!config_->zoom_to_content() || force_full_page_)
        return static_cast<double>(click_ratio);

    // Get the FULL uncropped page to get proper dimensions and border
    Page full_page = document_->get_page(current_page(), display_width_px());
    int full_height = full_page.height();

    // When zoomed, the displayed image is cropped to border
    int border_top = full_page.border.top;
    int border_height = full_page.border.bottom - full_page.border.top;
    int cropped_y = static_cast<int>(click_ratio * border_height);
    int full_y = border_top + cropped_y;
    return static_cast<double>(full_y) / full_height;
}


int PDFViewer::normalized_to_display_x(double normalized_pos, int display_width) const
{
    // An uncropped page image fills the display, so the normalized position is
    // the mapping. Reading the page here would render it again.
    if (!config_->zoom_to_content() || force_full_page_)
        return static_cast<int>(normalized_pos * display_width);

    Page full_page = document_->get_page(current_page(), display_width_px());
    int full_width = full_page.width();
    int x_full = static_cast<int>(normalized_pos * full_width);

    int border_left = full_page.border.left;
    int border_width = full_page.border.right - full_page.border.left;
    int x_cropped = x_full - border_left;
    return static_cast<int>((static_cast<float>(x_cropped) / border_width) * display_width);
}


double PDFViewer::display_x_to_normalized(int display_x, int display_width) const
{
    float click_ratio = static_cast<float>(display_x) / display_width;

    // An uncropped page image fills the display, so the ratio is the position.
    if (!config_->zoom_to_content() || force_full_page_)
        return static_cast<double>(click_ratio);

    Page full_page = document_->get_page(current_page(), display_width_px());
    int full_width = full_page.width();

    int border_left = full_page.border.left;
    int border_width = full_page.border.right - full_page.border.left;
    int cropped_x = static_cast<int>(click_ratio * border_width);
    int full_x = border_left + cropped_x;
    return static_cast<double>(full_x) / full_width;
}


int PDFViewer::label_pixmap_x_offset() const
{
    QPixmap displayed = label_->pixmap();
    if (displayed.isNull())
        return 0;
    // The pixmap is in device pixels; widget coordinates are logical.
    int shown_width = qRound(displayed.width() / displayed.devicePixelRatio());
    if (page_alignment() == Qt::AlignHCenter)
        return (label_->width() - shown_width) / 2;
    if (page_alignment() == Qt::AlignRight)
        return label_->width() - shown_width;
    return 0;
}


int PDFViewer::label_pixmap_y_offset() const
{
    QPixmap displayed = label_->pixmap();
    if (displayed.isNull())
        return 0;
    // The pixmap is in device pixels; widget coordinates are logical.
    int shown_height = qRound(displayed.height() / displayed.devicePixelRatio());
    if (page_vertical_alignment() == Qt::AlignVCenter)
        return (label_->height() - shown_height) / 2;
    if (page_vertical_alignment() == Qt::AlignBottom)
        return label_->height() - shown_height;
    return 0;
}


QPoint PDFViewer::pixmap_offset() const
{
    QPixmap displayed = label_->pixmap();
    if (displayed.isNull())
        return {};

    // QLabel hands the pixmap to QStyle::drawItemPixmap, which aligns it in the
    // label and intersects that with the label rect.
    //
    // When the page is larger than the label, the intersection starts at the
    // label edge, and the source offset handed to the painter is the logical
    // alignment offset used as a device pixel offset. Draw on that path is 1:1
    // in device pixels, so the visible part begins at offset / dpr in logical
    // pixels, not at offset.
    const qreal dpr = displayed.devicePixelRatio();
    if (dpr <= 0.0)
        return QPoint(label_pixmap_x_offset(), label_pixmap_y_offset());

    const auto applied = [dpr](int offset) {
        return offset >= 0 ? offset : qRound(offset / dpr);
    };

    return QPoint(applied(label_pixmap_x_offset()), applied(label_pixmap_y_offset()));
}


QPoint PDFViewer::to_pixmap_point(const QPoint& widget_pos) const
{
    if (label_->pixmap().isNull())
        return widget_pos;

    // label_->pos() is not zero: the viewer layout has a top margin. The rest
    // is the alignment offset the label actually applies.
    return widget_pos - label_->pos() - pixmap_offset();
}


double PDFViewer::page_image_scale() const
{
    QSize shown = logical_size(label_->pixmap());
    if (shown.isEmpty() || page_.is_empty())
        return 0.0;
    return static_cast<double>(page_.width()) / shown.width();
}


QPointF PDFViewer::to_page_image_point(QPointF widget_pos) const
{
    if (label_->pixmap().isNull())
        return {-1.0, -1.0};

    // label_->pos() is not zero: the viewer layout has a top margin. The rest
    // is the alignment offset the label actually applies.
    QPointF in_pixmap = widget_pos - QPointF(label_->pos()) - QPointF(pixmap_offset());
    return in_pixmap * page_image_scale();
}


const PDFViewer::Placement* PDFViewer::placement_at(QPointF image_pos) const
{
    for (const Placement& placement : placements_)
        if (QRectF(placement.target).contains(image_pos))
            return &placement;
    return nullptr;
}


QPixmap PDFViewer::compose_preview(int page_num, const function<QImage(int width)>& render) const
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    QPixmap preview = page_.img;
    QPainter painter(&preview);

    // In double page view the two segments of one page can be rendered at
    // different widths, so the page is rendered again whenever the width
    // changes.
    int rendered_width = 0;
    QImage rendered;
    for (const Placement& placement : placements_) {
        if (placement.page_num != page_num)
            continue;
        if (placement.page_width != rendered_width) {
            rendered = render(placement.page_width);
            rendered_width = placement.page_width;
        }
        if (!rendered.isNull())
            painter.drawImage(placement.target, rendered, placement.source);
    }
    return preview;
}


QPixmap PDFViewer::compose_drag_background(const Annotation& annotation)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    QPixmap background = page_.img;
    QPainter painter(&background);
    for (const Placement& placement : placements_) {
        if (placement.page_num != annotation.page_num_ || placement.pixels_per_point <= 0.0f)
            continue;

        auto [entry, added] = drag_images_.try_emplace(placement.page_width);
        if (added)
            entry->second = document_->render_annotation_drag_images(
                annotation.page_num_, placement.page_width, selected_annotation_, selected_annotation_original_x_,
                selected_annotation_original_y_);
        const Document::AnnotationDragImages& images = entry->second;
        if (!images.page.isNull())
            painter.drawImage(placement.target, images.page, placement.source);
    }
    return background;
}


vector<PDFViewer::DragSprite> PDFViewer::drag_sprites(const Annotation& annotation) const
{
    vector<DragSprite> sprites;
    for (const Placement& placement : placements_) {
        if (placement.page_num != annotation.page_num_ || placement.pixels_per_point <= 0.0f)
            continue;
        auto entry = drag_images_.find(placement.page_width);
        if (entry == drag_images_.end() || entry->second.annotation.isNull())
            continue;
        const Document::AnnotationDragImages& images = entry->second;

        // images.origin is the annotation's corner at its original position, in
        // whole page image pixels. PDF y runs up; image rows run down.
        float ppp = placement.pixels_per_point;
        QPoint moved(qRound((annotation.x_ - selected_annotation_original_x_) * ppp),
                     qRound((selected_annotation_original_y_ - annotation.y_) * ppp));
        QPoint corner = images.origin + moved - placement.source.topLeft() + placement.target.topLeft();
        sprites.push_back({&images.annotation, corner, placement.target});
    }
    return sprites;
}


void PDFViewer::paint_annotation_drag(QPainter& painter)
{
    if (!selected_annotation_moved_ || !selected_annotation_ || !document_ || page_.is_empty())
        return;
    double scale = page_image_scale();
    if (scale <= 0.0)
        return;

    for (const auto& annotation : document_->annotations()) {
        if (annotation.handle_ != selected_annotation_)
            continue;

        // Draw in pixels of page_.img, which the label shows at its device
        // pixel ratio, so each image pixel is one device pixel.
        painter.save();
        painter.translate(pixmap_offset());
        painter.scale(1.0 / scale, 1.0 / scale);
        for (const DragSprite& sprite : drag_sprites(annotation)) {
            painter.setClipRect(sprite.clip);
            painter.drawImage(sprite.corner, *sprite.image);
        }
        painter.setClipping(false);
        QPen pen(Qt::red, 1, Qt::DotLine);
        pen.setCosmetic(true);
        painter.setPen(pen);
        for (const QRect& box : calculate_annotation_bounding_boxes(annotation))
            painter.drawRect(box);
        painter.restore();
        return;
    }
}


bool PDFViewer::is_inside_page(const QPoint& widget_pos) const
{
    QPixmap displayed = label_->pixmap();
    if (displayed.isNull() || !document_)
        return false;

    const QRect page = page_pixmap_rect();
    return !page.isEmpty() && page.contains(to_pixmap_point(widget_pos));
}


QRect PDFViewer::page_pixmap_rect() const
{
    QPixmap displayed = label_->pixmap();
    if (displayed.isNull())
        return QRect();

    // Editing forces single page view, so the page is the whole image.
    return QRect(QPoint(0, 0), logical_size(displayed));
}


bool PDFViewer::is_crop_position_valid(DragKind kind, double position) const
{
    switch (kind) {
        case DragKind::CropTop:
        case DragKind::CropLeft: return position < 0.5;
        case DragKind::CropBottom:
        case DragKind::CropRight: return position > 0.5;
        default: return true;
    }
}


QSize PDFViewer::display_box_px() const
{
    if (!label_ || label_->width() <= 0 || label_->height() <= 0)
        return {};
    qreal dpr = label_->devicePixelRatioF();
    return QSize(qRound(static_cast<qreal>(label_->width()) * dpr), qRound(static_cast<qreal>(label_->height()) * dpr));
}


int PDFViewer::display_width_px() const
{
    QSize box = display_box_px();
    if (!box.isValid() || !document_)
        return 0;

    // The page has to fit the label in both directions; sizing it from the
    // width alone makes it taller than the label, which then clips the bottom.
    PageRenderer::Position pos = renderer_.index_to_position(renderer_.current_index());
    auto [page_w_pt, page_h_pt] = document_->get_page_dimensions_points(pos.physical_page);
    if (page_w_pt <= 0.0f || page_h_pt <= 0.0f)
        return box.width();

    int across = in_double_page_view() ? 2 : 1;
    double fit_w =
        min(static_cast<double>(box.width()), static_cast<double>(box.height()) * page_w_pt * across / page_h_pt);
    return static_cast<int>(fit_w / across);
}


int PDFViewer::zoomed_render_width(const PixmapPage& page, PageRenderer::SegmentRange seg, QSize box) const
{
    if (!config_->zoom_to_content() || force_full_page_ || !box.isValid() || page.is_empty())
        return 0;

    QRect crop = compute_display_rect(page, seg);
    if (crop.width() <= 0 || crop.height() <= 0)
        return 0;

    double scale =
        min(static_cast<double>(box.width()) / crop.width(), static_cast<double>(box.height()) / crop.height());
    if (scale <= 1.0)
        return 0;

    return qRound(static_cast<double>(page.width()) * scale);
}


void PDFViewer::update_image(const QString& message)
{
    SAFE_METHOD;
    TRACE_FUNCTION_MSG("{} {} page:{}", document_->name(), message.toStdString(), page_.page_num);
    REQUIRES(label_);
    REQUIRES(config_);

    if (page_.img.isNull()) {
        label_->setText(message.isEmpty() ? "Loading..." : message);
        label_->setAlignment(Qt::AlignCenter);
        label_->setStyleSheet("background-color: white; color: black; font-size: 16pt;");
        return;
    } else {
        label_->setStyleSheet("");
        label_->setAlignment(page_vertical_alignment() | page_alignment());
    }

    REQUIRES(document_);
    QSize max_size;
    if (config_->allow_oversize())
        max_size = label_->size();
    else
        max_size = page_.img.size().boundedTo(label_->size());

    // The typing preview, the moved annotation preview and the page all have
    // the layout of page_.img, so every overlay below uses page_.img pixels.
    // The device pixel ratio is set only after the overlays are drawn: Qt
    // applies the ratio to painting on the pixmap, which would move them.
    QPixmap scaled_pixmap = page_.img;
    if (preview_page_image_.has_value()) {
        scaled_pixmap = *preview_page_image_;
    } else if (selected_annotation_moved_ && selected_annotation_) {
        // The moved annotation and its box are drawn by paint_annotation_drag.
        for (const auto& a : document_->annotations()) {
            if (a.handle_ == selected_annotation_) {
                if (!drag_background_)
                    drag_background_ = compose_drag_background(a);
                scaled_pixmap = *drag_background_;
                break;
            }
        }
    }
    // Draw crosshair at last click position (for debugging annotation placement)
    if (ConfigFile::instance().debug_annotations() && !last_click_display_pos_.isNull()) {
        QPainter painter(&scaled_pixmap);
        painter.setPen(QPen(Qt::black, 1, Qt::DotLine));

        // Draw horizontal line
        painter.drawLine(0, last_click_display_pos_.y(), scaled_pixmap.width(), last_click_display_pos_.y());

        // Draw vertical line
        painter.drawLine(last_click_display_pos_.x(), 0, last_click_display_pos_.x(), scaled_pixmap.height());

        painter.end();
    }

    // Draw selection box around selected annotation only. A moved annotation's
    // box is drawn by paint_annotation_drag.
    if (selected_annotation_ && !selected_annotation_moved_) {
        QPainter painter(&scaled_pixmap);

        painter.setPen(QPen(Qt::red, 1, Qt::DotLine));

        // Find the selected annotation and draw dotted red box
        for (const auto& annotation : document_->annotations()) {
            if (annotation.handle_ == selected_annotation_) {
                for (const QRect& box : calculate_annotation_bounding_boxes(annotation))
                    painter.drawRect(box);
                break;
            }
        }
        painter.end();
    }

    scaled_pixmap.setDevicePixelRatio(devicePixelRatioF());
    label_->setPixmap(scaled_pixmap);
}


void PDFViewer::paint_edit_overlays(QPainter& painter)
{
    if (!page_break_edit_mode_ || !document_ || page_.is_empty())
        return;

    QPixmap displayed = label_->pixmap();
    if (displayed.isNull())
        return;

    const QSize shown = logical_size(displayed);
    if (shown.isEmpty())
        return;

    // The pixmap is aligned inside the label, and in two page view the edited
    // page is only part of it.
    const QRect page = page_pixmap_rect();
    if (page.isEmpty())
        return;

    const QPoint origin = pixmap_offset();
    const QRect area(origin.x() + page.x(), origin.y() + page.y(), page.width(), page.height());
    const int width = area.width();
    const int height = area.height();

    const auto y_of = [&](double normalized) {
        return area.y() + normalized_to_display_y(normalized, height);
    };
    const auto x_of = [&](double normalized) {
        return area.x() + normalized_to_display_x(normalized, width);
    };

    // Page break separators (blue).
    const auto& breaks = document_->performance_data().get_page_breaks(current_page());
    const bool dragging_break = (drag_kind_ == DragKind::Break);

    painter.setPen(QPen(Qt::blue, 1, Qt::SolidLine));
    for (double break_pos : breaks) {
        if (dragging_break && drag_is_existing_ && abs(break_pos - drag_original_position_) < 0.01)
            continue;

        const int y = y_of(break_pos);
        if (y >= area.y() && y < area.y() + height)
            painter.drawLine(area.x(), y, area.x() + width, y);
    }
    if (dragging_break) {
        const int y = y_of(drag_position_);
        if (y >= area.y() && y < area.y() + height)
            painter.drawLine(area.x(), y, area.x() + width, y);
    }

    // Paper crop lines (red) and the excluded regions hatch.
    const PaperCrop* stored = document_->performance_data().get_paper_crop(current_page());
    optional<double> top_line;
    optional<double> bottom_line;
    if (stored) {
        if (stored->top && !(drag_kind_ == DragKind::CropTop && drag_is_existing_))
            top_line = *stored->top;
        if (stored->bottom && !(drag_kind_ == DragKind::CropBottom && drag_is_existing_))
            bottom_line = *stored->bottom;
    }
    if (drag_kind_ == DragKind::CropTop)
        top_line = drag_position_;
    else if (drag_kind_ == DragKind::CropBottom)
        bottom_line = drag_position_;

    QBrush hatch(QColor(255, 0, 0, 60), Qt::BDiagPattern);

    // A crop line is used only on its own side of the page middle. The line
    // being dragged is drawn dashed with no hatch while it is on the other
    // side, which shows that releasing it there stores nothing.
    const auto draw_horizontal_crop = [&](double position, bool hatch_above, bool pending) {
        const bool valid = !pending || is_crop_position_valid(drag_kind_, position);
        const int y = clamp(y_of(position), area.y(), area.y() + height);

        if (valid && hatch_above && y > area.y())
            painter.fillRect(QRect(area.x(), area.y(), width, y - area.y()), hatch);
        if (valid && !hatch_above && y < area.y() + height)
            painter.fillRect(QRect(area.x(), y, width, area.y() + height - y), hatch);

        if (valid) {
            painter.setPen(QPen(Qt::red, 1, Qt::SolidLine));
            painter.drawLine(area.x(), y, area.x() + width, y);
        } else {
            // Wide magenta dashes stay visible on white paper and on a dark
            // page.
            painter.setPen(QPen(QColor(255, 0, 255), 3, Qt::DashLine));
            painter.drawLine(area.x(), y, area.x() + width, y);
        }
    };

    const auto draw_vertical_crop = [&](double position, bool hatch_left, bool pending) {
        const bool valid = !pending || is_crop_position_valid(drag_kind_, position);
        const int x = clamp(x_of(position), area.x(), area.x() + width);

        if (valid && hatch_left && x > area.x())
            painter.fillRect(QRect(area.x(), area.y(), x - area.x(), height), hatch);
        if (valid && !hatch_left && x < area.x() + width)
            painter.fillRect(QRect(x, area.y(), area.x() + width - x, height), hatch);

        if (valid) {
            painter.setPen(QPen(Qt::red, 1, Qt::SolidLine));
            painter.drawLine(x, area.y(), x, area.y() + height);
        } else {
            painter.setPen(QPen(QColor(255, 0, 255), 3, Qt::DashLine));
            painter.drawLine(x, area.y(), x, area.y() + height);
        }
    };

    if (top_line)
        draw_horizontal_crop(*top_line, true, drag_kind_ == DragKind::CropTop);
    if (bottom_line)
        draw_horizontal_crop(*bottom_line, false, drag_kind_ == DragKind::CropBottom);

    optional<double> left_line;
    optional<double> right_line;
    if (stored) {
        if (stored->left && !(drag_kind_ == DragKind::CropLeft && drag_is_existing_))
            left_line = *stored->left;
        if (stored->right && !(drag_kind_ == DragKind::CropRight && drag_is_existing_))
            right_line = *stored->right;
    }
    if (drag_kind_ == DragKind::CropLeft)
        left_line = drag_position_;
    else if (drag_kind_ == DragKind::CropRight)
        right_line = drag_position_;

    if (left_line)
        draw_vertical_crop(*left_line, true, drag_kind_ == DragKind::CropLeft);
    if (right_line)
        draw_vertical_crop(*right_line, false, drag_kind_ == DragKind::CropRight);
}


void PDFViewer::repaint_drag(double old_position, double new_position)
{
    const QRect page = page_pixmap_rect();
    if (page.isEmpty())
        return;

    const QPoint origin = pixmap_offset();
    const QRect area(origin.x() + page.x(), origin.y() + page.y(), page.width(), page.height());

    // Crossing the page middle changes which parts of the page are hatched, so
    // the whole page has to be painted again.
    if (is_crop_position_valid(drag_kind_, old_position) != is_crop_position_valid(drag_kind_, new_position)) {
        label_->update(area);
        return;
    }

    // Only the band between the old and the new line changes, plus the lines
    // themselves, so a drag does not repaint the whole page.
    if (drag_kind_ == DragKind::CropLeft || drag_kind_ == DragKind::CropRight) {
        const int old_x = area.x() + normalized_to_display_x(old_position, area.width());
        const int new_x = area.x() + normalized_to_display_x(new_position, area.width());
        const int left = min(old_x, new_x) - 2;
        const int width = abs(new_x - old_x) + 5;
        label_->update(QRect(left, area.y(), width, area.height()));
    } else {
        const int old_y = area.y() + normalized_to_display_y(old_position, area.height());
        const int new_y = area.y() + normalized_to_display_y(new_position, area.height());
        const int top = min(old_y, new_y) - 2;
        const int height = abs(new_y - old_y) + 5;
        label_->update(QRect(area.x(), top, area.width(), height));
    }
}


Qt::AlignmentFlag PDFViewer::page_alignment() const
{
    SAFE_METHOD;
    TRACE_CALL;
    REQUIRES_RET(config_, Qt::AlignmentFlag::AlignLeft);

    switch (config_->page_location()) {
        case PageLocation::Left: return Qt::AlignmentFlag::AlignLeft;
        default: return Qt::AlignmentFlag::AlignHCenter;
    }
}


Qt::AlignmentFlag PDFViewer::page_vertical_alignment() const
{
    SAFE_METHOD;
    TRACE_CALL;
    REQUIRES_RET(config_, Qt::AlignmentFlag::AlignTop);

    switch (config_->page_vertical_location()) {
        case PageVerticalLocation::Bottom: return Qt::AlignmentFlag::AlignBottom;
        default: return Qt::AlignmentFlag::AlignTop;
    }
}


void PDFViewer::set_text_annotation_mode(bool enabled)
{
    SAFE_METHOD;
    TRACE_CALL;
    text_annotation_mode_ = enabled;
    if (!enabled)
        pending_music_symbol_ = no_music_symbol;
    setCursor(enabled ? Qt::IBeamCursor : Qt::ArrowCursor);
}


void PDFViewer::set_pending_music_symbol(char32_t symbol)
{
    SAFE_METHOD;
    TRACE_FUNCTION_MSG("U+{:04X}", static_cast<int>(symbol));

    // Editor commits text via its focusOutEvent path, so dropping focus is
    // the public way to flush an in progress edit.
    if (annotation_editor_ && annotation_editor_->isVisible())
        annotation_editor_->clearFocus();

    pending_music_symbol_ = symbol;
    if (symbol != no_music_symbol)
        setCursor(Qt::IBeamCursor);
    else if (text_annotation_mode_)
        setCursor(Qt::IBeamCursor);
    else
        setCursor(Qt::ArrowCursor);
}

void PDFViewer::set_page_break_edit_mode(bool enabled)
{
    SAFE_METHOD;
    TRACE_CALL;
    page_break_edit_mode_ = enabled;
    // Always reset submode state; while editing we force full page display so
    // titles/footers are visible, then restore normal zoom on exit.
    page_break_sub_mode_ = PageBreakSubMode::EditBreaks;
    force_full_page_ = enabled;
    drag_kind_ = DragKind::None;
    drag_is_existing_ = false;
    setCursor(enabled ? Qt::CrossCursor : Qt::ArrowCursor);
    refresh();
    emit page_break_edit_mode_changed(enabled);
}


void PDFViewer::set_page_break_sub_mode(PageBreakSubMode mode)
{
    SAFE_METHOD;
    TRACE_CALL;
    if (!page_break_edit_mode_)
        return;
    if (page_break_sub_mode_ == mode)
        return;

    page_break_sub_mode_ = mode;
    drag_kind_ = DragKind::None;
    drag_is_existing_ = false;

    setCursor(page_break_cursor());

    // Submode switches only change interaction and cursor; the rendered page
    // is identical (edit mode always renders full page) and both break and
    // crop overlays are drawn in both submodes. Just repaint overlays.
    update_image();
    emit page_break_sub_mode_changed(mode);
}


Qt::CursorShape PDFViewer::page_break_cursor() const
{
    switch (page_break_sub_mode_) {
        case PageBreakSubMode::EditPaperCrop: return Qt::SplitVCursor;
        case PageBreakSubMode::EditPaperCropLR: return Qt::SplitHCursor;
        case PageBreakSubMode::EditBreaks: return Qt::CrossCursor;
    }

    return Qt::CrossCursor;
}


void PDFViewer::mousePressEvent(QMouseEvent* event)
{
    SAFE_METHOD;
    TRACE_FUNCTION;
    if (!document_)
        return;
    if (page_.is_empty())
        return;

    setFocus();

    if (event->button() == Qt::LeftButton && text_annotation_mode_) {
        QPointF image_pos = to_page_image_point(event->position());
        const Placement* placement = placement_at(image_pos);

        // A click beside the page, or on the line between two pages, places
        // nothing.
        if (!placement || placement->pixels_per_point <= 0.0f) {
            event->accept();
            return;
        }

        last_click_display_pos_ = image_pos.toPoint();
        last_click_target_ = get_click_target(event);

        // The editor draws in logical pixels.
        float points_to_pixels = placement->pixels_per_point / static_cast<float>(page_image_scale());
        annotation_editor_->set_dpi_scale(points_to_pixels);

        logger::debug("mousePressEvent annotation: event_pos=({},{}) image_pos=({:.1f},{:.1f}) points_to_pixels={:.3f}",
                      event->pos().x(), event->pos().y(), image_pos.x(), image_pos.y(), points_to_pixels);
        logger::debug("mousePressEvent annotation: last_click_target page={} x={:.1f} y={:.1f}",
                      last_click_target_.page_num, last_click_target_.points_x, last_click_target_.points_y);

        if (pending_music_symbol_ != no_music_symbol) {
            const FontInfo& fi = config_->annotation_font();
            auto [cr, cg, cb] = fi.color;
            if (!document_->add_music_symbol_annotation(last_click_target_.page_num, last_click_target_.points_x,
                                                        last_click_target_.points_y, pending_music_symbol_, fi.size, cr,
                                                        cg, cb))
                report_save_failure();
            // Redraw so the new symbol appears now rather than on the next page change.
            get_page(renderer_.current_index());
            // Stay in this mode so consecutive clicks place more of the same glyph.
            event->accept();
            return;
        }

        // The hot spot of the I-beam is its middle, so the click is the middle
        // of the text line. The baseline is (ascent - descent) / 2 below it.
        // The font's metrics are used, not the ink of the typed text, so the
        // line does not move while typing.
        const FontInfo& font = config_->annotation_font();
        float baseline_offset = (font_ascent(font.family, font.size) - font_descent(font.family, font.size)) / 2.0f;
        last_click_target_.points_y -= baseline_offset;

        // The editor puts its cursor's baseline at this point.
        QPoint editor_pos = event->pos() + QPoint(0, qRound(baseline_offset * points_to_pixels));

        annotation_editor_->start_editing(editor_pos);

        event->accept();
        return;
    } else if (event->button() == Qt::LeftButton && page_break_edit_mode_ &&
               page_break_sub_mode_ == PageBreakSubMode::EditBreaks) {
        // Left button adds or moves a page break
        if (!is_inside_page(event->pos()))
            return;

        const QRect page_rect = page_pixmap_rect();
        const int display_height = page_rect.height();
        const int click_y = to_pixmap_point(event->pos()).y() - page_rect.y();
        double normalized_pos = display_y_to_normalized(click_y, display_height);

        // Check if clicking near an existing break (within 5 pixels)
        const auto& breaks = document_->performance_data().get_page_breaks(current_page());
        double clicked_break = -1.0;
        for (double break_pos : breaks) {
            int break_y_display = normalized_to_display_y(break_pos, display_height);

            if (abs(click_y - break_y_display) <= 5) {
                clicked_break = break_pos;
                break;
            }
        }

        drag_kind_ = DragKind::Break;
        if (clicked_break >= 0.0) {
            // Clicked on an existing break. Start dragging it
            drag_is_existing_ = true;
            drag_position_ = clicked_break;
            drag_original_position_ = clicked_break;
        } else {
            // Clicked in empty space. Start creating a new break
            drag_is_existing_ = false;
            drag_position_ = normalized_pos;
        }

        update_image();
        event->accept();
        return;
    } else if (event->button() == Qt::RightButton && page_break_edit_mode_ &&
               page_break_sub_mode_ == PageBreakSubMode::EditBreaks) {
        // Right button deletes a page break
        if (!is_inside_page(event->pos()))
            return;

        const QRect page_rect = page_pixmap_rect();
        const int display_height = page_rect.height();
        const int click_y = to_pixmap_point(event->pos()).y() - page_rect.y();

        // Find and delete the break
        const auto& breaks = document_->performance_data().get_page_breaks(current_page());
        for (double break_pos : breaks) {
            int break_y_display = normalized_to_display_y(break_pos, display_height);

            if (abs(click_y - break_y_display) <= 5) {
                document_->performance_data().remove_page_break(current_page(), break_pos);
                document_->save_performance_data();
                update_image();
                break;
            }
        }

        event->accept();
        return;
    } else if (event->button() == Qt::LeftButton && page_break_edit_mode_ &&
               page_break_sub_mode_ == PageBreakSubMode::EditPaperCrop) {
        // Left button adds or moves a paper crop
        if (!is_inside_page(event->pos()))
            return;

        const QRect page_rect = page_pixmap_rect();
        const int display_height = page_rect.height();
        const int click_y = to_pixmap_point(event->pos()).y() - page_rect.y();
        double normalized_pos = display_y_to_normalized(click_y, display_height);

        // Hit test against existing crop lines first (5 pixel tolerance).
        const PaperCrop* crop = document_->performance_data().get_paper_crop(current_page());
        DragKind hit = DragKind::None;
        double hit_pos = 0.0;
        if (crop) {
            if (crop->top) {
                int top_y = normalized_to_display_y(*crop->top, display_height);
                if (abs(click_y - top_y) <= 5) {
                    hit = DragKind::CropTop;
                    hit_pos = *crop->top;
                }
            }
            if (hit == DragKind::None && crop->bottom) {
                int bot_y = normalized_to_display_y(*crop->bottom, display_height);
                if (abs(click_y - bot_y) <= 5) {
                    hit = DragKind::CropBottom;
                    hit_pos = *crop->bottom;
                }
            }
        }

        if (hit != DragKind::None) {
            drag_kind_ = hit;
            drag_is_existing_ = true;
            drag_position_ = hit_pos;
            drag_original_position_ = hit_pos;
        } else {
            // No hit. Decide by which half of the page was clicked.
            drag_kind_ = (normalized_pos < 0.5) ? DragKind::CropTop : DragKind::CropBottom;
            drag_is_existing_ = false;
            drag_position_ = normalized_pos;
        }

        update_image();
        event->accept();
        return;
    } else if (event->button() == Qt::RightButton && page_break_edit_mode_ &&
               page_break_sub_mode_ == PageBreakSubMode::EditPaperCrop) {
        // Right button deletes a paper crop
        if (!is_inside_page(event->pos()))
            return;

        const QRect page_rect = page_pixmap_rect();
        const int display_height = page_rect.height();
        const int click_y = to_pixmap_point(event->pos()).y() - page_rect.y();

        const PaperCrop* crop = document_->performance_data().get_paper_crop(current_page());
        if (crop) {
            bool deleted = false;
            if (crop->top) {
                int top_y = normalized_to_display_y(*crop->top, display_height);
                if (abs(click_y - top_y) <= 5) {
                    document_->performance_data().clear_paper_crop(current_page(), &PaperCrop::top);
                    deleted = true;
                }
            }
            if (!deleted && crop->bottom) {
                int bot_y = normalized_to_display_y(*crop->bottom, display_height);
                if (abs(click_y - bot_y) <= 5) {
                    document_->performance_data().clear_paper_crop(current_page(), &PaperCrop::bottom);
                    deleted = true;
                }
            }
            if (deleted) {
                document_->save_performance_data();
                update_image();
            }
        }

        event->accept();
        return;
    } else if (event->button() == Qt::LeftButton && page_break_edit_mode_ &&
               page_break_sub_mode_ == PageBreakSubMode::EditPaperCropLR) {
        if (!is_inside_page(event->pos()))
            return;

        const QRect page_rect = page_pixmap_rect();
        const int display_width = page_rect.width();
        const int click_x = to_pixmap_point(event->pos()).x() - page_rect.x();
        double normalized_pos = display_x_to_normalized(click_x, display_width);

        const PaperCrop* crop = document_->performance_data().get_paper_crop(current_page());
        DragKind hit = DragKind::None;
        double hit_pos = 0.0;
        if (crop) {
            if (crop->left) {
                int left_x = normalized_to_display_x(*crop->left, display_width);
                if (abs(click_x - left_x) <= 5) {
                    hit = DragKind::CropLeft;
                    hit_pos = *crop->left;
                }
            }
            if (hit == DragKind::None && crop->right) {
                int right_x = normalized_to_display_x(*crop->right, display_width);
                if (abs(click_x - right_x) <= 5) {
                    hit = DragKind::CropRight;
                    hit_pos = *crop->right;
                }
            }
        }

        if (hit != DragKind::None) {
            drag_kind_ = hit;
            drag_is_existing_ = true;
            drag_position_ = hit_pos;
            drag_original_position_ = hit_pos;
        } else {
            drag_kind_ = (normalized_pos < 0.5) ? DragKind::CropLeft : DragKind::CropRight;
            drag_is_existing_ = false;
            drag_position_ = normalized_pos;
        }

        update_image();
        event->accept();
        return;
    } else if (event->button() == Qt::RightButton && page_break_edit_mode_ &&
               page_break_sub_mode_ == PageBreakSubMode::EditPaperCropLR) {
        if (!is_inside_page(event->pos()))
            return;

        const QRect page_rect = page_pixmap_rect();
        const int display_width = page_rect.width();
        const int click_x = to_pixmap_point(event->pos()).x() - page_rect.x();

        const PaperCrop* crop = document_->performance_data().get_paper_crop(current_page());
        if (crop) {
            bool deleted = false;
            if (crop->left) {
                int left_x = normalized_to_display_x(*crop->left, display_width);
                if (abs(click_x - left_x) <= 5) {
                    document_->performance_data().clear_paper_crop(current_page(), &PaperCrop::left);
                    deleted = true;
                }
            }
            if (!deleted && crop->right) {
                int right_x = normalized_to_display_x(*crop->right, display_width);
                if (abs(click_x - right_x) <= 5) {
                    document_->performance_data().clear_paper_crop(current_page(), &PaperCrop::right);
                    deleted = true;
                }
            }
            if (deleted) {
                document_->save_performance_data();
                update_image();
            }
        }

        event->accept();
        return;
    } else if (event->button() == Qt::RightButton && selected_annotation_) {
        // Right click on the selected annotation opens a per annotation font
        // picker. Changes apply only to this annotation; global config is
        // untouched.
        Handle clicked = find_annotation_at_point(event);
        if (clicked && clicked == selected_annotation_) {
            const Annotation* current = nullptr;
            for (const auto& a : document_->annotations())
                if (a.handle_ == selected_annotation_) {
                    current = &a;
                    break;
                }
            if (current) {
                auto picked = MusicReader::show_font_picker(this, current->font_info_);
                if (picked) {
                    if (document_->change_annotation_font(selected_annotation_, *picked))
                        get_page(renderer_.current_index());
                    else
                        report_save_failure();
                }
            }
            event->accept();
            return;
        }
    } else if (event->button() == Qt::LeftButton) {
        // Handle annotation selection and dragging
        Handle clicked_annotation = find_annotation_at_point(event);
        if (clicked_annotation) {
            if (clicked_annotation != selected_annotation_)
                select_annotation(clicked_annotation);
            dragging_annotation_ = true;
            drag_started_ = false;
            drag_start_pos_ = event->pos();
            setFocus();
            event->accept();
            return;
        } else {
            // Clicked elsewhere so clear the selection
            clear_selection();
        }
    }

    QWidget::mousePressEvent(event);
}


void PDFViewer::mouseMoveEvent(QMouseEvent* event)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (drag_kind_ != DragKind::None) {
        // A drag that leaves the page image keeps the line where it was.
        if (!is_inside_page(event->pos())) {
            setCursor(Qt::ForbiddenCursor);
            event->accept();
            return;
        }

        const QRect page_rect = page_pixmap_rect();
        if (page_rect.isEmpty()) {
            event->accept();
            return;
        }

        const QPoint pixmap_point = to_pixmap_point(event->pos()) - page_rect.topLeft();
        const double previous_position = drag_position_;

        double normalized_pos;
        if (drag_kind_ == DragKind::CropLeft || drag_kind_ == DragKind::CropRight)
            normalized_pos = display_x_to_normalized(pixmap_point.x(), page_rect.width());
        else
            normalized_pos = display_y_to_normalized(pixmap_point.y(), page_rect.height());

        drag_position_ = normalized_pos;

        // The cursor says whether releasing here keeps the line; the color of
        // the line says the same.
        setCursor(is_crop_position_valid(drag_kind_, normalized_pos) ? page_break_cursor() : Qt::ForbiddenCursor);

        repaint_drag(previous_position, normalized_pos);
        event->accept();
        return;
    }

    if (page_break_edit_mode_)
        setCursor(is_inside_page(event->pos()) ? page_break_cursor() : Qt::ForbiddenCursor);

    if (dragging_annotation_ && selected_annotation_) {
        // The threshold keeps a click from moving the annotation; once the drag
        // has started, every mouse move moves it, so it does not trail behind.
        QPoint delta = event->pos() - drag_start_pos_;
        if (drag_started_ || delta.manhattanLength() > 3) {
            drag_started_ = true;
            move_selected_annotation(delta.x(), delta.y());
            drag_start_pos_ = event->pos();
        }
        event->accept();
        return;
    }

    QWidget::mouseMoveEvent(event);
}


void PDFViewer::mouseReleaseEvent(QMouseEvent* event)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (event->button() == Qt::LeftButton && drag_kind_ != DragKind::None) {
        const int page = current_page();
        auto& perf = document_->performance_data();

        if (!is_inside_page(event->pos())) {
            drag_kind_ = DragKind::None;
            drag_is_existing_ = false;
            setCursor(page_break_cursor());
            update_image();
            event->accept();
            return;
        }

        if (!is_crop_position_valid(drag_kind_, drag_position_)) {
            drag_kind_ = DragKind::None;
            drag_is_existing_ = false;
            setCursor(page_break_cursor());
            update_image();
            event->accept();
            return;
        }

        switch (drag_kind_) {
            case DragKind::Break: {
                if (drag_is_existing_)
                    perf.remove_page_break(page, drag_original_position_);
                perf.add_page_break(page, drag_position_);
                break;
            }
            case DragKind::CropTop: {
                // Clamp above any existing bottom crop on this page.
                double pos = drag_position_;
                if (const PaperCrop* existing = perf.get_paper_crop(page); existing && existing->bottom) {
                    double limit = *existing->bottom - 1e-4;
                    if (pos >= limit)
                        pos = max(0.0, limit);
                }
                perf.set_paper_crop(page, &PaperCrop::top, pos);
                break;
            }
            case DragKind::CropBottom: {
                // Clamp below any existing top crop on this page.
                double pos = drag_position_;
                if (const PaperCrop* existing = perf.get_paper_crop(page); existing && existing->top) {
                    double limit = *existing->top + 1e-4;
                    if (pos <= limit)
                        pos = min(1.0, limit);
                }
                perf.set_paper_crop(page, &PaperCrop::bottom, pos);
                break;
            }
            case DragKind::CropLeft: {
                double pos = drag_position_;
                if (const PaperCrop* existing = perf.get_paper_crop(page); existing && existing->right) {
                    double limit = *existing->right - 1e-4;
                    if (pos >= limit)
                        pos = max(0.0, limit);
                }
                perf.set_paper_crop(page, &PaperCrop::left, pos);
                break;
            }
            case DragKind::CropRight: {
                double pos = drag_position_;
                if (const PaperCrop* existing = perf.get_paper_crop(page); existing && existing->left) {
                    double limit = *existing->left + 1e-4;
                    if (pos <= limit)
                        pos = min(1.0, limit);
                }
                perf.set_paper_crop(page, &PaperCrop::right, pos);
                break;
            }
            case DragKind::None: break;
        }

        document_->save_performance_data();

        drag_kind_ = DragKind::None;
        drag_is_existing_ = false;
        setCursor(page_break_cursor());
        update_image();
        event->accept();
        return;
    }

    if (event->button() == Qt::LeftButton && dragging_annotation_) {
        dragging_annotation_ = false;
        event->accept();
        return;
    }

    QWidget::mouseReleaseEvent(event);
}

void PDFViewer::on_annotation_text_finished(const QString& text)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    // Clear preview state before adding annotation so any update_image() calls show actual page
    preview_page_image_.reset();
    annotation_editor_->set_preview_mode(false);

    if (!text.trimmed().isEmpty() && last_click_target_.page_num > 0) {

        const FontInfo& font_info = config_->annotation_font();

        // Use MuPDF's own font metrics for accurate sizing
        float width_points = text_width(font_info.family, font_info.size, text.toStdString());
        float height_points = text_height(font_info.family, font_info.size);

        Annotation annotation(text.toStdString(), last_click_target_.page_num, last_click_target_.points_x,
                              last_click_target_.points_y, width_points, height_points, font_info);
        if (document_->add_annotation(annotation))
            get_page(renderer_.current_index());
        else
            report_save_failure();
    }

    setFocus(); // Return focus so we can receive Escape key
    // Stay in annotation mode. The user can click again to add more annotations
}


void PDFViewer::on_annotation_text_cancelled()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    preview_page_image_.reset();
    annotation_editor_->set_preview_mode(false);
    text_annotation_mode_ = false;
    setCursor(Qt::ArrowCursor);
    emit annotation_mode_changed(false);
}


void PDFViewer::on_annotation_text_changed(const QString& text)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (!document_ || last_click_target_.page_num <= 0)
        return;

    // Build a preview annotation with current text
    const FontInfo& font_info = config_->annotation_font();

    // Use MuPDF metrics for accurate sizing
    string measure_text = text.isEmpty() ? "M" : text.toStdString();
    float width_points = text_width(font_info.family, font_info.size, measure_text);
    float height_points = text_height(font_info.family, font_info.size);

    // Pass the raw click coordinates as the baseline. render_page_with_preview_annotation
    // positions the rect so the baseline lands at the click point
    Annotation preview_annotation(text.toStdString(), last_click_target_.page_num, last_click_target_.points_x,
                                  last_click_target_.points_y, // raw baseline in PDF coords
                                  width_points, height_points, font_info);

    int page_num = last_click_target_.page_num;
    preview_page_image_ = compose_preview(page_num, [&](int width) {
        return document_->render_page_with_preview_annotation(page_num, width, preview_annotation);
    });
    annotation_editor_->set_preview_mode(true);
    update_image();
}


PDFViewer::ClickTarget PDFViewer::get_click_target(QMouseEvent* event) const
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (!document_)
        return {};

    QPointF image_pos = to_page_image_point(event->position());
    const Placement* placement = placement_at(image_pos);
    if (!placement || placement->pixels_per_point <= 0.0f)
        return {};

    // The render path copies source to target at the same size, so the offset
    // into target is the offset into source.
    QPointF page_pos = QPointF(placement->source.topLeft()) + (image_pos - QPointF(placement->target.topLeft()));

    // PDF points have their origin at the bottom of the page.
    float height_points = document_->get_page_dimensions_points(placement->page_num).second;
    float points_x = static_cast<float>(page_pos.x()) / placement->pixels_per_point;
    float points_y = height_points - static_cast<float>(page_pos.y()) / placement->pixels_per_point;
    return {placement->page_num, points_x, points_y};
}


vector<QRect> PDFViewer::calculate_annotation_bounding_boxes(const Annotation& annotation) const
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    float height_points = document_->get_page_dimensions_points(annotation.page_num_).second;

    // Use the on disk /Rect (x_, width_, rect_top_pdf_, height_) for both text
    // and music symbol annotations. Synthesising bounds from font metrics
    // (font_ascent/descent/text_width) only matches when the /DA font name is
    // one we recognise; Foxit and other editors write names like "Helv" that
    // fall through to defaults and place the box well off the glyph.
    float pad = annotation.is_music_symbol_ ? music_selection_pad_pt : 0.0f;
    float annot_x_left = annotation.x_ - pad;
    float annot_x_right = annotation.x_ + annotation.width_ + pad;
    float annot_top_pdf = annotation.rect_top_pdf_ + pad;
    float annot_bottom_pdf = annotation.rect_top_pdf_ - annotation.height_ - pad;

    vector<QRect> boxes;
    for (const Placement& placement : placements_) {
        if (placement.page_num != annotation.page_num_ || placement.pixels_per_point <= 0.0f)
            continue;

        // The box in pixels of the whole page image. PDF y runs up from the
        // bottom of the page; image rows run down from the top.
        float ppp = placement.pixels_per_point;
        QRectF page_box(QPointF(annot_x_left * ppp, (height_points - annot_top_pdf) * ppp),
                        QPointF(annot_x_right * ppp, (height_points - annot_bottom_pdf) * ppp));

        // Each segment of a page shows only its own rows, so segments a and b
        // can each show part of one annotation.
        QRect shown = page_box.toAlignedRect() & placement.source;
        if (!shown.isEmpty())
            boxes.push_back(shown.translated(placement.target.topLeft() - placement.source.topLeft()));
    }
    return boxes;
}


Handle PDFViewer::find_annotation_at_point(QMouseEvent* event) const
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    // The annotations of a read-only PDF cannot be selected, so they cannot be
    // moved, deleted or given a new font.
    if (!document_ || document_->is_read_only())
        return Handle();

    // Use get_click_target to convert click to PDF points (handles zoom, alignment, etc.)
    ClickTarget click = get_click_target(event);
    if (click.page_num <= 0)
        return Handle();

    // Check all annotations on the clicked page
    logger::debug("find_annotation_at_point: click at page={} x={:.1f} y={:.1f}", click.page_num, click.points_x,
                  click.points_y);
    for (const auto& annotation : document_->annotations()) {
        if (annotation.page_num_ != click.page_num)
            continue;

        // Use the on disk /Rect (same hit test Foxit/Acrobat do). Pad music
        // glyphs so the click target doesn't fall on the ink itself; text
        // annotations store a /Rect tight to the ink and need no padding.
        float pad = annotation.is_music_symbol_ ? music_selection_pad_pt : 0.0f;
        float annot_left = annotation.x_ - pad;
        float annot_right = annotation.x_ + annotation.width_ + pad;
        float annot_top = annotation.rect_top_pdf_ + pad;
        float annot_bottom = annotation.rect_top_pdf_ - annotation.height_ - pad;

        logger::debug("  annotation '{}': x={:.1f} y={:.1f} bounds=[{:.1f},{:.1f}]-[{:.1f},{:.1f}]", annotation.text_,
                      annotation.x_, annotation.y_, annot_left, annot_bottom, annot_right, annot_top);

        if (click.points_x >= annot_left && click.points_x <= annot_right && click.points_y >= annot_bottom &&
            click.points_y <= annot_top) {
            logger::debug("  -> HIT");
            return annotation.handle_;
        }
    }

    logger::debug("  -> no annotation found");
    return Handle(); // No annotation found
}


void PDFViewer::select_annotation(const Handle& handle)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    // Flush any pending move from previously selected annotation
    flush_pending_annotation_move();

    selected_annotation_ = handle;
    selected_annotation_moved_ = false;
    drag_images_.clear();
    drag_background_.reset();

    // Capture original position for later save
    if (document_) {
        for (const auto& ann : document_->annotations()) {
            if (ann.handle_ == handle) {
                selected_annotation_original_x_ = ann.x_;
                selected_annotation_original_y_ = ann.y_;
                break;
            }
        }
    }

    update_image(); // Refresh to show selection
}


void PDFViewer::clear_selection()
{
    SAFE_METHOD;
    TRACE_CALL;

    if (!selected_annotation_)
        return;

    flush_pending_annotation_move();
    selected_annotation_.clear();
    drag_images_.clear();
    drag_background_.reset();
    update_image(); // Refresh to hide selection
}


void PDFViewer::move_selected_annotation(int dx_pixels, int dy_pixels)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (!selected_annotation_ || !document_)
        return;

    // Find the selected annotation to get its current position
    const Annotation* annotation = nullptr;
    for (const auto& ann : document_->annotations()) {
        if (ann.handle_ == selected_annotation_) {
            annotation = &ann;
            break;
        }
    }
    if (!annotation)
        return;

    // Every placement of one page has the same scale, so the first one serves.
    auto placement = ranges::find(placements_, annotation->page_num_, &Placement::page_num);
    if (placement == placements_.end() || placement->pixels_per_point <= 0.0f)
        return;

    // dx_pixels and dy_pixels are logical pixels of the label.
    float points_per_pixel = static_cast<float>(page_image_scale()) / placement->pixels_per_point;
    float dx_points = dx_pixels * points_per_pixel;
    float dy_points = dy_pixels * points_per_pixel;

    // PDF y-axis is from bottom, so positive dy_pixels (down on screen) means negative dy_points
    float new_x = annotation->x_ + dx_points;
    float new_y = annotation->y_ - dy_points;

    // The first move shows the page without the annotation, once; after that
    // the label is painted again, and paint_annotation_drag draws the
    // annotation at its new position. The whole label is painted: that takes
    // about 1 ms, so painting a smaller area gains nothing.
    bool was_moved = selected_annotation_moved_;
    document_->move_annotation_in_memory(selected_annotation_, new_x, new_y);
    selected_annotation_moved_ = true;
    if (was_moved)
        label_->update();
    else
        update_image();
}


void PDFViewer::flush_pending_annotation_move()
{
    SAFE_METHOD;
    TRACE_CALL;

    if (!selected_annotation_moved_ || !selected_annotation_ || !document_)
        return;

    if (!save_pending_annotation_move()) {
        report_save_failure();
        return;
    }

    // Reload page so annotation renders in new position
    get_page(renderer_.current_index());
}


bool PDFViewer::save_pending_annotation_move()
{
    if (!selected_annotation_moved_ || !selected_annotation_ || !document_)
        return true;

    selected_annotation_moved_ = false;
    return document_->save_moved_annotation(selected_annotation_, selected_annotation_original_x_,
                                            selected_annotation_original_y_);
}


void PDFViewer::report_save_failure()
{
    // The reload replaces the annotations, so the selection is dropped.
    selected_annotation_.clear();
    selected_annotation_moved_ = false;
    drag_images_.clear();
    drag_background_.reset();
    emit save_failed(document_->filename());
}


void PDFViewer::force_redraw()
{
    if (label_)
        label_->repaint();
}


void PDFViewer::set_physical_page(int physical_page)
{
    SAFE_METHOD;
    TRACE_FUNCTION_MSG("physical_page={}", physical_page);

    renderer_.goto_physical_page(physical_page);
}


PerformanceMode::Mode PDFViewer::performance_mode() const
{
    SAFE_METHOD;
    return PerformanceMode::get();
}
