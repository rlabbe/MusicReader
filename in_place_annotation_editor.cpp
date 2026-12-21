#include "in_place_annotation_editor.h"
#include "annotation_coords.h"
#include "config_file.h"
#include "logger.h"

using namespace std;

// InPlaceAnnotationEditor Design
// ==============================
//
// A text input widget overlaid on the PDF view. It captures keystrokes and
// shows the text with Qt's font while the user edits. MuPDF renders the
// preview and the final annotation because Qt and MuPDF use different font
// metrics, so Qt rendered text would not match the PDF position or size.
//
// How it works:
// 1. User clicks on the PDF in annotation mode; start_editing() positions the
//    widget at the click.
// 2. As the user types, text_changed_for_preview triggers a MuPDF preview.
// 3. set_preview_mode(true) makes the Qt text transparent and keeps the
//    cursor visible, so only the MuPDF preview shows.
// 4. Enter or focus loss finishes editing; Escape also exits annotation mode.
//
// Key signals:
// - text_changed_for_preview: emitted when the text changes, for the preview
// - editing_finished: emitted when editing ends
// - escape_pressed: emitted when Escape exits annotation mode

InPlaceAnnotationEditor::InPlaceAnnotationEditor(ConfigFile* config, QWidget* parent)
    : QTextEdit(parent)
    , config_(config)
{
    setFrameStyle(QFrame::NoFrame);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setLineWrapMode(QTextEdit::NoWrap);
    setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Minimum);

    const FontInfo& font_info = config_->annotation_font();
    QString qt_font_name = pdf_font_to_qt_font(font_info.family);
    QFont font(qt_font_name, static_cast<int>(font_info.size));
    setFont(font);

    auto [r, g, b] = font_info.color;
    QString color_str = QString("rgb(%1, %2, %3)").arg(r).arg(g).arg(b);
    setStyleSheet(QString("background-color: transparent; border: none; color: %1;").arg(color_str));

    connect(this, &QTextEdit::textChanged, this, &InPlaceAnnotationEditor::on_text_changed);

    hide();
}


void InPlaceAnnotationEditor::start_editing(const QPoint& position, const QString& initial_text)
{
    editing_finished_ = false;
    setReadOnly(false);
    setAttribute(Qt::WA_TransparentForMouseEvents, false);

    const FontInfo& font_info = config_->annotation_font();
    float scaled_font_size = font_info.size * dpi_scale_;

    // Set Qt font for cursor display (text will be transparent in preview mode)
    QString qt_font_name = pdf_font_to_qt_font(font_info.family);
    QFont scaled_font(qt_font_name);
    scaled_font.setPixelSize(static_cast<int>(scaled_font_size));
    setFont(scaled_font);

    auto [r, g, b] = font_info.color;
    QString color_str = QString("rgb(%1, %2, %3)").arg(r).arg(g).arg(b);
    setStyleSheet(QString("background-color: transparent; border: none; color: %1;").arg(color_str));

    setPlainText(initial_text);

    // Size widget using MuPDF metrics to match rendered preview
    string measure_text = initial_text.isEmpty() ? "M" : initial_text.toStdString();
    float width = text_width(font_info.family, scaled_font_size, measure_text);
    float height = text_height(font_info.family, scaled_font_size);

    int doc_margin = static_cast<int>(document()->documentMargin());
    int widget_width = static_cast<int>(width) + 2 * doc_margin + 4;
    int widget_height = static_cast<int>(height) + 2 * doc_margin + 4;
    resize(widget_width, widget_height);

    // QTextEdit draws the cursor at doc_margin + QFontMetrics::ascent() from
    // widget top. To place the cursor baseline at position.y(), the widget top
    // must be position.y() - doc_margin - qt_ascent.
    QFontMetrics fm(scaled_font);
    QPoint editor_pos;
    editor_pos.setX(position.x() - doc_margin);
    editor_pos.setY(position.y() - doc_margin - fm.ascent());

    move(editor_pos);

    show();
    setFocus();
    selectAll();
}

void InPlaceAnnotationEditor::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        finish_editing();
        return;
    }
    if (event->key() == Qt::Key_Escape) {
        emit escape_pressed(); // Signal to exit annotation mode BEFORE finishing (prevents reentry)
        finish_editing();
        return;
    }
    QTextEdit::keyPressEvent(event);

    resize_to_content();
}

void InPlaceAnnotationEditor::focusOutEvent(QFocusEvent* event)
{
    // qDebug() << "focusOutEvent triggered";
    finish_editing();
    QTextEdit::focusOutEvent(event);
}

void InPlaceAnnotationEditor::paintEvent(QPaintEvent* event)
{
    QTextEdit::paintEvent(event);
    if (config_->debug_annotations()) {
        QPainter painter(viewport());
        painter.setPen(QPen(Qt::black, 1, Qt::DotLine));
        painter.drawRect(rect().adjusted(0, 0, -1, -1));
    }
}


void InPlaceAnnotationEditor::finish_editing()
{
    if (editing_finished_)
        return;
    editing_finished_ = true;
    emit editing_finished(toPlainText());

    if (config_->debug_annotations()) {
        setReadOnly(true);
        setStyleSheet(QString("background-color: transparent; border: none; color: blue;"));
        setAttribute(Qt::WA_TransparentForMouseEvents, true); // Prevent editor from blocking clicks
    } else {
        hide();
        setAttribute(Qt::WA_TransparentForMouseEvents, true); // Prevent hidden editor from blocking clicks
    }
}

void InPlaceAnnotationEditor::resize_to_content()
{
    const FontInfo& font_info = config_->annotation_font();
    float scaled_font_size = font_info.size * dpi_scale_;

    // Size widget using MuPDF metrics to match rendered preview
    QString text = toPlainText();
    string measure_text = text.isEmpty() ? "M" : text.toStdString();
    float width = text_width(font_info.family, scaled_font_size, measure_text);
    float height = text_height(font_info.family, scaled_font_size);

    int doc_margin = static_cast<int>(document()->documentMargin());
    int widget_width = static_cast<int>(width) + 2 * doc_margin + 4;
    int widget_height = static_cast<int>(height) + 2 * doc_margin + 4;

    QPoint current_pos = pos();
    resize(widget_width, widget_height);
    move(current_pos);
}


void InPlaceAnnotationEditor::on_text_changed()
{
    if (!editing_finished_)
        emit text_changed_for_preview(toPlainText());
}


void InPlaceAnnotationEditor::set_preview_mode(bool enabled)
{
    if (enabled) {
        // Make text invisible so only MuPDF preview shows, but keep cursor visible
        setStyleSheet("background-color: transparent; border: none; color: transparent;");
        // Keep cursor visible by making it opaque
        setCursorWidth(2);
    } else {
        // Restore normal text color
        const FontInfo& font_info = config_->annotation_font();
        auto [r, g, b] = font_info.color;
        QString color_str = QString("rgb(%1, %2, %3)").arg(r).arg(g).arg(b);
        setStyleSheet(QString("background-color: transparent; border: none; color: %1;").arg(color_str));
    }
}
