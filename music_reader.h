#pragma once

#include <QtWidgets>
#include <memory>
#include <optional>
#include <filesystem>

#include "config_file.h"
#include "font_info.h"
#include "performance_mode.h"

class BookmarkPanel;
class DetachedWindow;
class Document;
class PDFViewer;
class StatusBar;
class FileViewer;
class FastFileSearchDialog;
class FullscreenExitButton;
class PolyMetronomeDialog;

class MusicReader : public QMainWindow {
    Q_OBJECT

public:
    MusicReader(QWidget* parent = nullptr);
    ~MusicReader() override;

    std::shared_ptr<Document> current_document(const std::string& log_msg = "") const;
    std::pair<int, bool> current_page(const std::string& log_msg = "") const;


    // Opens filename in a new tab, or in tab_to_use when given. A file already open in a tab is focused instead of
    // opened again. Returns the viewer that shows the file, or nullptr when the file cannot be opened.
    PDFViewer* open_pdf_in_tab(const std::filesystem::path& filename,
                               int page = 1,
                               PDFViewer* tab_to_use = nullptr,
                               bool is_temporary = false);
    std::shared_ptr<Document> open_pdf_document(const std::filesystem::path& filename);

    // Loads filename again from disk in its open tab, so the display shows the
    // file as it is now. Opens a tab when the file is not open, and brings the
    // tab to the front.
    void reload_or_open_pdf_in_tab(const std::filesystem::path& filename);

    // Loads filename again from disk when it is open in a tab, after the file
    // was replaced. Changes not saved yet are dropped.
    void reload_open_pdf(const std::filesystem::path& filename);

    // Reloads filename and tells the user that a change to it was not saved.
    void on_save_failed(const std::filesystem::path& filename);

    void display_error_message(const std::string& msg);
    bool display_query(const std::string& msg);

    ConfigFile& config() { return config_; }
    const ConfigFile& config() const { return config_; }

public slots:
    void on_annotation_mode_changed(bool enabled);

private slots:
    void show_titlebar_menu();
    void on_browse_folder();
    void on_tab_current_changed();
    void copy_log_to_clipboard();
    void goto_page_dialog();
    void on_tab_moved(int from, int to);
    void on_application_state_changed(Qt::ApplicationState state);
    void on_screen_geometry_changed(const QRect& geometry);
    void on_screen_dpi_changed(qreal dpi);
    void force_redraw_all_viewers();
    void on_toolbar_page_changed(int page);
    void on_viewer_page_changed(int page_num);
    void select_annotation_font();

public:
    // Reusable font picker. Returns nullopt if the user cancelled. Does not
    // touch global config; the caller decides what to do with the result.
    static std::optional<FontInfo> show_font_picker(QWidget* parent, const FontInfo& current);

private:
    std::shared_ptr<Document> document_at(int index) const;
    PDFViewer* current_tab() const;
    std::filesystem::path current_document_name() const;
    PDFViewer* viewer_tab(int index) const;
    PDFViewer* current_viewer(const std::string& log_err = "") const;

    void create_help_menu(auto* menu_bar);
    void show_about_dialog();

    void on_page_down();
    void on_page_up();

    void set_bookmarks_from_file();
    void save_bookmarks_to_file();

    void closeEvent(QCloseEvent* event) override;
    bool nativeEvent(const QByteArray& event_type, void* message, qintptr* result) override;
    QMenu* createPopupMenu() override { return nullptr; }

    // called after config file changed, update all the UI to reflect
    // the current settings vis-a-vis status bar, etc.
    void on_config_saved();

    void set_toolbar_visibility();
    void set_statusbar_visibility();
    void set_menu_visibility();

    void show_log_file();

    void update_bookmark_panel();
    void add_bookmark();

    void setup_UI();
    void create_bookmark_panel();
    void create_menus();
    void create_file_menu(auto*);
    void create_edit_menu(auto*);
    void create_view_menu(auto*);
    void create_musescore_menu(auto*);
    void create_global_shortcuts();

    void open_tour_dialog();
    void show_keyboard_shortcuts();
    void check_first_run_tour();

    void create_toolbar();
    void create_status_bar();

    void update_memory_usage();
    void update_background();

    void show_log_content();

    void open_file_dialog_default_path();
    void open_file_dialog(const std::filesystem::path& pathname);
    void open_dev_status_dialog();
    void show_metronome_dialog();

    void open_fast_search_dialog();
    void open_config_dialog();
    void open_musescore_export_dialog();
    void open_create_book_dialog();
    void update_recent_files_list();
    void toggle_bookmark_panel();
    void toggle_toolbar_visibility();
    void toggle_menu_visibility();
    void toggle_statusbar_visibility();

    void update_logging_level();

    // Creates the fast file search dialog and starts its file scan. Called once, from setup_UI.
    void create_fast_search_dialog();

    void refresh_all_documents();
    void save_config();
    void save_open_documents_to_config();
    void restore_window_state();
    void show_page_count();

    void restore_open_documents();
    void save_window_state_to_config();
    void check_for_errors_on_exit();

    // Focuses on the specified tab
    void focus_on_tab(int index);

    bool in_single_page_mode() const;
    void toggle_page_zoom();
    void toggle_page_step();

    void toggle_text_annotation_mode();
    void end_text_annotation_mode();
    void toggle_performance_mode();
    void toggle_page_break_edit_mode();

    // Switches every viewer, in the main window and in detached windows, to
    // mode. Each viewer stays on the physical page it showed. The only
    // function that changes the mode.
    void set_performance_mode(PerformanceMode::Mode mode);

    void on_close_tab(int index);

    // Tab drag: a tab released outside the tab bar moves to the tab widget or
    // window under the pointer, or into a new window.
    void setup_tab_drag(QTabWidget* tabs);
    void on_tab_drag_finished(QTabWidget* source, int index, const QPoint& global_pos);
    void move_detached_page(QTabWidget* source, QTabWidget* target, QWidget* page, const QString& label, int index);
    DetachedWindow* create_detached_window();
    void rebind_viewer(QWidget* page, QTabWidget* target);
    StatusBar* status_bar_for(QTabWidget* tabs) const;
    void focus_viewer(PDFViewer* viewer);
    void update_title();

    // Enables the Undo and Redo actions when the current document can undo or redo. Disabled actions also disable
    // their Ctrl+Z and Ctrl+Y shortcuts, so this runs whenever the current document or its undo state changes.
    void update_undo_actions();

    QIcon create_double_icon();
    void on_toggle_view_mode();
    void set_page_view_count(int count);

    void go_to_bookmark(int page_num);
    void show_context_menu(const QPoint& pos);

    void on_reload_document();

    // What reload_viewer does with the document's changes that are not saved yet.
    enum class UnsavedChanges {
        Save,
        Discard
    };

    // Loads the file of viewer again from disk and replaces the document in it.
    void reload_viewer(PDFViewer* viewer, UnsavedChanges unsaved_changes);

    void on_external_edit_document(); // edit with external viewer

    // Check if the given document is open in any window and return its viewer
    PDFViewer* open_viewer(const std::filesystem::path& name) const;

    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

    void keyPressEvent(QKeyEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

    // Mouse hide methods
    void setup_mouse_hiding();
    void reset_cursor_timer();
    bool handle_mouse_movement(QObject* watched, QEvent* event);

    void toggle_tab_visibility();


    StatusBar* status_bar_ = nullptr;
    QSplitter* splitter_ = nullptr;
    BookmarkPanel* bookmark_panel_ = nullptr;
    QTabWidget* tab_widget_ = nullptr;
    std::vector<DetachedWindow*> detached_windows_;

    QMenu* open_recent_menu_ = nullptr;
    QMenu* edit_menu_ = nullptr;
    QAction* undo_action_ = nullptr;
    QAction* redo_action_ = nullptr;
    QAction* goto_action_ = nullptr;
    QAction* bookmark_menu_action_ = nullptr;
    QToolBar* toolbar_ = nullptr;
    QComboBox* toolbar_page_selector_ = nullptr;
    // The toolbar action that shows or hides toolbar_page_selector_.
    QAction* toolbar_page_selector_action_ = nullptr;

    // The page labels toolbar_page_selector_ holds, so a page turn that keeps the same labels only moves the selection.
    std::vector<std::string> toolbar_page_displays_;
    QLCDNumber* toolbar_clock_ = nullptr;

    QAction* view_toggle_action_ = nullptr;
    QAction* page_step_action_ = nullptr;
    QAction* zoom_in_out_action_ = nullptr;
    QAction* statusbar_menu_action_ = nullptr;
    QAction* toolbar_menu_action_ = nullptr;
    QAction* menubar_menu_action_ = nullptr;
    QAction* tabs_menu_action_ = nullptr;

    QAction* text_annotation_action_ = nullptr;
    QAction* page_break_edit_action_ = nullptr;
    QAction* performance_mode_action_ = nullptr;
    bool text_annotation_mode_ = false;

    // SMuFL music symbol palette: shown only while in annotation mode. Each
    // action is checkable and exclusive within music_palette_group_; selecting
    // one sets the active viewer's pending music symbol so the next click
    // places that glyph. Selecting it again (or none) clears the pending state.
    QActionGroup* music_palette_group_ = nullptr;
    std::vector<QAction*> music_palette_actions_;
    void create_music_palette();
    void on_music_symbol_action_toggled();
    void update_music_palette_visibility(bool annotation_mode_on);

    QIcon single_icon_;
    QIcon double_icon_;
    QIcon zoomin_icon_;
    QIcon zoomout_icon_;
    QIcon page_by_1_icon_;
    QIcon page_by_2_icon_;

    QTimer* timer_ = nullptr;
    FullscreenExitButton* exit_button_ = nullptr;

    bool tabs_visible_ = true; // we can show/hide the tabs with T key

    ConfigFile& config_;

    FastFileSearchDialog* fast_search_dialog_ = nullptr;

    // Lazily constructed metronome dialog from PolyMetronomeLib. Created on
    // first show, kept alive across hide/show. Set back to nullptr by the
    // QObject::destroyed connection if Qt ever tears it down.
    PolyMetronomeDialog* metronome_dialog_ = nullptr;

    // Mouse hiding related members
    QTimer* mouse_hide_timer_ = nullptr;
    bool cursor_hidden_ = false;

    bool restoring_documents_ = false;
    // Set while the main window closes. Detached windows are closed then, and
    // their destruction must not rewrite the saved document list.
    bool quitting_ = false;

    FileViewer* log_viewer_ = nullptr;

    bool was_suspended_ = false;
};
