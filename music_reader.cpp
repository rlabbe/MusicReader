
#include "music_reader.h"
#include "logger.h"
#include <windows.h>
#include <psapi.h>
#include <iostream>
#include <QtWidgets>
#include <QtConcurrent/QtConcurrent>

#include "bookmark_treewidget.h"
#include "document.h"
#include "document_info.h"
#include "bookmark_panel.h"
#include "pdf_viewer.h"
#include "performance_mode.h"
#include "exception_logger.h"
#include "status_bar.h"
#include "config_dialog.h"
#include "create_book_dialog.h"
#include "export_musescore_dialog.h"
#include "fast_file_search_dialog.h"
#include "qt_utils.h"
#include "utils.h"
#include "fullscreen_exit_button.h"
#include "vertical_tabs_widget.h"
#include "horizontal_tabs_widget.h"
#include "detachable_tab_bar.h"
#include "detached_window.h"
#include "file_viewer.h"
#include "requires.h"
#include "dev_status_dialog.h"
#include "tour_dialog.h"
#include "wait_cursor.h"
#include "font_info.h"
#include "poly_metronome_dialog.h"
#include "poly_metronome.h"

using namespace std;
namespace fs = std::filesystem;

constexpr int hide_mouse_timeout_ms = 5000;

namespace {
// QMenu subclass that keeps itself open when the user toggles a checkable
// action. Used by the "Open Recent" menu so the user can check multiple items
// before committing via the "Open Selected" action.
class StayOpenMenu : public QMenu {
public:
    using QMenu::QMenu;

protected:
    void mouseReleaseEvent(QMouseEvent* event) override
    {
        QAction* action = activeAction();
        if (action && action->isCheckable() && action->isEnabled()) {
            action->trigger();
            return;
        }
        QMenu::mouseReleaseEvent(event);
    }
};
} // namespace

MusicReader::MusicReader(QWidget* parent)
    : QMainWindow(parent)
    , config_(ConfigFile::instance())
{
    update_logging_level();
    setup_UI();
}

MusicReader::~MusicReader()
{
    // Detached windows are top level and not owned by the main window. Delete
    // them here so their viewers save the documents before the app exits.
    for (auto* window : detached_windows_)
        disconnect(window, nullptr, this, nullptr);

    for (auto* window : detached_windows_)
        delete window;

    detached_windows_.clear();
}

PDFViewer* MusicReader::current_tab() const
{
    SAFE_METHOD;

    if (!tab_widget_)
        return nullptr;

    // While a tab is removed, currentIndex() still names the closed page and
    // its widget is already gone; currentWidget() returns the page the stacked
    // layout is switching to.
    QWidget* page = tab_widget_->currentWidget();
    if (!page)
        return nullptr;

    for (QObject* child : page->children()) {
        if (auto* viewer = qobject_cast<PDFViewer*>(child))
            return viewer;
    }
    return nullptr;
}

shared_ptr<Document> MusicReader::current_document(const string& log_msg) const
{
    SAFE_METHOD;

    PDFViewer* tab = current_tab();
    if (tab)
        return tab->document();

    if (!log_msg.empty())
        logger::error(log_msg);
    return nullptr;
}

pair<int, bool> MusicReader::current_page(const string& log_msg) const
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    PDFViewer* viewer = current_viewer(log_msg);
    if (viewer)
        return {viewer->current_page(), true};

    if (!log_msg.empty())
        logger::error(log_msg);
    return {1, false};
}

fs::path MusicReader::current_document_name() const
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    auto doc = current_document();
    return doc ? doc->filename() : fs::path();
}

shared_ptr<Document> MusicReader::document_at(int index) const
{
    SAFE_METHOD;

    PDFViewer* tab = viewer_tab(index);
    return tab ? tab->document() : nullptr;
}

PDFViewer* MusicReader::viewer_tab(int index) const
{
    SAFE_METHOD;

    try {
        QWidget* tab = tab_widget_->widget(index);
        if (!tab)
            return nullptr;
        for (QObject* child : tab->children()) {
            if (auto* viewer = qobject_cast<PDFViewer*>(child))
                return viewer;
        }
    } catch (...) {
        return nullptr;
    }
    return nullptr;
}

PDFViewer* MusicReader::current_viewer(const string& log_err) const
{
    SAFE_METHOD;
    try {
        PDFViewer* tab = current_tab();
        if (tab)
            return tab;

        if (!log_err.empty())
            logger::error(log_err);
    } catch (...) {
        if (!log_err.empty())
            logger::error(log_err);
    }
    return nullptr;
}

void MusicReader::on_reload_document()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    PDFViewer* viewer = current_viewer();
    if (!viewer)
        return;

    reload_viewer(viewer, UnsavedChanges::Save);

    // The tab probably didn't change, but this ensures everything gets redrawn (page numbers, bookmarks, etc)
    on_tab_current_changed();
}

void MusicReader::reload_or_open_pdf_in_tab(const fs::path& filename)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    PDFViewer* viewer = open_viewer(filename);
    if (!viewer) {
        open_pdf_in_tab(filename);
        return;
    }

    reload_viewer(viewer, UnsavedChanges::Save);
    focus_viewer(viewer);

    // The tab was probably already current, so no tab change redrew the UI.
    on_tab_current_changed();
}

void MusicReader::reload_open_pdf(const fs::path& filename)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    PDFViewer* viewer = open_viewer(filename);
    if (!viewer)
        return;

    reload_viewer(viewer, UnsavedChanges::Discard);

    // Reloading does not switch tabs, so the window is not updated for the new
    // document unless this is called. A tab in the background is updated when
    // the user switches to it.
    if (viewer == current_viewer())
        on_tab_current_changed();
}

void MusicReader::on_save_failed(const fs::path& filename)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    // Queued, so the reload does not run inside the edit that failed.
    QMetaObject::invokeMethod(
        this,
        [this, filename]() {
            reload_open_pdf(filename);
            display_error_message("The document could not be saved, so the changes were discarded.");
        },
        Qt::QueuedConnection);
}

void MusicReader::reload_viewer(PDFViewer* viewer, UnsavedChanges unsaved_changes)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    auto doc = viewer->document();
    if (!doc)
        return;

    int page_num = viewer->current_page();

    // Saved or dropped now, because the old document saves its changes when it
    // is destroyed, which would write them over the file loaded below.
    if (unsaved_changes == UnsavedChanges::Discard) {
        doc->discard_changes();
    } else if (doc->is_modified()) {
        doc->save();
        doc->wait_for_save();
    }

    PDFViewer* reloaded_viewer = open_pdf_in_tab(doc->filename(), page_num, viewer);

    // If the PDF was generated externally (say, by musescore), the bookmarks
    // created by this app will be lost. If the document has no bookmarks, but
    // we have saved bookmarks for it in its .mrd info file, restore them.
    if (reloaded_viewer) {
        doc = reloaded_viewer->document();
        if (doc->bookmarks().empty() && doc->bookmarks_file_exists())
            doc->set_bookmarks_from_file();
    }
}

PDFViewer* MusicReader::open_pdf_in_tab(const fs::path& filename, int page, PDFViewer* viewer, bool is_temporary)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (!viewer) {
        if (auto* existing = open_viewer(filename)) {
            focus_viewer(existing);
            return existing;
        }
    }

    auto doc = open_pdf_document(filename);
    if (!doc)
        return nullptr;

    doc->set_is_temporary(is_temporary);

    logger::info("Opened " + doc->name());

    if (!viewer) {
        QWidget* tab = new QWidget();
        viewer = new PDFViewer(doc, &config_, page, status_bar_, tab, this, bookmark_panel_);
        connect(viewer, &PDFViewer::page_changed, this, &MusicReader::on_viewer_page_changed, Qt::UniqueConnection);

        QVBoxLayout* layout = new QVBoxLayout();
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(viewer);
        tab->setLayout(layout);

        int index = tab_widget_->addTab(tab, to_qstring(filename.stem()));
        tab_widget_->setTabToolTip(index, to_qstring(filename));
        tab_widget_->setCurrentWidget(tab);

        focus_on_tab(tab_widget_->currentIndex());
        config_.add_new_document(filename, page, doc->page_count());
    } else {
        viewer->replace_document(doc, page);
        config_.update_document_access(filename);
        update_undo_actions();
    }

    save_open_documents_to_config();

    viewer->refresh();
    QTimer::singleShot(5000, this, [this] {
        update_memory_usage();
    });

    return viewer;
}

shared_ptr<Document> MusicReader::open_pdf_document(const fs::path& filename)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    try {
        if (!file_exists(filename)) {
            auto message = format("Cannot open {}: the file does not exist", path_to_utf8(filename));
            logger::debug(message);
            display_error_message(message);
            return {};
        }

        auto doc = make_shared<Document>(filename);
        if (!doc->is_valid()) {
            // document logs the error, so just display to the user
            display_error_message(format("Cannot open {}", path_to_utf8(filename)));
            return {};
        }

        connect(doc.get(), &Document::bookmarks_loaded, this, [this]() {
            bookmark_panel_->populate();
            update_background();
        });
        connect(doc.get(), &Document::undo_state_changed, this, &MusicReader::update_undo_actions);
        return doc;
    } catch (const exception& e) {
        auto message = format("Cannot open {}: {}", path_to_utf8(filename), e.what());
        logger::error(message);
        display_error_message(message);
        return {};
    }
}


bool MusicReader::in_single_page_mode() const
{
    return config_.page_view_count() == 1;
}

PDFViewer* MusicReader::open_viewer(const fs::path& name) const
{
    SAFE_METHOD;

    // Document stores its file name in canonical form.
    auto filename = canonical_path(name);

    for (int i = 0; i < tab_widget_->count(); ++i) {
        auto viewer = viewer_tab(i);
        if (viewer && viewer->document()->filename() == filename)
            return viewer;
    }

    for (auto* window : detached_windows_) {
        QTabWidget* tabs = window->tab_widget();
        for (int i = 0; i < tabs->count(); ++i) {
            QWidget* page = tabs->widget(i);
            if (!page)
                continue;

            auto* viewer = page->findChild<PDFViewer*>();
            if (viewer && viewer->document()->filename() == filename)
                return viewer;
        }
    }

    return nullptr;
}

void MusicReader::restore_open_documents()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    REQUIRES(bookmark_panel_);
    REQUIRES(tab_widget_);

    logger::debug("Restoring open documents...");
    SaveState state(restoring_documents_, true);

    const auto docs_info = config_.open_documents();
    int num_docs = static_cast<int>(docs_info.size());

    if (num_docs == 0) {
        update_background();
        return;
    }

    int tab_to_focus = config_.open_tab();

    {
        // Sort documents by tab_order to restore correct tab positions
        auto sorted_docs = docs_info;
        sort(sorted_docs.begin(), sorted_docs.end(), [](const OpenDocument& a, const OpenDocument& b) {
            return a.tab_order < b.tab_order;
        });

        vector<PDFViewer*> viewers;
        vector<shared_ptr<Document>> documents;

        for (auto doc_info : sorted_docs) {
            logger::debug("restoring document {} at page {} with tab_order {}",
                          path_to_utf8(doc_info.filename.filename()), doc_info.page, doc_info.tab_order);
            auto doc = open_pdf_document(doc_info.filename);
            if (!doc) {
                logger::info("Failed to reopen document: {}", path_to_utf8(doc_info.filename.filename()));
                continue;
            }
            documents.push_back(doc);

            QWidget* tab = new QWidget();
            PDFViewer* viewer = new PDFViewer(doc, &config_, doc_info.page, status_bar_, tab, this, bookmark_panel_);
            connect(viewer, &PDFViewer::page_changed, this, &MusicReader::on_viewer_page_changed, Qt::UniqueConnection);
            viewers.push_back(viewer);

            QVBoxLayout* layout = new QVBoxLayout();
            layout->setContentsMargins(0, 0, 0, 0);
            layout->addWidget(viewer);
            tab->setLayout(layout);

            int index = tab_widget_->addTab(tab, to_qstring(doc_info.filename.stem()));
            tab_widget_->setTabToolTip(index, to_qstring(doc_info.filename));
        }

        num_docs = (int)documents.size();
        if (num_docs == 0) {
            update_background();
            bookmark_panel_->adjust_width();
            config_.set_open_tab(-1);
            return;
        }

        // Focus on the tab that was active when saved, but ensure it's valid
        if (tab_to_focus >= 0 && tab_to_focus < tab_widget_->count()) {
            tab_widget_->setCurrentIndex(tab_to_focus);
        } else {
            // If saved tab index is invalid, focus on most recently accessed document
            auto most_recent =
                min_element(docs_info.begin(), docs_info.end(), [](const OpenDocument& a, const OpenDocument& b) {
                    return a.access_order < b.access_order;
                });
            if (most_recent != docs_info.end()) {
                // Find this document's tab index
                for (int i = 0; i < tab_widget_->count(); ++i) {
                    auto viewer = tab_widget_->widget(i)->findChild<PDFViewer*>();
                    if (viewer && viewer->document()->filename() == most_recent->filename) {
                        tab_widget_->setCurrentIndex(i);
                        break;
                    }
                }
            } else
                tab_widget_->setCurrentIndex(0);
        }
        QApplication::processEvents();
    }

    bookmark_panel_->adjust_width();
    update_background();
}

// SCREEN/DRAWING STUFF
void MusicReader::on_screen_geometry_changed(const QRect& geometry)
{
    Q_UNUSED(geometry);
    TRACE_FUNCTION;
    force_redraw_all_viewers();
}


void MusicReader::on_screen_dpi_changed(qreal dpi)
{
    Q_UNUSED(dpi);
    TRACE_FUNCTION;
    force_redraw_all_viewers();
}


// MOUSE, KEYBOARD AND WINDOW EVENTS


void MusicReader::closeEvent(QCloseEvent* event)
{
    SAFE_METHOD;
    TRACE_FUNCTION;


    DevStatusDialog::close_if_open();
    save_config();

    // The config now lists the documents in the detached windows. From here on
    // their destruction must not save the list again, or they would be lost.
    quitting_ = true;

    const auto detached = detached_windows_;
    for (auto* window : detached)
        window->close();


    QMainWindow::closeEvent(event); // Call base class implementation
    check_for_errors_on_exit();
}

void MusicReader::dragEnterEvent(QDragEnterEvent* event)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (event->mimeData()->hasUrls()) {
        // Check if any URLs are PDF files
        for (const QUrl& url : event->mimeData()->urls()) {
            if (url.isLocalFile()) {
                QString file_path = url.toLocalFile();
                if (file_path.toLower().endsWith(".pdf")) {
                    event->acceptProposedAction();
                    return;
                }
            }
        }
    }
    event->ignore();
}

void MusicReader::dropEvent(QDropEvent* event)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (event->mimeData()->hasUrls()) {
        for (const QUrl& url : event->mimeData()->urls()) {
            if (url.isLocalFile()) {
                QString file_path = url.toLocalFile();
                if (file_path.toLower().endsWith(".pdf")) {
                    open_pdf_in_tab(path_from_qstring(file_path));
                }
            }
        }
        event->acceptProposedAction();
    } else {
        event->ignore();
    }
}

bool MusicReader::eventFilter(QObject* watched, QEvent* event)
{
    SAFE_METHOD;

    // Persist the metronome dialog's geometry whenever it goes away.
    //
    // QEvent::Hide fires for both an explicit hide() and a close(); since
    // the dialog has WA_DeleteOnClose=false, close() just hides it, so
    // catching Hide covers both paths. The next show_metronome_dialog()
    // call will restore from these saved coordinates.
    //
    // This filter is independent of the dialog's own internal event
    // filter (which lives in PolyMetronomeLib and only swallows
    // FocusIn/WindowActivate to enforce no_focus mode). The two filters
    // never see the same events.
    if (watched == metronome_dialog_ && event->type() == QEvent::Hide) {
        QRect geom = metronome_dialog_->geometry();
        config_.set_metronome_dialog_pos({geom.x(), geom.y(), geom.width(), geom.height()});
    }

    // Handle mouse movement for cursor hiding
    if (event->type() == QEvent::MouseMove) {
        if (handle_mouse_movement(watched, event))
            return true;
    }
    // handle fullscreen logic
    if (event->type() == QEvent::MouseMove && isFullScreen()) {
        // Relative to the window, which fills its screen, so the test works on a monitor whose top is not at y = 0.
        auto y = mapFromGlobal(QCursor::pos()).y();
        if (y <= 15) { // If mouse is near the top
            if (!exit_button_->isVisible())
                exit_button_->show_at_top();
            return true;
        } else if (y > 200 && exit_button_->isVisible()) {
            exit_button_->hide_with_animation();
            return true;
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

bool MusicReader::handle_mouse_movement(QObject* watched, QEvent* event)
{
    SAFE_METHOD;

    Q_UNUSED(watched);
    Q_UNUSED(event);

    // Show cursor if it was hidden
    if (cursor_hidden_) {
        QApplication::restoreOverrideCursor();
        cursor_hidden_ = false;
    }

    // Reset the timer
    if (mouse_hide_timer_)
        mouse_hide_timer_->start(3000); // 3 seconds

    // Return false to allow event propagation
    return false;
}

bool MusicReader::nativeEvent(const QByteArray& event_type, void* message, qintptr* result)
{
    SAFE_METHOD;

#ifdef Q_OS_WIN

    MSG* msg = static_cast<MSG*>(message);

    if (!config_.show_menu()) {
        if (msg->message == WM_SYSCOMMAND && (msg->wParam & 0xFFF0) == SC_MOUSEMENU) {
            show_titlebar_menu();
            *result = 0;
            return true; // Prevents Windows from showing its own menu
        }
    }

    if (msg->message == WM_POWERBROADCAST) {
        if (msg->wParam == PBT_APMSUSPEND) {
            was_suspended_ = true;
            logger::debug("System going to sleep");
        } else if (msg->wParam == PBT_APMRESUMEAUTOMATIC || msg->wParam == PBT_APMRESUMESUSPEND) {
            if (was_suspended_) {
                QTimer::singleShot(500, this, [this]() {
                    force_redraw_all_viewers();
                });
                was_suspended_ = false;
            }
            logger::debug("System resumed from sleep");
        }
    }
#endif
    return QMainWindow::nativeEvent(event_type, message, result);
}

void MusicReader::keyPressEvent(QKeyEvent* event)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (event->key() == Qt::Key_F11) {
        if (isFullScreen()) {
            status_bar_->setVisible(config_.show_status_bar());
            config_.show_menu() ? menuBar()->show() : menuBar()->hide();
            showNormal();
        } else {
            menuBar()->hide();
            if (status_bar_)
                status_bar_->setVisible(false);
            showFullScreen();
        }
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Escape) {
        if (isFullScreen()) {
            status_bar_->setVisible(config_.show_status_bar());
            config_.show_menu() ? menuBar()->show() : menuBar()->hide();
            showNormal();
        }
        event->accept();

        return;
    }

    auto tab = current_viewer();
    if (!tab) {
        QMainWindow::keyPressEvent(event);
        return;
    }

    switch (event->key()) {
        case Qt::Key_PageUp:
            tab->page_up();
            event->accept();
            return;
        case Qt::Key_PageDown:
            tab->page_down();
            event->accept();
            return;
        case Qt::Key_Left:
            tab->change_page(-1);
            event->accept();
            return;
        case Qt::Key_Right:
            tab->change_page(1);
            event->accept();
            return;
        default: QMainWindow::keyPressEvent(event);
    }
}

void MusicReader::on_page_up()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    auto tab = current_viewer();
    if (tab)
        tab->page_up();
}

void MusicReader::on_page_down()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    auto tab = current_viewer();
    if (tab)
        tab->page_down();
}

void MusicReader::setup_mouse_hiding()
{
    SAFE_METHOD;

    // Create timer for hiding the mouse cursor after inactivity
    mouse_hide_timer_ = new QTimer(this);
    mouse_hide_timer_->setSingleShot(true);
    connect(mouse_hide_timer_, &QTimer::timeout, this, [this]() {
        // Only hide cursor if we're over a document
        PDFViewer* current = current_viewer();
        if (current) {
            QRect viewer_rect = current->rect();
            QPoint global_pos = QCursor::pos();
            QPoint local_pos = current->mapFromGlobal(global_pos);

            if (viewer_rect.contains(local_pos)) {
                QApplication::setOverrideCursor(Qt::BlankCursor);
                cursor_hidden_ = true;
            }
        }
    });

    mouse_hide_timer_->start(hide_mouse_timeout_ms);
}

void MusicReader::reset_cursor_timer()
{
    SAFE_METHOD;
    if (!mouse_hide_timer_)
        return;

    if (cursor_hidden_) {
        QApplication::restoreOverrideCursor();
        cursor_hidden_ = false;
    }
    mouse_hide_timer_->start(hide_mouse_timeout_ms);
}

void MusicReader::save_window_state_to_config()
{
    SAFE_METHOD;
    TRACE_CALL;

    ConfigFileGroupSave group_saver(config_);

    // Save the currently open tab index
    config_.set_open_tab(tab_widget_->currentIndex());

    // A monitor left of or above the primary has negative coordinates, so the position is saved unchanged.
    // ensure_window_is_visible moves the window back onto a screen when that monitor is gone at the next start.
    config_.set_app_size({pos().x(), pos().y(), size().width(), size().height()});

    // Save the toolbar location (Qt enum values match ToolbarLocation)
    config_.set_toolbar_location(static_cast<ToolbarLocation>(toolBarArea(toolbar_)));
}

void MusicReader::check_for_errors_on_exit()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (logger::logged_error()) {
        QMessageBox msg_box(this);
        msg_box.setWindowTitle("Internal Errors");
        msg_box.setText("There were internal errors");
        msg_box.setIcon(QMessageBox::Warning);

        QPushButton* ok_button = msg_box.addButton("Ignore", QMessageBox::AcceptRole);
        QPushButton* view_errors_button = msg_box.addButton("View errors", QMessageBox::ActionRole);
        msg_box.setDefaultButton(view_errors_button);

        msg_box.exec();

        if (msg_box.clickedButton() == view_errors_button)
            show_log_content();
        else if (msg_box.clickedButton() == ok_button)
            msg_box.close();
    }
}

void MusicReader::show_log_content()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    auto* viewer = new FileViewer(logger::log_file_path(), nullptr, "[error]");
    viewer->show();
}

void MusicReader::set_bookmarks_from_file()
{
    auto doc = current_document();
    if (!doc)
        return;

    doc->set_bookmarks_from_file();
    update_bookmark_panel();
}

void MusicReader::save_bookmarks_to_file()
{
    auto doc = current_document();
    if (doc)
        doc->save_bookmarks_to_file();
}

void MusicReader::update_recent_files_list()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    open_recent_menu_->clear();

    QAction* open_selected = new QAction("&Open Selected", this);
    open_recent_menu_->addAction(open_selected);
    open_recent_menu_->addSeparator();

    for (const auto& path : views::reverse(config_.recent_documents())) {
        auto display_text = to_qstring(path);
        QAction* action = new QAction(display_text, this);
        action->setToolTip(display_text);
        action->setCheckable(true);
        action->setData(QVariant::fromValue(display_text));
        open_recent_menu_->addAction(action);
    }

    connect(open_selected, &QAction::triggered, this, [this]() {
        vector<fs::path> to_open;
        for (QAction* a : open_recent_menu_->actions()) {
            if (a->isCheckable() && a->isChecked())
                to_open.push_back(path_from_qstring(a->data().toString()));
        }
        for (const auto& p : to_open)
            open_pdf_in_tab(p);
    });
}

void MusicReader::on_browse_folder()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    auto doc = current_document();
    if (!doc)
        return;

    if (!file_exists(doc->filename()))
        return;

    QProcess::startDetached("explorer", {to_qstring(doc->filename().parent_path())});
}

void MusicReader::show_log_file()
{
    SAFE_METHOD;
    TRACE_FUNCTION;
    if (!log_viewer_) {
        log_viewer_ = new FileViewer(logger::log_file_path(), this);
        connect(log_viewer_, &QObject::destroyed, this, [this]() {
            log_viewer_ = nullptr;
        });
    }
    log_viewer_->show();
    log_viewer_->raise();
    log_viewer_->activateWindow();
}

void MusicReader::on_external_edit_document()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    auto doc = current_document();
    if (!doc)
        return;

    QDesktopServices::openUrl(QUrl::fromLocalFile(to_qstring(doc->filename())));
}

void MusicReader::add_bookmark()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (!bookmark_panel_)
        return;

    bool visible = bookmark_panel_->isVisible();
    if (!visible) {
        bookmark_panel_->setVisible(true);
        bookmark_menu_action_->setChecked(true);
    } else
        bookmark_panel_->add_bookmark();
}

void MusicReader::set_page_view_count(int count)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (count < 1 || count > 2) {
        logger::error("Invalid page view count: {}", count);
        return;
    }
    config_.set_page_view_count(count);
    view_toggle_action_->setIcon(config_.page_view_count() == 1 ? single_icon_ : double_icon_);

    refresh_all_documents();
}

void MusicReader::on_toggle_view_mode()
{
    SAFE_METHOD;

    ConfigFileGroupSave group_saver(config_);

    // This method will trigger a bunch of signals to select the current page, causing
    // the bookmark panel's selection to jump around if tracking page changes, so
    // turn if off while we update everything, then turn it on and select the current page.
    bookmark_panel_->pause_tracking();

    // Toggle between single and double page view mode
    set_page_view_count(config_.page_view_count() == 1 ? 2 : 1);
    bookmark_panel_->resume_tracking();

    // Trigger bookmark selection once after transition is complete
    if (auto viewer = current_viewer())
        bookmark_panel_->select_page(viewer->current_page());
}

void MusicReader::toggle_page_zoom()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    bookmark_panel_->pause_tracking();

    config_.set_zoom_to_content(!config_.zoom_to_content());

    // Update the icon
    QIcon icon = config_.zoom_to_content() ? zoomout_icon_ : zoomin_icon_;
    zoom_in_out_action_->setIcon(icon);

    refresh_all_documents();
    bookmark_panel_->resume_tracking();
}

void MusicReader::toggle_page_step()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    config_.toggle_page_step_size();

    // Update the icon
    if (config_.page_step_size() == 1)
        page_step_action_->setIcon(page_by_1_icon_);
    else
        page_step_action_->setIcon(page_by_2_icon_);
}


// TAB STUFF
void MusicReader::toggle_tab_visibility()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    WaitCursor wc;
    tabs_visible_ = !tabs_visible_;

    if (tab_widget_)
        tab_widget_->tabBar()->setVisible(tabs_visible_);

    if (tabs_menu_action_)
        tabs_menu_action_->setChecked(tabs_visible_);
}

void MusicReader::on_tab_current_changed()
{
    SAFE_METHOD;
    auto viewer = current_viewer();
    TRACE_FUNCTION_MSG("{}", viewer ? viewer->document()->name() : "no tabs");

    // Clear annotation selection when switching tabs
    if (viewer)
        viewer->clear_selection();

    end_text_annotation_mode();

    update_title();
    update_bookmark_panel();
    update_undo_actions();
    show_page_count();
    status_bar_->set_read_only(viewer && viewer->document()->is_read_only());
    if (!viewer)
        return;

    viewer->refresh_if_dirty();

    // Update page break edit button state based on current viewer
    page_break_edit_action_->setChecked(viewer->in_page_break_edit_mode());
    text_annotation_action_->setEnabled(!viewer->document()->is_read_only());

    if (!restoring_documents_) {
        auto doc = current_document();
        if (doc)
            config_.update_document_access(doc->filename());
    }
}

void MusicReader::on_tab_moved(int /*from*/, int /*to*/)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    save_open_documents_to_config();
}

void MusicReader::on_close_tab(int index)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    auto doc = document_at(index);
    if (doc)
        config_.add_recent_document(doc->filename());

    QWidget* widget_to_remove = tab_widget_->widget(index);
    if (widget_to_remove) {
        widget_to_remove->deleteLater();
        tab_widget_->removeTab(index);
    }

    save_open_documents_to_config();
    on_tab_current_changed();

    QTimer::singleShot(1000, this, [this] {
        update_memory_usage();
    });
}

void MusicReader::focus_on_tab(int index)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    PDFViewer* viewer = viewer_tab(index);
    if (viewer) {
        tab_widget_->setCurrentIndex(index);
        viewer->setFocusPolicy(Qt::StrongFocus);
        viewer->setFocus();
    }
}

void MusicReader::setup_tab_drag(QTabWidget* tabs)
{
    auto* bar = dynamic_cast<DetachableTabBar*>(tabs->tabBar());
    if (!bar)
        return;

    bar->drag_finished = [this, tabs](int index, const QPoint& global_pos) {
        on_tab_drag_finished(tabs, index, global_pos);
    };
}

void MusicReader::on_tab_drag_finished(QTabWidget* source, int index, const QPoint& global_pos)
{
    QWidget* page = source->widget(index);
    if (!page)
        return;

    const QString label = source->tabText(index);

    QTabWidget* target = nullptr;
    int target_index = -1;

    for (QWidget* w = QApplication::widgetAt(global_pos); w; w = w->parentWidget()) {
        if (auto* bar = dynamic_cast<DetachableTabBar*>(w)) {
            target = dynamic_cast<QTabWidget*>(bar->parentWidget());
            if (target) {
                target_index = bar->tabAt(bar->mapFromGlobal(global_pos));
                if (target_index < 0)
                    target_index = target->count();
            }
            break;
        }

        if (auto* tabs = dynamic_cast<QTabWidget*>(w)) {
            target = tabs;
            target_index = tabs->count();
            break;
        }

        if (auto* window = dynamic_cast<DetachedWindow*>(w)) {
            target = window->tab_widget();
            target_index = target->count();
            break;
        }

        if (w == this) {
            target = tab_widget_;
            target_index = tab_widget_->count();
            break;
        }
    }

    if (target) {
        move_detached_page(source, target, page, label, target_index);
        return;
    }

    source->removeTab(index);
    if (source != tab_widget_ && source->count() == 0) {
        for (auto* w : detached_windows_) {
            if (w->tab_widget() == source) {
                w->close();
                break;
            }
        }
    }

    DetachedWindow* window = create_detached_window();
    rebind_viewer(page, window->tab_widget());
    window->tab_widget()->addTab(page, label);
    window->tab_widget()->setCurrentWidget(page);
    window->resize(900, 700);
    window->move(global_pos - QPoint(120, 30));
    window->show();

    save_open_documents_to_config();
}

void MusicReader::move_detached_page(QTabWidget* source,
                                     QTabWidget* target,
                                     QWidget* page,
                                     const QString& label,
                                     int index)
{
    const int source_index = source->indexOf(page);
    if (source_index < 0)
        return;

    if (source == target && index > source_index)
        --index;

    if (index < 0 || index > target->count())
        index = target->count();

    source->removeTab(source_index);
    rebind_viewer(page, target);
    target->insertTab(index, page, label);
    target->setCurrentWidget(page);

    if (source != target && source->count() == 0) {
        for (auto* window : detached_windows_) {
            if (window->tab_widget() == source) {
                window->close();
                break;
            }
        }
    }

    save_open_documents_to_config();
}

DetachedWindow* MusicReader::create_detached_window()
{
    auto* window = new DetachedWindow(config_.horiz_tabs());
    detached_windows_.push_back(window);

    QTabWidget* tabs = window->tab_widget();
    setup_tab_drag(tabs);

    connect(tabs, &QTabWidget::currentChanged, this, [this, window](int) {
        QTabWidget* current_tabs = window->tab_widget();
        QWidget* page = current_tabs->currentWidget();
        if (!page)
            return;

        window->setWindowTitle(current_tabs->tabText(current_tabs->currentIndex()));

        // A tab moved here from the main window may still be in annotation mode.
        auto* viewer = page->findChild<PDFViewer*>();
        if (viewer) {
            viewer->set_text_annotation_mode(false);
            viewer->refresh_if_dirty();
        }
        window->status_bar()->set_read_only(viewer && viewer->document()->is_read_only());
    });

    connect(tabs, &QTabWidget::tabCloseRequested, this, [this, window](int index) {
        QTabWidget* current_tabs = window->tab_widget();
        QWidget* page = current_tabs->widget(index);
        current_tabs->removeTab(index);
        if (page)
            page->deleteLater();
        if (current_tabs->count() == 0)
            window->close();
        save_open_documents_to_config();
    });

    connect(window, &QObject::destroyed, this, [this, window]() {
        erase(detached_windows_, window);
        if (!quitting_)
            save_open_documents_to_config();
    });

    return window;
}

void MusicReader::rebind_viewer(QWidget* page, QTabWidget* target)
{
    auto* viewer = page->findChild<PDFViewer*>();
    if (!viewer)
        return;

    viewer->set_status_bar(status_bar_for(target));
    viewer->set_bookmark_panel(target == tab_widget_ ? bookmark_panel_ : nullptr);
}

StatusBar* MusicReader::status_bar_for(QTabWidget* tabs) const
{
    if (tabs == tab_widget_)
        return status_bar_;

    for (auto* window : detached_windows_) {
        if (window->tab_widget() == tabs)
            return window->status_bar();
    }

    return status_bar_;
}

void MusicReader::focus_viewer(PDFViewer* viewer)
{
    if (!viewer)
        return;

    QWidget* page = viewer->parentWidget();
    if (!page)
        return;

    QTabWidget* tabs = nullptr;
    for (QWidget* w = page; w && !tabs; w = w->parentWidget())
        tabs = dynamic_cast<QTabWidget*>(w);
    if (!tabs)
        return;

    tabs->setCurrentWidget(page);
    viewer->setFocus();

    if (tabs == tab_widget_) {
        raise();
        activateWindow();
        return;
    }

    for (auto* window : detached_windows_) {
        if (window->tab_widget() == tabs) {
            window->raise();
            window->activateWindow();
            return;
        }
    }
}

void MusicReader::save_config()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    save_open_documents_to_config();
    save_window_state_to_config();
    update_logging_level();
}

void MusicReader::save_open_documents_to_config()
{
    SAFE_METHOD;
    TRACE_CALL;

    vector<OpenDocument> open_documents;

    const auto add_viewer = [this, &open_documents](PDFViewer* pdf_viewer, int tab_order) {
        if (!pdf_viewer)
            return;

        auto doc = pdf_viewer->document();
        if (doc->is_temporary())
            return;

        auto name = doc->filename();

        // Find existing document to preserve access_order
        for (const auto& existing_doc : config_.open_documents()) {
            if (existing_doc.filename == name) {
                open_documents.push_back(
                    {name, pdf_viewer->current_page(), doc->page_count(), existing_doc.access_order, tab_order});
                break;
            }
        }
    };

    int tab_order = 0;
    for (int index = 0; index < tab_widget_->count(); ++index, ++tab_order) {
        QWidget* page = tab_widget_->widget(index);
        if (page)
            add_viewer(page->findChild<PDFViewer*>(), tab_order);
    }

    for (auto* window : detached_windows_) {
        QTabWidget* tabs = window->tab_widget();
        for (int index = 0; index < tabs->count(); ++index, ++tab_order) {
            QWidget* page = tabs->widget(index);
            if (page)
                add_viewer(page->findChild<PDFViewer*>(), tab_order);
        }
    }

    config_.set_open_documents(open_documents);
}

void MusicReader::update_title()
{
    SAFE_METHOD;
    TRACE_CALL;

    if (tab_widget_->count() > 0) {
        QString current_tab_title = tab_widget_->tabText(tab_widget_->currentIndex());
        setWindowTitle(current_tab_title);
    } else
        setWindowTitle("MusicReader");
}

void MusicReader::update_undo_actions()
{
    // The actions do not exist until create_edit_menu runs.
    if (!undo_action_ || !redo_action_)
        return;

    auto doc = current_document();
    undo_action_->setEnabled(doc && doc->can_undo());
    redo_action_->setEnabled(doc && doc->can_redo());
}

void MusicReader::update_bookmark_panel()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    bookmark_panel_->populate();
    update_background();
}

void MusicReader::go_to_bookmark(int page_num)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (page_num > 0) {
        auto* viewer = current_viewer();
        if (viewer) {
            // Tell renderer to go to the physical page, then refresh display
            viewer->goto_physical_page(page_num);
        } else
            logger::error("No viewer to navigate to bookmark");
    }
}

void MusicReader::refresh_all_documents()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    // Handle current tab first for responsiveness
    PDFViewer* current = current_viewer();
    if (current)
        current->refresh();

    // Mark other tabs dirty. They refresh when selected
    for (int i = 0; i < tab_widget_->count(); ++i) {
        PDFViewer* viewer = viewer_tab(i);
        if (viewer && viewer != current)
            viewer->mark_dirty();
    }
}

void MusicReader::update_logging_level()
{
    SAFE_METHOD;
    // turning on tracing here can conflict with the below as trace uses the function_tracer class
    // TRACE_FUNCTION;
    switch (config_.log_level()) {
        case LogLevel::Diagnostic: logger::enable_debug_logging(true); break;
        case LogLevel::Trace: logger::enable_trace_logging(true); break;
        case LogLevel::DebugAndTrace: logger::enable_debug_and_trace_logging(true); break;
        default: logger::enable_debug_logging(false); break;
    }
}

void MusicReader::restore_window_state()
{
    SAFE_METHOD;
    TRACE_CALL;

    if (config_.restore_window_position()) {
        try {
            const auto& app_size = config_.app_size();
            if (app_size.size() >= 4) {
                move(app_size[0], app_size[1]);
                resize(app_size[2], app_size[3]);
                ensure_window_is_visible(this);
            }
        } catch (...) {
            logger::error("Failed to restore app position and size");
        }
    }
}

void MusicReader::display_error_message(const string& msg)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    QMessageBox mbox;
    mbox.setIcon(QMessageBox::Critical);
    mbox.setText(QString::fromStdString(msg));
    mbox.setWindowTitle("Error");
    mbox.setStandardButtons(QMessageBox::Ok);
    mbox.exec();
}

bool MusicReader::display_query(const string& msg)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    QMessageBox msg_box(this);
    msg_box.setIcon(QMessageBox::Question);
    msg_box.setText(QString::fromStdString(msg));
    msg_box.setWindowTitle("Confirmation");
    msg_box.setStandardButtons(QMessageBox::Yes | QMessageBox::No);
    return msg_box.exec() == QMessageBox::Yes;
}

void MusicReader::update_memory_usage()
{
    SAFE_METHOD;
    // TRACE_FUNCTION;

    PROCESS_MEMORY_COUNTERS mem_info;
    if (GetProcessMemoryInfo(GetCurrentProcess(), &mem_info, sizeof(mem_info))) {
        size_t usage = mem_info.WorkingSetSize;
        string msg = "Mem: " + format_byte_size(usage);

        MEMORYSTATUSEX mem_status;
        mem_status.dwLength = sizeof(mem_status);
        if (GlobalMemoryStatusEx(&mem_status) && mem_status.ullTotalPhys > 0) {
            int pct =
                static_cast<int>(100.0 * static_cast<double>(usage) / static_cast<double>(mem_status.ullTotalPhys));
            msg += " (" + to_string(pct) + "%)";
        }
        status_bar_->set_memory_usage(msg);
    }
}

void MusicReader::show_page_count()
{
    SAFE_METHOD;
    TRACE_CALL;

    PDFViewer* viewer = current_viewer();
    if (!viewer) {
        toolbar_page_selector_->blockSignals(true);
        toolbar_page_selector_->clear();
        toolbar_page_displays_.clear();
        toolbar_page_selector_->adjustSize();
        toolbar_page_selector_->blockSignals(false);
        toolbar_page_selector_action_->setVisible(false);
        return;
    }

    auto page_displays = viewer->get_page_displays();
    auto current_display = viewer->current_page_display();

    toolbar_page_selector_->blockSignals(true);

    // The labels change only with the document or its performance segments, not with a page turn.
    if (page_displays != toolbar_page_displays_) {
        toolbar_page_selector_->clear();
        for (const auto& display : page_displays)
            toolbar_page_selector_->addItem(QString::fromStdString(display));
        toolbar_page_displays_ = std::move(page_displays);
        toolbar_page_selector_->adjustSize();
    }

    int index = toolbar_page_selector_->findText(QString::fromStdString(current_display));
    if (index >= 0)
        toolbar_page_selector_->setCurrentIndex(index);

    toolbar_page_selector_->blockSignals(false);
    toolbar_page_selector_action_->setVisible(true);
}

void MusicReader::on_toolbar_page_changed(int index_0_based)
{
    PDFViewer* viewer = current_viewer();
    if (!viewer)
        return;

    viewer->get_page(index_0_based + 1);
}

// notification from PDFViewer when page changes
void MusicReader::on_viewer_page_changed(int /*page_num*/)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    show_page_count();
}

void MusicReader::update_background()
{
    SAFE_METHOD;
    TRACE_CALL;

    if (tab_widget_->count() == 0) {
        tab_widget_->setStyleSheet(R"(
            background-image: url(":/MusicReader/images/gclef.png");
            background-position: center;
            background-repeat: no-repeat;
            background-attachment: fixed;
        )");
    } else {
        // Remove the background image only, without wiping other styles
        tab_widget_->setStyleSheet(R"(
            background: none;
        )");
    }
}

void MusicReader::toggle_bookmark_panel()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    bool visible = !bookmark_panel_->isVisible();
    bookmark_panel_->setVisible(visible);
    bookmark_menu_action_->setChecked(visible);
}

void MusicReader::set_statusbar_visibility()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (!status_bar_)
        return;
    if (!statusbar_menu_action_)
        return;

    bool visible = config_.show_status_bar();
    status_bar_->setVisible(visible);
    statusbar_menu_action_->setChecked(visible);
}

void MusicReader::toggle_statusbar_visibility()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    config_.set_show_status_bar(!config_.show_status_bar());
    set_statusbar_visibility();
}

void MusicReader::set_toolbar_visibility()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (!toolbar_)
        return;
    if (!toolbar_menu_action_)
        return;

    bool visible = config_.show_toolbar();
    config_.set_show_toolbar(visible);
    toolbar_->setVisible(visible);
    toolbar_menu_action_->setChecked(visible);
}

void MusicReader::toggle_toolbar_visibility()
{
    TRACE_FUNCTION;
    SAFE_METHOD;

    config_.set_show_toolbar(!config_.show_toolbar());
    set_toolbar_visibility();
}

void MusicReader::toggle_menu_visibility()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    config_.set_show_menu(!config_.show_menu());
    set_menu_visibility();
}

void MusicReader::set_menu_visibility()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    config_.show_menu() ? menuBar()->show() : menuBar()->hide();
}

void MusicReader::on_config_saved()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    bookmark_panel_->pause_tracking();
    set_toolbar_visibility();
    refresh_all_documents();
    set_statusbar_visibility();
    set_menu_visibility();
    menuBar()->clear();
    create_menus();
    bookmark_panel_->resume_tracking();
}

void MusicReader::copy_log_to_clipboard()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (!OpenClipboard(nullptr))
        return;
    EmptyClipboard();

    string contents = logger::get_log_content();
    const QString text = QString::fromUtf8(contents.c_str(), static_cast<int>(contents.size()));
    const wstring wide = text.toStdWString();
    const size_t bytes = (wide.size() + 1) * sizeof(wchar_t);

    HGLOBAL hglob = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!hglob) {
        CloseClipboard();
        return;
    }

    void* locked = GlobalLock(hglob);
    if (!locked) {
        GlobalFree(hglob);
        CloseClipboard();
        return;
    }

    memcpy(locked, wide.c_str(), bytes);
    GlobalUnlock(hglob);

    if (!SetClipboardData(CF_UNICODETEXT, hglob))
        GlobalFree(hglob);
    CloseClipboard();
}

void MusicReader::on_annotation_mode_changed(bool enabled)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    text_annotation_mode_ = enabled;
    text_annotation_action_->setChecked(enabled);
    update_music_palette_visibility(enabled);
}

void MusicReader::toggle_text_annotation_mode()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    // The A shortcut calls this directly, so the disabled action alone does not
    // keep a read-only PDF out of annotation mode.
    auto viewer = current_viewer();
    if (!text_annotation_mode_ && viewer && viewer->document()->is_read_only())
        return;

    text_annotation_mode_ = !text_annotation_mode_;
    text_annotation_action_->setChecked(text_annotation_mode_);

    if (viewer)
        viewer->set_text_annotation_mode(text_annotation_mode_);

    update_music_palette_visibility(text_annotation_mode_);
}

void MusicReader::end_text_annotation_mode()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (auto* viewer = current_viewer())
        viewer->set_text_annotation_mode(false);
    if (text_annotation_mode_)
        on_annotation_mode_changed(false);
}


struct PaletteGlyph {
    int codepoint;
    const char* tooltip;
};

// SMuFL codepoints for Bravura. The array order is the toolbar button order.
static const PaletteGlyph music_palette_glyphs[] = {
    {0xE262,        "Sharp"},
    {0xE260,         "Flat"},
    {0xE261,      "Natural"},
    {0xE263, "Double Sharp"},
    {0xE264,  "Double Flat"},
};


// Render a single Bravura glyph into a QIcon. We rely on Qt finding the system
// "Bravura" font (the same lookup the C++ side uses via lookup_font_file).
static QIcon make_glyph_icon(int codepoint, int pixel_size)
{
    QPixmap pix(pixel_size, pixel_size);
    pix.fill(Qt::transparent);

    QFont font("Bravura");
    font.setPixelSize(pixel_size);

    QPainter p(&pix);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::TextAntialiasing);
    p.setFont(font);
    p.setPen(QApplication::palette().color(QPalette::ButtonText));

    // SMuFL private use codepoints (U+E000 to U+F8FF) all fit in a single QChar.
    QString glyph(QChar(static_cast<char16_t>(codepoint)));
    p.drawText(pix.rect(), Qt::AlignCenter, glyph);

    return QIcon(pix);
}


void MusicReader::create_music_palette()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    music_palette_group_ = new QActionGroup(this);
    music_palette_group_->setExclusive(true);

    const int icon_px = toolbar_->iconSize().height();
    for (const auto& g : music_palette_glyphs) {
        QAction* action = new QAction(make_glyph_icon(g.codepoint, icon_px), "", this);
        action->setToolTip(QString("%1\nRight click for font settings").arg(g.tooltip));
        action->setCheckable(true);
        action->setData(g.codepoint);
        music_palette_group_->addAction(action);
        toolbar_->addAction(action);
        action->setVisible(false);
        connect(action, &QAction::toggled, this, &MusicReader::on_music_symbol_action_toggled);
        music_palette_actions_.push_back(action);

        if (QWidget* button = toolbar_->widgetForAction(action)) {
            button->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(button, &QWidget::customContextMenuRequested, this, [this](const QPoint&) {
                select_annotation_font();
            });
        }
    }
}


void MusicReader::update_music_palette_visibility(bool annotation_mode_on)
{
    for (QAction* a : music_palette_actions_)
        a->setVisible(annotation_mode_on);

    if (!annotation_mode_on) {
        // Leaving annotation mode clears any selected palette glyph and the
        // viewer's pending state. setChecked emits toggled(false) which routes
        // through on_music_symbol_action_toggled and clears the viewer.
        for (QAction* a : music_palette_actions_)
            if (a->isChecked())
                a->setChecked(false);
    }
}


void MusicReader::on_music_symbol_action_toggled()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    auto viewer = current_viewer();
    if (!viewer)
        return;

    QAction* checked = music_palette_group_->checkedAction();
    char32_t symbol_codepoint = checked ? static_cast<char32_t>(checked->data().toInt()) : no_music_symbol;
    viewer->set_pending_music_symbol(symbol_codepoint);
}

void MusicReader::on_application_state_changed(Qt::ApplicationState state)
{
    if (state == Qt::ApplicationSuspended) {
        // Application is being suspended
        was_suspended_ = true;
        logger::debug("Application suspended");
        return;
    }

    TRACE_FUNCTION_MSG("state: {} was_suspended_: {}", to_string(state), was_suspended_);
    if (was_suspended_ && (state & Qt::ApplicationActive)) {
        // System likely woke from sleep
        QTimer::singleShot(100, this, [this]() {
            force_redraw_all_viewers();
        });
    }
    was_suspended_ = false;
}

void MusicReader::force_redraw_all_viewers()
{
    TRACE_FUNCTION;
    for (int i = 0; i < tab_widget_->count(); ++i) {
        PDFViewer* viewer = viewer_tab(i);
        if (viewer)
            viewer->force_redraw();
    }
}

void MusicReader::show_titlebar_menu()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    QMenu menu(this);

    create_file_menu(&menu);
    create_edit_menu(&menu);
    create_view_menu(&menu);
    create_musescore_menu(&menu);
    create_help_menu(&menu);


    // Separator before Exit
    menu.addSeparator();

    // Standalone Exit Action
    QAction* exit_action = new QAction("E&xit", this);
    connect(exit_action, &QAction::triggered, this, &QMainWindow::close);
    menu.addAction(exit_action);

    menu.exec(QCursor::pos());
}

void MusicReader::check_first_run_tour()
{
    SAFE_METHOD;
    TRACE_CALL;

    if (!config_.tour_has_run()) {
        QMessageBox msg_box(this);
        msg_box.setWindowTitle("Welcome to MusicReader");
        msg_box.setText("Would you like to take a quick tour of MusicReader's features?");
        msg_box.setInformativeText("You can always access the tour later through the menu View | Tour...");
        msg_box.setIcon(QMessageBox::Question);
        msg_box.setStandardButtons(QMessageBox::Yes | QMessageBox::No);
        msg_box.setDefaultButton(QMessageBox::Yes);

        config_.set_tour_has_run(true); // Mark as shown regardless of choice

        if (msg_box.exec() == QMessageBox::Yes)
            open_tour_dialog();
    }
}

void MusicReader::toggle_page_break_edit_mode()
{
    SAFE_METHOD;

    auto viewer = current_viewer();
    if (!viewer)
        return;

    bool editing = !viewer->in_page_break_edit_mode();

    if (editing && PerformanceMode::is_performance()) {
        QSignalBlocker blocker(performance_mode_action_);
        performance_mode_action_->setChecked(false);
        set_performance_mode(PerformanceMode::Mode::Normal);
    }

    viewer->set_page_break_edit_mode(editing);
}

void MusicReader::toggle_performance_mode()
{
    SAFE_METHOD;

    auto viewer = current_viewer();
    if (!viewer)
        return;

    PerformanceMode::Mode current_mode = PerformanceMode::get();
    PerformanceMode::Mode new_mode = PerformanceMode::toggled(current_mode);

    if (new_mode == PerformanceMode::Mode::Performance && viewer->in_page_break_edit_mode()) {
        QSignalBlocker blocker(page_break_edit_action_);
        page_break_edit_action_->setChecked(false);
        viewer->set_page_break_edit_mode(false);
    }

    set_performance_mode(new_mode);
}

void MusicReader::set_performance_mode(PerformanceMode::Mode mode)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (PerformanceMode::get() == mode)
        return;

    // A viewer's position is an index into its page list, and the list
    // counts segments in performance mode but whole pages in normal mode.
    // Each viewer's physical page is read before the switch and restored
    // after it, so the index is computed again for the new list.
    vector<pair<PDFViewer*, int>> pages;
    auto add_viewers = [&pages](QTabWidget* tabs) {
        for (int i = 0; i < tabs->count(); ++i) {
            QWidget* tab = tabs->widget(i);
            auto* viewer = tab ? tab->findChild<PDFViewer*>() : nullptr;
            if (viewer)
                pages.emplace_back(viewer, viewer->current_page());
        }
    };
    add_viewers(tab_widget_);
    for (auto* window : detached_windows_)
        add_viewers(window->tab_widget());

    PerformanceMode::set(mode);

    // Hidden viewers redraw when their tab is shown.
    for (auto [viewer, page] : pages) {
        viewer->set_physical_page(page);
        if (viewer->isVisible())
            viewer->refresh();
        else
            viewer->mark_dirty();
    }
}


// DIALOGS

void MusicReader::open_config_dialog()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    try {
        ConfigDialog editor_dialog(config_, this);
        save_open_documents_to_config();

        editor_dialog.exec();

        if (editor_dialog.result() == QDialog::Accepted) {
            on_config_saved();
            update_logging_level();
        }
    } catch (const exception& e) {
        logger::error("Failed to open settings dialog: " + string(e.what()));
    }
}

void MusicReader::open_musescore_export_dialog()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    try {
        ExportMuseScoreDialog dialog(this);
        dialog.exec();
    } catch (const exception& e) {
        logger::error("Failed to open MuseScore export dialog: " + string(e.what()));
    }
}

void MusicReader::open_create_book_dialog()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    try {
        CreateBookDialog dialog(this);
        dialog.exec();
    } catch (const exception& e) {
        logger::error("Failed to open the create book dialog: " + string(e.what()));
    }
}

void MusicReader::show_about_dialog()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    QDialog dialog(this);
    dialog.setWindowTitle("About MusicReader");
    dialog.setModal(true);

    QVBoxLayout layout(&dialog);

    QLabel* title = new QLabel("MusicReader", &dialog);
    title->setAlignment(Qt::AlignCenter);
    QFont title_font = title->font();
    title_font.setPointSize(16);
    title_font.setBold(true);
    title->setFont(title_font);
    layout.addWidget(title);

    QLabel* version = new QLabel("Version 1.0", &dialog);
    version->setAlignment(Qt::AlignCenter);
    layout.addWidget(version);

    QLabel* copyright_info = new QLabel("&copy; 2025 Roger Labbe. All rights reserved.<br>"
                                        "github.com/rlabbe/MusicReader",
                                        &dialog);
    copyright_info->setAlignment(Qt::AlignCenter);
    copyright_info->setTextFormat(Qt::RichText);
    layout.addWidget(copyright_info);

    layout.addSpacing(20);

    QLabel* info = new QLabel(&dialog);
    info->setWordWrap(true);
    info->setTextFormat(Qt::RichText);
    info->setText("PDF music reader application.<br><br>"
                  "This application is free and open source software.<br><br>"
                  "<b>License:</b> GNU Affero General Public License v3.0 (AGPL V3)<br><br>"
                  "<b>Third party libraries and data:</b>"
                  "<ul>"
                  "<li>Qt Framework - &copy; The Qt Company Ltd. Licensed under LGPL v3<br>https://www.qt.io/<br></li>"
                  "<li>MuPDF - &copy; Artifex Software, Inc. Licensed under AGPL v3<br>https://mupdf.com/<br></li>"
                  "<li>doctest - &copy; Viktor Kirilov. Licensed under the MIT license<br>"
                  "https://github.com/doctest/doctest<br></li>"
                  "</ul>"
                  "Built with Qt " QT_VERSION_STR "<br><br>"
                  "Source code and license information available at github.com/rlabbe/MusicReader.");
    layout.addWidget(info);

    QHBoxLayout button_layout;
    QPushButton* ok_button = new QPushButton("OK", &dialog);
    connect(ok_button, &QPushButton::clicked, &dialog, &QDialog::accept);
    button_layout.addStretch();
    button_layout.addWidget(ok_button);
    layout.addLayout(&button_layout);

    dialog.exec();
}

void MusicReader::show_keyboard_shortcuts()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    struct Entry {
        QString key;
        QString action;
    };
    struct Section {
        QString name;
        vector<Entry> entries;
    };

    const vector<Section> sections = {
        {             "Navigation",
         {
         {"Page Down / Down / Space / Right", "Next page"},
         {"Page Up / Up / Left", "Previous page"},
         {"G", "Go to page..."},
         {"F11", "Toggle fullscreen"},
         {"Escape", "Exit fullscreen"},
         }},
        {                   "View",
         {
         {"1", "Single page view"},
         {"2", "Double page view"},
         {"Z", "Toggle zoom to content"},
         {"S", "Toggle page step size"},
         {"T", "Show / hide document tabs"},
         {"Ctrl+B", "Show / hide bookmark panel"},
         }},
        {                   "File",
         {
         {"O", "Open file"},
         {"F", "Fast file search"},
         {"F5", "Reload document"},
         {"F2", "Edit document (external)"},
         }},
        {"Bookmarks & Annotations",
         {
         {"B / Ctrl+D", "Add bookmark"},
         {"Ctrl+Z", "Undo"},
         {"Ctrl+Y", "Redo"},
         {"A", "Toggle annotation mode"},
         {"Delete / Backspace", "Delete selected annotation"},
         {"Arrow keys", "Move selected annotation"},
         {"+  /  -", "Resize annotation font"},
         }},
        {                  "Modes",
         {
         {"P", "Toggle performance mode"},
         {"M", "Toggle metronome start / stop"},
         {",", "Metronome BPM - 1"},
         {".", "Metronome BPM + 1"},
         }},
        {   "Page Break Edit Mode",
         {
         {"X", "Toggle paper crop submode (top / bottom)"},
         {"Z", "Toggle paper crop submode (left / right)"},
         }},
    };

    // Count total rows: one header row per section + entries
    int total_rows = 0;
    for (auto& s : sections)
        total_rows += 1 + static_cast<int>(s.entries.size());

    QDialog dialog(this);
    dialog.setWindowTitle("Keyboard Shortcuts");
    dialog.setModal(true);
    dialog.resize(520, 560);

    QVBoxLayout layout(&dialog);

    auto* table = new QTableWidget(total_rows, 2, &dialog);
    table->setHorizontalHeaderLabels({"Key", "Action"});
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    table->verticalHeader()->setVisible(false);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionMode(QAbstractItemView::NoSelection);
    table->setShowGrid(false);
    table->setFocusPolicy(Qt::NoFocus);

    // Section headers use a slightly lighter shade of the window background.
    const QColor header_bg = palette().color(QPalette::Mid);
    const QColor header_fg = palette().color(QPalette::BrightText);
    QFont header_font;
    header_font.setBold(true);

    int row = 0;
    for (auto& section : sections) {
        // Section header spans both columns
        auto* header_item = new QTableWidgetItem(section.name);
        header_item->setBackground(header_bg);
        header_item->setForeground(header_fg);
        header_item->setFont(header_font);
        header_item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        table->setItem(row, 0, header_item);
        table->setItem(row, 1, new QTableWidgetItem());
        table->item(row, 1)->setBackground(header_bg);
        table->setSpan(row, 0, 1, 2);
        table->setRowHeight(row, 24);
        ++row;

        for (auto& e : section.entries) {
            table->setItem(row, 0, new QTableWidgetItem(e.key));
            table->setItem(row, 1, new QTableWidgetItem(e.action));
            table->setRowHeight(row, 22);
            ++row;
        }
    }

    layout.addWidget(table);

    QHBoxLayout button_layout;
    auto* ok_button = new QPushButton("OK", &dialog);
    connect(ok_button, &QPushButton::clicked, &dialog, &QDialog::accept);
    button_layout.addStretch();
    button_layout.addWidget(ok_button);
    layout.addLayout(&button_layout);

    dialog.exec();
}

void MusicReader::open_tour_dialog()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    try {
        TourDialog dialog(this);
        dialog.exec();
    } catch (const exception& e) {
        logger::error("Failed to open tour dialog: " + string(e.what()));
        display_error_message("Failed to open tour dialog: " + string(e.what()));
    }
}

optional<FontInfo> MusicReader::show_font_picker(QWidget* parent, const FontInfo& current)
{
    QDialog dialog(parent);
    dialog.setWindowTitle("Select Annotation Font");

    QVBoxLayout* layout = new QVBoxLayout(&dialog);

    QLabel* family_label = new QLabel("Font Family:", &dialog);
    layout->addWidget(family_label);

    QComboBox* font_combo = new QComboBox(&dialog);
    font_combo->addItem("Courier");
    font_combo->addItem("Helvetica");
    font_combo->addItem("Times");
    font_combo->addItem("Symbol");
    // Bravura is not offered for new text but appears here when an
    // existing music symbol annotation is being edited.
    if (current.family == "Bravura")
        font_combo->addItem("Bravura");

    int current_index = font_combo->findText(QString::fromStdString(current.family));
    if (current_index >= 0)
        font_combo->setCurrentIndex(current_index);
    layout->addWidget(font_combo);

    QLabel* size_label = new QLabel("Font Size:", &dialog);
    layout->addWidget(size_label);

    QComboBox* size_combo = new QComboBox(&dialog);
    size_combo->setEditable(true);
    for (float size : standard_font_sizes)
        size_combo->addItem(QString::number(static_cast<int>(size)));
    size_combo->setCurrentText(QString::number(static_cast<int>(current.size)));
    layout->addWidget(size_combo);

    QLabel* color_label = new QLabel("Font Color:", &dialog);
    layout->addWidget(color_label);

    auto [r, g, b] = current.color;
    QColor selected_color(r, g, b);

    QPushButton* color_button = new QPushButton(&dialog);
    color_button->setMinimumHeight(30);
    auto update_color_button = [color_button](const QColor& color) {
        color_button->setStyleSheet(QString("background-color: %1; border: 1px solid gray;").arg(color.name()));
        color_button->setText(color.name());
    };
    update_color_button(selected_color);

    QObject::connect(color_button, &QPushButton::clicked, [&dialog, &selected_color, update_color_button]() {
        QColor new_color = QColorDialog::getColor(selected_color, &dialog, "Select Font Color");
        if (new_color.isValid()) {
            selected_color = new_color;
            update_color_button(new_color);
        }
    });
    layout->addWidget(color_button);

    QDialogButtonBox* button_box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    QObject::connect(button_box, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(button_box, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(button_box);

    if (dialog.exec() != QDialog::Accepted)
        return nullopt;

    FontInfo result;
    result.family = font_combo->currentText().toStdString();
    bool ok = false;
    float typed = size_combo->currentText().toFloat(&ok);
    result.size = ok ? typed : current.size;
    result.color = {selected_color.red(), selected_color.green(), selected_color.blue()};
    return result;
}


void MusicReader::select_annotation_font()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    auto picked = show_font_picker(this, config_.annotation_font());
    if (!picked)
        return;

    config_.set_annotation_font(*picked);
    auto [pr, pg, pb] = picked->color;
    logger::info("Annotation font set to: family='{}', size={}, color=({},{},{})", picked->family, picked->size, pr, pg,
                 pb);
}

void MusicReader::goto_page_dialog()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    auto viewer = current_viewer();
    if (!viewer)
        return;

    int max_page = viewer->page_count();

    QDialog dialog(this);
    dialog.setWindowTitle("Go to Page");
    dialog.setModal(true);

    QVBoxLayout* layout = new QVBoxLayout(&dialog);

    QLabel* label = new QLabel(QString("Enter page number (1 - %1):").arg(max_page), &dialog);
    layout->addWidget(label);

    QLineEdit* line_edit = new QLineEdit(&dialog);
    line_edit->setValidator(new QIntValidator(1, max_page, line_edit));
    layout->addWidget(line_edit);

    QDialogButtonBox* button_box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(button_box);

    QObject::connect(button_box, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(button_box, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() == QDialog::Accepted) {
        bool ok = false;
        int page = line_edit->text().toInt(&ok);
        if (ok && page >= 1 && page <= max_page) {
            viewer->get_page(page);
        }
    }
}

void MusicReader::open_dev_status_dialog()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    DevStatusDialog::show(config_, this);
}

// Create the metronome dialog on first call, then restore its last
// known geometry and bring it on screen.
//
// The dialog is constructed with no_focus=true: PolyMetronomeLib then sets
// it up as a frameless, never activating tool palette so MusicReader keeps
// keyboard focus while the user clicks sliders/dials/buttons inside it.
// See PolyMetronomeDialog's constructor for the focus prevention details.
void MusicReader::show_metronome_dialog()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    if (!metronome_dialog_) {
        // First time construction: build the dialog and wire up everything
        // that must persist for the dialog's lifetime.
        metronome_dialog_ = new PolyMetronomeDialog(this, /*no_focus=*/true);
        // Closing only hides the dialog, so the tempo, meters and volumes the user set survive until the next open.
        metronome_dialog_->setAttribute(Qt::WA_DeleteOnClose, false);
        connect(metronome_dialog_, &QObject::destroyed, this, [this]() {
            metronome_dialog_ = nullptr;
        });

        // Watch for QEvent::Hide so we can persist the dialog's last
        // on screen geometry to the global config (see eventFilter()).
        // This is independent of the focus blocking event filter the
        // dialog installs on itself in no_focus mode. That filter only
        // watches FocusIn/WindowActivate and lives in the library.
        metronome_dialog_->installEventFilter(this);
    }

    // Restore the last on screen size and position from the global config.
    // Width/height are applied first so the dialog is the right size when
    // we test whether the saved top left corner is on a connected screen.
    const auto& pos = config_.metronome_dialog_pos();
    QScreen* target_screen = nullptr;
    if (pos[0] >= 0 && pos[1] >= 0)
        target_screen = QGuiApplication::screenAt(QPoint(pos[0], pos[1]));
    if (!target_screen)
        target_screen = windowHandle() ? windowHandle()->screen() : nullptr;
    if (!target_screen)
        target_screen = QGuiApplication::primaryScreen();

    if (target_screen) {
        // Clamp restored width/height to the target screen so an oversized
        // saved rect from a previous (larger) resolution can't push the
        // dialog off the new desktop.
        QRect avail = target_screen->availableGeometry();
        if (pos[2] > 0 && pos[3] > 0) {
            int w = min(pos[2], avail.width());
            int h = min(pos[3], avail.height());
            metronome_dialog_->resize(w, h);
        }
        if (pos[0] >= 0 && pos[1] >= 0 && QGuiApplication::screenAt(QPoint(pos[0], pos[1]))) {
            // Saved top left still lands on a connected screen. Nudge inward
            // if the (possibly clamped) size would now extend past the edge.
            QSize sz = metronome_dialog_->size();
            int x = min(pos[0], avail.right() - sz.width() + 1);
            int y = min(pos[1], avail.bottom() - sz.height() + 1);
            metronome_dialog_->move(x, y);
        } else {
            // No saved position, or the monitor it was on is gone. Centre on
            // whichever screen the main window lives on so the dialog can't
            // end up stranded off screen.
            metronome_dialog_->move(avail.center() - metronome_dialog_->rect().center());
        }
    } else if (pos[2] > 0 && pos[3] > 0) {
        // No screen info at all. Apply the saved size as is and let Qt place it.
        metronome_dialog_->resize(pos[2], pos[3]);
    }

    // show() and raise(), with no activateWindow(). That would
    // contradict the dialog's WA_ShowWithoutActivating attribute and pull
    // focus away from MusicReader. The dialog must never become the active
    // window; its WS_EX_NOACTIVATE style enforces that on Windows.
    metronome_dialog_->show();
    metronome_dialog_->raise();
}

void MusicReader::open_file_dialog_default_path()
{
    open_file_dialog("");
}

void MusicReader::open_file_dialog(const fs::path& pathname)
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    fs::path default_directory;

    if (!pathname.empty()) {
        default_directory = pathname;
    } else {
        auto doc = current_document();
        if (doc)
            default_directory = doc->filename().parent_path();
    }

    QStringList filenames =
        QFileDialog::getOpenFileNames(this, "Open PDF", to_qstring(default_directory), "PDF Files (*.pdf)");

    if (!filenames.isEmpty()) {
        for (const QString& name : filenames)
            open_pdf_in_tab(path_from_qstring(name));
    }
}

void MusicReader::create_fast_search_dialog()
{
    SAFE_METHOD;
    TRACE_CALL;

    FastFileSearchDialog::initialize_data(config_.music_directory());
    auto dsize = config_.fast_search_dialog_size();
    QRect size(dsize[0], dsize[1], dsize[2], dsize[3]);

    // The scan started by initialize_data fills the table while the dialog is hidden.
    fast_search_dialog_ = new FastFileSearchDialog(this, config_, size);
    logger::debug("create_fast_search_dialog done");
}

void MusicReader::open_fast_search_dialog()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    try {
        tab_widget_->setEnabled(false);
        fast_search_dialog_->show_dialog();
        // fast_search_dialog_->exec();
    } catch (const exception& e) {
        logger::error("Failed to open fast search dialog: " + string(e.what()));
    }

    tab_widget_->setEnabled(true);

    // Save dialog geometry
    QRect geometry = fast_search_dialog_->geometry();
    array<int, 4> size = {geometry.x(), geometry.y(), geometry.width(), geometry.height()};

    {
        ConfigFileGroupSave group_saver(config_);
        config_.set_fast_search_dialog_size(size);
        config_.set_music_directory(fast_search_dialog_->path());
    }

    for (const auto& file : fast_search_dialog_->selected_files().first)
        open_pdf_in_tab(file);
}

// UI Setup

void MusicReader::setup_UI()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    this->resize(600, 400);
    this->setWindowTitle("MusicReader");

    splitter_ = new QSplitter(Qt::Horizontal, this);

    create_bookmark_panel();
    splitter_->addWidget(bookmark_panel_);

    if (config_.horiz_tabs())
        tab_widget_ = new HorizontalTabWidget;
    else
        tab_widget_ = new VerticalTabsWidget;

    tab_widget_->setTabsClosable(true);
    tab_widget_->setContextMenuPolicy(Qt::CustomContextMenu);
    tab_widget_->tabBar()->setFocusPolicy(Qt::NoFocus);
    tab_widget_->setUsesScrollButtons(false);
    setup_tab_drag(tab_widget_);

    connect(tab_widget_, &QTabWidget::tabCloseRequested, this, &MusicReader::on_close_tab);
    // Annotation mode ends when another tab becomes current
    connect(tab_widget_, &QTabWidget::currentChanged, this, [this](int) {
        end_text_annotation_mode();
        on_tab_current_changed();
    });
    connect(tab_widget_, &QTabWidget::customContextMenuRequested, this, &MusicReader::show_context_menu);

    // repaint the tab bar when a tab is moved, plus save the new order to config
    auto* tab_bar = tab_widget_->tabBar();
    connect(tab_bar, &QTabBar::tabMoved, this, &MusicReader::on_tab_moved);

    splitter_->addWidget(tab_widget_);
    splitter_->setStretchFactor(0, 0); // Give bookmark panel minimal space
    splitter_->setStretchFactor(1, 1); // Document view gets priority

    // Adjust the bookmark panel width to fit contents
    bookmark_panel_->adjust_width();

    // Determine content width, ensuring a reasonable minimum
    int content_width = max(bookmark_panel_->width() + 20, 100);

    // Set initial splitter sizes: Bookmark panel gets calculated width, rest goes to document view
    splitter_->setSizes({content_width, width() - content_width});

    setCentralWidget(splitter_);

    create_menus();
    create_toolbar();
    create_status_bar();

    setWindowIcon(QIcon(":/MusicReader/images/gclef.png"));

    restore_window_state();

    // hides background image if there are open documents
    update_background();

    exit_button_ = new FullscreenExitButton(this);
    qApp->installEventFilter(this);

    if (config_.save_cadence_secs() > 0) {
        QTimer* autosave_timer = new QTimer(this);
        // cast to void just to avoid warning that we are discarding the return value. ugh.
        connect(autosave_timer, &QTimer::timeout, this, [this]() {
            // Collect the documents on the UI thread; the worker only saves them.
            vector<shared_ptr<Document>> documents;
            for (int i = 0; i < tab_widget_->count(); ++i) {
                auto doc = document_at(i);
                if (doc)
                    documents.push_back(doc);
            }

            for (auto* window : detached_windows_) {
                QTabWidget* tabs = window->tab_widget();
                for (int i = 0; i < tabs->count(); ++i) {
                    QWidget* page = tabs->widget(i);
                    if (!page)
                        continue;

                    auto* viewer = page->findChild<PDFViewer*>();
                    if (viewer)
                        documents.push_back(viewer->document());
                }
            }

            // The failures are reported on the UI thread.
            (void)QtConcurrent::run([documents]() {
                vector<fs::path> failed;
                for (auto& doc : documents)
                    if (!doc->save())
                        failed.push_back(doc->filename());
                return failed;
            }).then(this, [this](const vector<fs::path>& failed) {
                for (const auto& filename : failed)
                    on_save_failed(filename);
            });
        });

        autosave_timer->start(config_.save_cadence_secs() * 1000);
    }

    create_global_shortcuts();


    if (config_.restore_documents())
        QTimer::singleShot(0, this, [this]() {
            restore_open_documents();
        });

    // setup_mouse_hiding();

    // The directory scan runs on a worker thread, because it can take many
    // seconds; the dialog shows the files when it finishes.
    create_fast_search_dialog();

    setAcceptDrops(true);

    // Monitor screen changes
    for (QScreen* screen : QGuiApplication::screens()) {
        connect(screen, &QScreen::geometryChanged, this, &MusicReader::on_screen_geometry_changed);
        connect(screen, &QScreen::logicalDotsPerInchChanged, this, &MusicReader::on_screen_dpi_changed);
    }

    // Handle new screens being added
    connect(qApp, &QGuiApplication::screenAdded, this, [this](QScreen* screen) {
        connect(screen, &QScreen::geometryChanged, this, &MusicReader::on_screen_geometry_changed);
        connect(screen, &QScreen::logicalDotsPerInchChanged, this, &MusicReader::on_screen_dpi_changed);
    });

    // Show tour prompt for first time users
    QTimer::singleShot(500, this, [this]() {
        check_first_run_tour();
    });
}

void MusicReader::create_menus()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    QMenuBar* menu_bar = menuBar();

    create_file_menu(menu_bar);
    create_edit_menu(menu_bar);
    create_view_menu(menu_bar);
    create_musescore_menu(menu_bar);
    create_help_menu(menu_bar);

    menuBar()->setStyleSheet(R"(
        QMenu::item {
            font-weight: normal;
        }
        QMenu::item:disabled {
            color: gray;
        })");

    if (!config_.show_menu())
        menu_bar->hide();
}

void MusicReader::create_file_menu(auto* menu_bar)
{
    SAFE_METHOD;
    TRACE_CALL;

    // File menu
    QMenu* file_menu = menu_bar->addMenu("&File");
    QAction* action;

    action = new QAction("&Fast Search...", this);
    connect(action, &QAction::triggered, this, &MusicReader::open_fast_search_dialog);
    file_menu->addAction(action);

    action = new QAction("&Open...", this);
    file_menu->addAction(action);
    connect(action, &QAction::triggered, this, &MusicReader::open_file_dialog_default_path);


    open_recent_menu_ = new StayOpenMenu("Open &Recent", this);
    file_menu->addMenu(open_recent_menu_);
    connect(open_recent_menu_, &QMenu::aboutToShow, this, &MusicReader::update_recent_files_list);

    file_menu->addSeparator();

    action = new QAction("&Settings...", this);
    connect(action, &QAction::triggered, this, &MusicReader::open_config_dialog);
    file_menu->addAction(action);

    QAction* exit_action = new QAction("E&xit", this);
    connect(exit_action, &QAction::triggered, this, &QMainWindow::close);
    file_menu->addAction(exit_action);
}

void MusicReader::create_musescore_menu(auto* menu_bar)
{
    SAFE_METHOD;
    TRACE_CALL;

    QMenu* musescore_menu = menu_bar->addMenu("&MuseScore");

    QAction* action = new QAction("&Create Book...", this);
    connect(action, &QAction::triggered, this, &MusicReader::open_create_book_dialog);
    musescore_menu->addAction(action);

    action = new QAction("&Export to PDF...", this);
    connect(action, &QAction::triggered, this, &MusicReader::open_musescore_export_dialog);
    musescore_menu->addAction(action);
}

void MusicReader::create_edit_menu(auto* menu_bar)
{
    SAFE_METHOD;
    TRACE_CALL;

    edit_menu_ = menu_bar->addMenu("&Edit");

    if (!undo_action_) {
        undo_action_ = new QAction("Undo", this);
        undo_action_->setShortcut(QKeySequence::Undo);
        connect(undo_action_, &QAction::triggered, bookmark_panel_, &BookmarkPanel::undo);
        addAction(undo_action_);
    }
    edit_menu_->addAction(undo_action_);

    if (!redo_action_) {
        redo_action_ = new QAction("Redo", this);
        redo_action_->setShortcut(QKeySequence::Redo);
        connect(redo_action_, &QAction::triggered, bookmark_panel_, &BookmarkPanel::redo);
        addAction(redo_action_);
    }
    edit_menu_->addAction(redo_action_);
    update_undo_actions();

    edit_menu_->addSeparator();

    QAction* set_bookmarks_action = new QAction("Set bookmarks from file", this);
    connect(set_bookmarks_action, &QAction::triggered, this, &MusicReader::set_bookmarks_from_file);
    edit_menu_->addAction(set_bookmarks_action);
    QAction* save_bookmarks_action = new QAction("Save bookmarks to file", this);
    connect(save_bookmarks_action, &QAction::triggered, this, &MusicReader::save_bookmarks_to_file);
    edit_menu_->addAction(save_bookmarks_action);

    edit_menu_->addSeparator();

    QAction* select_font_action = new QAction("Select Annotation &Font...", this);
    connect(select_font_action, &QAction::triggered, this, &MusicReader::select_annotation_font);
    edit_menu_->addAction(select_font_action);

    edit_menu_->addSeparator();

    if (text_annotation_action_) {
        text_annotation_action_->setText("Text &Annotation Mode");
        edit_menu_->addAction(text_annotation_action_);
    }

    connect(edit_menu_, &QMenu::aboutToShow, this,
            [this, set_bookmarks_action, save_bookmarks_action, select_font_action]() {
                auto doc = current_document().get();

                // keep it safe, only enable if the action is possible
                set_bookmarks_action->setEnabled(doc && !doc->is_read_only() && doc->bookmarks_file_exists());
                save_bookmarks_action->setEnabled(doc && doc->bookmarks().size() > 0);
                select_font_action->setEnabled(!doc || !doc->is_read_only());
            });
}

void MusicReader::create_view_menu(auto* menu_bar)
{
    SAFE_METHOD;
    TRACE_CALL;

    QMenu* view_menu = menu_bar->addMenu("&View");

    if (!bookmark_menu_action_) {
        bookmark_menu_action_ = new QAction("Show Bookmarks", this);
        bookmark_menu_action_->setShortcut(QKeySequence("Ctrl+B"));
        bookmark_menu_action_->setShortcutContext(Qt::ApplicationShortcut);
        bookmark_menu_action_->setCheckable(true);
        connect(bookmark_menu_action_, &QAction::triggered, this, &MusicReader::toggle_bookmark_panel);
    }
    bookmark_menu_action_->setChecked(true);
    view_menu->addAction(bookmark_menu_action_);

    if (!tabs_menu_action_) {
        tabs_menu_action_ = new QAction("Show Document &Tabs", this);
        tabs_menu_action_->setShortcut(Qt::Key_T);
        tabs_menu_action_->setShortcutContext(Qt::ApplicationShortcut);
        tabs_menu_action_->setCheckable(true);
        connect(tabs_menu_action_, &QAction::triggered, this, &MusicReader::toggle_tab_visibility);
        addAction(tabs_menu_action_);
    }
    tabs_menu_action_->setChecked(tabs_visible_);
    view_menu->addAction(tabs_menu_action_);

    if (!menubar_menu_action_) {
        menubar_menu_action_ = new QAction("&Menu Bar", this);
        menubar_menu_action_->setCheckable(true);
        connect(menubar_menu_action_, &QAction::triggered, this, &MusicReader::toggle_menu_visibility);
    }
    menubar_menu_action_->setChecked(config_.show_menu());
    view_menu->addAction(menubar_menu_action_);

    if (!toolbar_menu_action_) {
        toolbar_menu_action_ = new QAction("Tool Bar", this);
        toolbar_menu_action_->setCheckable(true);
        connect(toolbar_menu_action_, &QAction::triggered, this, &MusicReader::toggle_toolbar_visibility);
    }
    toolbar_menu_action_->setChecked(true);
    view_menu->addAction(toolbar_menu_action_);

    if (!statusbar_menu_action_) {
        statusbar_menu_action_ = new QAction("&Status Bar", this);
        statusbar_menu_action_->setCheckable(true);
        connect(statusbar_menu_action_, &QAction::triggered, this, &MusicReader::toggle_statusbar_visibility);
    }
    statusbar_menu_action_->setChecked(config_.show_status_bar());
    view_menu->addAction(statusbar_menu_action_);

    if (config_.in_dev_mode()) {
        view_menu->addSeparator();
        auto* dev_action = new QAction("Show &Developer Status Dialog...", this);
        connect(dev_action, &QAction::triggered, this, &MusicReader::open_dev_status_dialog);
        view_menu->addAction(dev_action);
    }

    view_menu->addSeparator();
    auto* action = new QAction("View Log...", this);
    connect(action, &QAction::triggered, this, &MusicReader::show_log_file);
    view_menu->addAction(action);

    action = new QAction("Copy log to clipboard", this);
    connect(action, &QAction::triggered, this, &MusicReader::copy_log_to_clipboard);
    view_menu->addAction(action);

    view_menu->addSeparator();

    if (!goto_action_) {
        goto_action_ = new QAction("&Goto Page...", this);
        goto_action_->setShortcut(QKeySequence(Qt::Key_G));
        connect(goto_action_, &QAction::triggered, this, &MusicReader::goto_page_dialog);
        addAction(goto_action_);
    }
    view_menu->addAction(goto_action_);

    connect(view_menu, &QMenu::aboutToShow, this, [this]() {
        auto doc = current_document().get();
        goto_action_->setEnabled(doc);
    });

    view_menu->addSeparator();
    QAction* metronome_action = new QAction("&Metronome...", this);
    connect(metronome_action, &QAction::triggered, this, &MusicReader::show_metronome_dialog);
    view_menu->addAction(metronome_action);
}


void MusicReader::create_help_menu(auto* menu_bar)
{
    SAFE_METHOD;
    TRACE_CALL;

    QMenu* help_menu = menu_bar->addMenu("&Help");

    QAction* shortcuts_action = new QAction("&Keyboard Shortcuts...", this);
    connect(shortcuts_action, &QAction::triggered, this, &MusicReader::show_keyboard_shortcuts);
    help_menu->addAction(shortcuts_action);

    QAction* tour_action = new QAction("&Tour...", this);
    connect(tour_action, &QAction::triggered, this, &MusicReader::open_tour_dialog);
    help_menu->addAction(tour_action);

    help_menu->addSeparator();

    QAction* about_action = new QAction("&About MusicReader...", this);
    connect(about_action, &QAction::triggered, this, &MusicReader::show_about_dialog);
    help_menu->addAction(about_action);
}

void MusicReader::show_context_menu(const QPoint& pos)
{
    SAFE_METHOD;
    TRACE_CALL;

    auto viewer = current_viewer();
    if (!viewer)
        return;
    if (viewer->in_page_break_edit_mode())
        return; // don't show menu in this mode, right click is used for deleting

    QMenu context_menu(this);

    QAction* reload_action = new QAction("Reload", this);
    reload_action->setShortcut(QKeySequence("F5"));
    connect(reload_action, &QAction::triggered, this, &MusicReader::on_reload_document);

    QAction* edit_action = new QAction("Edit...", this);
    edit_action->setShortcut(QKeySequence("F2"));
    connect(edit_action, &QAction::triggered, this, &MusicReader::on_external_edit_document);

    QAction* open_folder_action = new QAction("Open from containing folder...", this);
    connect(open_folder_action, &QAction::triggered, this, &MusicReader::open_file_dialog_default_path);

    QAction* browse_folder_action = new QAction("Browse containing folder...", this);
    connect(browse_folder_action, &QAction::triggered, this, &MusicReader::on_browse_folder);

    context_menu.addAction(reload_action);
    context_menu.addSeparator();
    context_menu.addAction(edit_action);
    context_menu.addAction(open_folder_action);
    context_menu.addAction(browse_folder_action);

    // Offer to favorite the document only when it is not already a favorite.
    auto doc = viewer->document();
    if (!document_info::is_favorite(doc->filename())) {
        QAction* favorite_action = new QAction("Add to Favorites", this);
        connect(favorite_action, &QAction::triggered, this, [doc]() {
            document_info::set_favorite(doc->filename(), true);
        });
        context_menu.addSeparator();
        context_menu.addAction(favorite_action);
    }

    context_menu.exec(tab_widget_->mapToGlobal(pos));
}

void MusicReader::create_global_shortcuts()
{
    // Single key shortcuts should not fire when typing in text fields
    auto is_text_input_focused = []() {
        QWidget* focus_widget = QApplication::focusWidget();
        return focus_widget && (qobject_cast<QLineEdit*>(focus_widget) || qobject_cast<QTextEdit*>(focus_widget));
    };

    QShortcut* shortcut = new QShortcut(QKeySequence("Ctrl+D"), this);
    shortcut->setContext(Qt::ApplicationShortcut);
    connect(shortcut, &QShortcut::activated, this, &MusicReader::add_bookmark);

    shortcut = new QShortcut(QKeySequence("PageUp"), this);
    shortcut->setContext(Qt::ApplicationShortcut);
    connect(shortcut, &QShortcut::activated, this, &MusicReader::on_page_up);

    shortcut = new QShortcut(Qt::Key_B, this);
    shortcut->setContext(Qt::WindowShortcut);
    connect(shortcut, &QShortcut::activated, this, [this, is_text_input_focused]() {
        if (is_text_input_focused())
            return;
        add_bookmark();
    });

    shortcut = new QShortcut(Qt::Key_1, this);
    shortcut->setContext(Qt::WindowShortcut);
    connect(shortcut, &QShortcut::activated, this, [this, is_text_input_focused]() {
        if (is_text_input_focused())
            return;
        set_page_view_count(1);
    });

    shortcut = new QShortcut(Qt::Key_2, this);
    shortcut->setContext(Qt::WindowShortcut);
    connect(shortcut, &QShortcut::activated, this, [this, is_text_input_focused]() {
        if (is_text_input_focused())
            return;
        set_page_view_count(2);
    });

    shortcut = new QShortcut(Qt::Key_S, this);
    shortcut->setContext(Qt::WindowShortcut);
    connect(shortcut, &QShortcut::activated, this, [this, is_text_input_focused]() {
        if (is_text_input_focused())
            return;
        toggle_page_step();
    });

    shortcut = new QShortcut(Qt::Key_O, this);
    shortcut->setContext(Qt::WindowShortcut);
    connect(shortcut, &QShortcut::activated, this, [this, is_text_input_focused]() {
        if (is_text_input_focused())
            return;
        open_file_dialog_default_path();
    });

    shortcut = new QShortcut(QKeySequence(Qt::Key_F), this);
    shortcut->setContext(Qt::WindowShortcut);
    connect(shortcut, &QShortcut::activated, this, [this, is_text_input_focused]() {
        if (is_text_input_focused())
            return;
        open_fast_search_dialog();
    });

    shortcut = new QShortcut(Qt::Key_Z, this);
    shortcut->setContext(Qt::WindowShortcut);
    connect(shortcut, &QShortcut::activated, this, [this, is_text_input_focused]() {
        if (is_text_input_focused())
            return;
        auto viewer = current_viewer();
        if (viewer && viewer->in_page_break_edit_mode()) {
            viewer->set_page_break_sub_mode(viewer->page_break_sub_mode() == PageBreakSubMode::EditPaperCropLR
                                                ? PageBreakSubMode::EditBreaks
                                                : PageBreakSubMode::EditPaperCropLR);
            return;
        }
        toggle_page_zoom();
    });

    shortcut = new QShortcut(Qt::Key_P, this);
    shortcut->setContext(Qt::WindowShortcut);
    connect(shortcut, &QShortcut::activated, this, [this, is_text_input_focused]() {
        if (is_text_input_focused())
            return;
        toggle_performance_mode();
    });

    shortcut = new QShortcut(Qt::Key_A, this);
    shortcut->setContext(Qt::WindowShortcut);
    connect(shortcut, &QShortcut::activated, this, [this, is_text_input_focused]() {
        if (is_text_input_focused())
            return;
        toggle_text_annotation_mode();
    });

    shortcut = new QShortcut(Qt::Key_X, this);
    shortcut->setContext(Qt::WindowShortcut);
    connect(shortcut, &QShortcut::activated, this, [this, is_text_input_focused]() {
        if (is_text_input_focused())
            return;
        auto viewer = current_viewer();
        if (!viewer || !viewer->in_page_break_edit_mode())
            return;
        viewer->set_page_break_sub_mode(viewer->page_break_sub_mode() == PageBreakSubMode::EditPaperCrop
                                            ? PageBreakSubMode::EditBreaks
                                            : PageBreakSubMode::EditPaperCrop);
    });

    shortcut = new QShortcut(Qt::Key_Space, this);
    shortcut->setContext(Qt::ApplicationShortcut);
    connect(shortcut, &QShortcut::activated, this, [this, is_text_input_focused]() {
        if (is_text_input_focused())
            return;
        on_page_down();
    });

    // Metronome shortcuts. M opens the dialog if it isn't up yet, otherwise
    // toggles play/stop. Comma/period nudge BPM down/up by 1, calling the
    // dialog's set_bpm() (the same path the +/- buttons use) so the current
    // beat position in the measure is preserved. Do not call apply_state() here
    // because it resets the sequence playback.
    shortcut = new QShortcut(Qt::Key_M, this);
    shortcut->setContext(Qt::ApplicationShortcut);
    connect(shortcut, &QShortcut::activated, this, [this, is_text_input_focused]() {
        if (is_text_input_focused())
            return;
        if (!metronome_dialog_)
            show_metronome_dialog();
        else
            metronome_dialog_->toggle_start_stop();
    });

    shortcut = new QShortcut(Qt::Key_Comma, this);
    shortcut->setContext(Qt::ApplicationShortcut);
    connect(shortcut, &QShortcut::activated, this, [this, is_text_input_focused]() {
        if (is_text_input_focused())
            return;
        if (metronome_dialog_)
            metronome_dialog_->set_bpm(metronome_dialog_->state().bpm - 1);
    });

    shortcut = new QShortcut(Qt::Key_Period, this);
    shortcut->setContext(Qt::ApplicationShortcut);
    connect(shortcut, &QShortcut::activated, this, [this, is_text_input_focused]() {
        if (is_text_input_focused())
            return;
        if (metronome_dialog_)
            metronome_dialog_->set_bpm(metronome_dialog_->state().bpm + 1);
    });

    shortcut = new QShortcut(QKeySequence("F5"), this);
    shortcut->setContext(Qt::ApplicationShortcut);
    connect(shortcut, &QShortcut::activated, this, &MusicReader::on_reload_document);

    shortcut = new QShortcut(QKeySequence("F2"), this);
    shortcut->setContext(Qt::ApplicationShortcut);
    connect(shortcut, &QShortcut::activated, this, &MusicReader::on_external_edit_document);
}

void MusicReader::create_toolbar()
{
    SAFE_METHOD;
    TRACE_FUNCTION;

    toolbar_ = new QToolBar("Toolbar");
    Qt::ToolBarArea area = Qt::LeftToolBarArea;
    switch (config_.toolbar_location()) {
        case ToolbarLocation::Top: area = Qt::TopToolBarArea; break;
        case ToolbarLocation::Bottom: area = Qt::BottomToolBarArea; break;
        case ToolbarLocation::Left: area = Qt::LeftToolBarArea; break;
        case ToolbarLocation::Right: area = Qt::RightToolBarArea; break;
        default: logger::error("Invalid toolbar location in config"); ;
    }
    addToolBar(area, toolbar_);

    {
        QAction* action = new QAction(style()->standardIcon(QStyle::SP_FileDialogContentsView), "", this);
        action->setToolTip("Search for file... (F)");
        connect(action, &QAction::triggered, this, &MusicReader::open_fast_search_dialog);
        toolbar_->addAction(action);

        action = new QAction(style()->standardIcon(QStyle::SP_DialogOpenButton), "", this);
        action->setToolTip("Open File...(O)");
        connect(action, &QAction::triggered, this, &MusicReader::open_file_dialog_default_path);
        toolbar_->addAction(action);
    }

    single_icon_ = style()->standardIcon(QStyle::SP_FileIcon);
    double_icon_ = create_double_icon();

    if (in_single_page_mode())
        view_toggle_action_ = new QAction(single_icon_, "", this);
    else
        view_toggle_action_ = new QAction(double_icon_, "", this);

    view_toggle_action_->setToolTip("View one/two pages (1/2)");
    connect(view_toggle_action_, &QAction::triggered, this, &MusicReader::on_toggle_view_mode);
    toolbar_->addAction(view_toggle_action_);

    page_by_1_icon_ = QIcon(":/MusicReader/images/page_by_1.ico");
    page_by_2_icon_ = QIcon(":/MusicReader/images/page_by_2.ico");

    page_step_action_ = new QAction(config_.page_step_size() == 1 ? page_by_1_icon_ : page_by_2_icon_, "", this);
    connect(page_step_action_, &QAction::triggered, this, &MusicReader::toggle_page_step);
    page_step_action_->setToolTip("Page Step (S)");
    toolbar_->addAction(page_step_action_);

    zoomin_icon_ = QIcon(":/MusicReader/images/zoomin.ico");
    zoomout_icon_ = QIcon(":/MusicReader/images/zoomout.ico");
    zoom_in_out_action_ = new QAction(config_.zoom_to_content() ? zoomout_icon_ : zoomin_icon_, "", this);
    connect(zoom_in_out_action_, &QAction::triggered, this, &MusicReader::toggle_page_zoom);
    zoom_in_out_action_->setToolTip("Toggle zoom to content (Z)");
    toolbar_->addAction(zoom_in_out_action_);

    page_break_edit_action_ = new QAction(QIcon(":/MusicReader/images/page_break.ico"), "", this);
    page_break_edit_action_->setToolTip("Edit Page Breaks");
    page_break_edit_action_->setCheckable(true);
    connect(page_break_edit_action_, &QAction::triggered, this, &MusicReader::toggle_page_break_edit_mode);
    toolbar_->addAction(page_break_edit_action_);

    performance_mode_action_ = new QAction(QIcon(":/MusicReader/images/perform.ico"), "", this);
    performance_mode_action_->setToolTip("Toggle Performance Mode (P)");
    performance_mode_action_->setCheckable(true);
    connect(performance_mode_action_, &QAction::triggered, this, &MusicReader::toggle_performance_mode);
    toolbar_->addAction(performance_mode_action_);

    text_annotation_action_ = new QAction(QIcon(":/MusicReader/images/annotation.ico"), "", this);
    text_annotation_action_->setToolTip("Text Annotation Mode (A)\nRight click for font settings");
    text_annotation_action_->setCheckable(true);
    // text_annotation_action_->setEnabled(config_.debug_annotations());
    connect(text_annotation_action_, &QAction::triggered, this, &MusicReader::toggle_text_annotation_mode);
    toolbar_->addAction(text_annotation_action_);

    // Add right click context menu to annotation button for font settings
    if (QWidget* annotation_button = toolbar_->widgetForAction(text_annotation_action_)) {
        annotation_button->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(annotation_button, &QWidget::customContextMenuRequested, this, [this](const QPoint&) {
            select_annotation_font();
        });
    }

    create_music_palette();

    {
        auto* action = new QAction(QIcon(QPixmap(":/MusicReader/images/gear.png")), "", this);
        action->setToolTip("Settings");
        connect(action, &QAction::triggered, this, &MusicReader::open_config_dialog);
        toolbar_->addAction(action);
    }

    {
        auto* action = new QAction(QIcon(":/MusicReader/images/metronome.svg"), "", this);
        action->setToolTip("Metronome");
        connect(action, &QAction::triggered, this, &MusicReader::show_metronome_dialog);
        toolbar_->addAction(action);
    }

    QWidget* spacer = new QWidget();
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    toolbar_->addWidget(spacer);

    toolbar_page_selector_ = new QComboBox();
    toolbar_page_selector_->setEditable(false);
    toolbar_page_selector_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    toolbar_page_selector_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    toolbar_page_selector_->setMinimumContentsLength(1);

    QWidget* page_container = new QWidget();
    QHBoxLayout* page_layout = new QHBoxLayout(page_container);
    page_layout->setContentsMargins(0, 0, 0, 0);
    page_layout->addStretch();
    page_layout->addWidget(toolbar_page_selector_);
    page_layout->addStretch();
    page_container->setMaximumWidth(toolbar_page_selector_->sizeHint().width());
    // Hidden until a document is shown. An empty combo box asks for a width
    // of seven characters, which widens the toolbar; the toolbar then narrows
    // once the selector holds page labels, and that resizes the page.
    toolbar_page_selector_action_ = toolbar_->addWidget(page_container);
    toolbar_page_selector_action_->setVisible(false);

    connect(toolbar_page_selector_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            &MusicReader::on_toolbar_page_changed);

    toolbar_clock_ = new QLCDNumber(5);
    toolbar_clock_->setSegmentStyle(QLCDNumber::Flat);
    toolbar_clock_->setFrameStyle(QFrame::NoFrame);
    toolbar_clock_->setFixedSize(60, 20);

    QWidget* clock_container = new QWidget();
    QHBoxLayout* clock_layout = new QHBoxLayout(clock_container);
    clock_layout->setContentsMargins(0, 0, 0, 0);
    clock_layout->addStretch();
    clock_layout->addWidget(toolbar_clock_);
    clock_layout->addStretch();
    clock_container->setMaximumWidth(toolbar_clock_->sizeHint().width());
    toolbar_->addWidget(clock_container);

    QTimer* clock_timer = new QTimer(this);
    connect(clock_timer, &QTimer::timeout, this, [this]() {
        toolbar_clock_->display(QTime::currentTime().toString("HH:mm"));
    });
    clock_timer->start(1000);
    toolbar_clock_->display(QTime::currentTime().toString("HH:mm"));
}

void MusicReader::create_bookmark_panel()
{
    SAFE_METHOD;
    TRACE_CALL;

    bookmark_panel_ = new BookmarkPanel(this);
    connect(bookmark_panel_, &BookmarkPanel::bookmark_clicked, this, &MusicReader::go_to_bookmark);

    // The X button in the panel's title bar calls toggle_bookmark_panel,
    // which hides the panel and clears the check mark on the View menu's
    // Bookmarks item. If the panel hid itself, the menu would still show
    // it as visible.
    connect(bookmark_panel_, &BookmarkPanel::close_clicked, this, &MusicReader::toggle_bookmark_panel);
}

void MusicReader::create_status_bar()
{
    SAFE_METHOD;
    TRACE_CALL;

    status_bar_ = new StatusBar();
    setStatusBar(status_bar_);
    status_bar_->setVisible(config_.show_status_bar());

    // Display initial memory usage
    update_memory_usage();

    // Start timer to update memory usage every 30 seconds
    timer_ = new QTimer(this);
    connect(timer_, &QTimer::timeout, this, &MusicReader::update_memory_usage);
    timer_->start(30'000);
}

QIcon MusicReader::create_double_icon()
{
    SAFE_METHOD;
    TRACE_CALL;

    QIcon single_icon = style()->standardIcon(QStyle::SP_FileIcon);
    QSize icon_size = single_icon.actualSize(QSize(32, 32));

    QPixmap pixmap(icon_size.width() * 2, icon_size.height());
    pixmap.fill(Qt::transparent);

    QPainter painter(&pixmap);
    single_icon.paint(&painter, 0, 0, icon_size.width(), icon_size.height());
    single_icon.paint(&painter, icon_size.width(), 0, icon_size.width(), icon_size.height());
    painter.end();

    return QIcon(pixmap);
}
