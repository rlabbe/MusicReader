#include "fast_file_search_dialog.h"
#include "logger.h"
#include "directory_watcher.h"
#include <filesystem>
#include "qt_utils.h"
#include "config_file.h"
#include "document_info.h"
#include "utils.h"
#include <QPainter>
#include <QtConcurrent/QtConcurrent>

#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>

#pragma comment(lib, "shlwapi.lib")

using namespace std;
namespace fs = std::filesystem;

// Column index of the favorite star column in file_table_.
static constexpr int favorite_column = 3;


static u8string to_lower(const u8string& str)
{
    QString qstr = QString::fromUtf8(reinterpret_cast<const char*>(str.c_str()));
    return reinterpret_cast<const char8_t*>(qstr.toLower().toUtf8().constData());
}


static u8string strip_accents(const u8string& text)
{
    QString qtext =
        QString::fromUtf8(reinterpret_cast<const char*>(text.c_str())).normalized(QString::NormalizationForm_D);

    // Remove non-spacing marks (accents)
    QRegularExpression regex("[\\p{Mn}]");
    qtext.remove(regex);

    return reinterpret_cast<const char8_t*>(qtext.toUtf8().constData());
}


static bool human_search(const u8string& search_term, const u8string& search_string)
{
    u8string normalized_search_term = strip_accents(to_lower(search_term));
    u8string normalized_search_string = strip_accents(to_lower(search_string));

    return normalized_search_string.find(normalized_search_term) != u8string::npos;
}


// A star icon in the app's accent yellow. Built once. An icon, unlike
// coloured text, keeps its colour when the table row is selected.
static const QIcon& favorite_star_icon()
{
    static const QIcon icon = [] {
        QPixmap pixmap(20, 20);
        pixmap.fill(Qt::transparent);

        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing, true);
        QFont font = painter.font();
        font.setPixelSize(16);
        painter.setFont(font);
        painter.setPen(QColor(242, 169, 59));
        painter.drawText(pixmap.rect(), Qt::AlignCenter, QString(QChar(0x2605)));
        painter.end();

        QIcon result;
        // Register the same pixmap for every mode so selection never tints it.
        for (QIcon::Mode mode : {QIcon::Normal, QIcon::Selected, QIcon::Active, QIcon::Disabled})
            result.addPixmap(pixmap, mode);
        return result;
    }();
    return icon;
}


SortableTableWidgetItem::SortableTableWidgetItem(qint64 sort_value, const QString& text, bool favorite)
    : QTableWidgetItem(text)
    , favorite_(favorite)
    , has_sort_value_(true)
    , sort_value_(sort_value)
{
}


SortableTableWidgetItem::SortableTableWidgetItem(const QString& text, bool favorite)
    : QTableWidgetItem(text)
    , favorite_(favorite)
{
}


bool SortableTableWidgetItem::operator<(const QTableWidgetItem& other) const
{
    auto* other_item = dynamic_cast<const SortableTableWidgetItem*>(&other);
    if (!other_item)
        return QTableWidgetItem::operator<(other);

    // Favorites stay at the top regardless of the column or sort direction,
    // so flip the comparison when the view is sorted descending.
    if (favorite_ != other_item->favorite_) {
        bool ascending = true;
        if (const QTableWidget* table = tableWidget())
            ascending = table->horizontalHeader()->sortIndicatorOrder() == Qt::AscendingOrder;
        return ascending == favorite_;
    }

    if (has_sort_value_ && other_item->has_sort_value_)
        return sort_value_ < other_item->sort_value_;

    return QTableWidgetItem::operator<(other);
}


FastFileSearchDialog::FastFileSearchDialog(QWidget* parent, const ConfigFile& config, const QRect& size)
    : QDialog(parent)
    , config_(config)
{
    instance_ = this;
    fs::path path = config_.music_directory();

    // A running scan of the old directory is dropped when it finishes, so the new one is scanned below.
    bool path_changed = path != path_;
    if (path_changed) {
        path_ = path;
        files_.clear();
        details_.clear();
        changed_during_scan_.clear();
    }

    if (!file_ending_.isEmpty())
        file_ending_ = file_ending_.toLower();

    selected_items_.clear();
    open_path_.clear(); // Used to browse to a directory

    init_ui(size);

    // The scan started by initialize_data fills the table when it finishes.
    if (path_changed)
        update_files();

    display_files(files_);

    connect(&UpdateSignal::instance(), &UpdateSignal::files_updated, this,
            &FastFileSearchDialog::instance_update_files);
}


void FastFileSearchDialog::init_ui(const QRect& size)
{
    layout_ = new QVBoxLayout(this);

    // Search field and radio buttons layout
    top_layout_ = new QHBoxLayout();
    label_ = new QLabel("search items separated by spaces will match either path or filename (f1 for help):", this);
    layout_->addWidget(label_);

    search_field_ = new QLineEdit(this);
    search_field_->setPlaceholderText("gla ko is enough to match philip glass\\Koyaanisqatsi.pdf");
    connect(search_field_, &QLineEdit::textChanged, this, &FastFileSearchDialog::on_search);
    top_layout_->addWidget(search_field_);


    auto update_button = new QPushButton();
    update_button->setIcon(style()->standardIcon(QStyle::SP_BrowserReload));
    update_button->setToolTip("refresh all files");
    update_button->setFocusPolicy(Qt::NoFocus);
    connect(update_button, &QPushButton::clicked, this, &FastFileSearchDialog::update_files);
    top_layout_->addWidget(update_button);


    auto browse_button = new QPushButton("...", this);
    size_button(browse_button);
    browse_button->setToolTip("select music directory");
    browse_button->setFocusPolicy(Qt::NoFocus);
    connect(browse_button, &QPushButton::clicked, this, &FastFileSearchDialog::on_select_directory);
    top_layout_->addWidget(browse_button);


    auto open_button = new QPushButton("Open Dialog...", this);
    size_button(open_button);
    open_button->setToolTip("use Windows open file dialog...");
    open_button->setFocusPolicy(Qt::NoFocus);
    connect(open_button, &QPushButton::clicked, this, &FastFileSearchDialog::on_open_file_dialog);
    top_layout_->addWidget(open_button);

    layout_->addLayout(top_layout_);

    // widget for displaying files
    file_table_ = new QTableWidget(0, 4, this);
    file_table_->setHorizontalHeaderLabels({"Name", "Date Modified", "Size", ""});
    file_table_->setSelectionBehavior(QTableWidget::SelectRows);
    file_table_->setSortingEnabled(true);
    file_table_->setShowGrid(false);
    file_table_->sortByColumn(0, Qt::AscendingOrder);
    connect(file_table_, &QTableWidget::itemDoubleClicked, this, &FastFileSearchDialog::on_item_double_click);
    connect(file_table_, &QTableWidget::cellClicked, this, &FastFileSearchDialog::on_favorite_clicked);
    layout_->addWidget(file_table_);

    // Add context menu to file table
    file_table_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(file_table_, &QWidget::customContextMenuRequested, this, &FastFileSearchDialog::show_context_menu);

    QHeaderView* h_header = file_table_->horizontalHeader();
    QHeaderView* v_header = file_table_->verticalHeader();

    h_header->setSectionResizeMode(0, QHeaderView::Stretch);
    h_header->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    h_header->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    h_header->setSectionResizeMode(favorite_column, QHeaderView::ResizeToContents);

    v_header->setVisible(false);
    v_header->setSectionResizeMode(QHeaderView::ResizeToContents);

    setWindowModality(Qt::ApplicationModal);
    set_title();

    try {
        if (size.x() >= 0 && size.y() >= 0) {
            setGeometry(size);
            positioned_ = true;
        }
    } catch (...) {
        logger::warning("FastSearchDialog size not set in config file, using default size");
        resize(600, 600);
    }

    // don't display until app asks us to
    ensure_window_is_visible(this, true);
}


void FastFileSearchDialog::initialize_data(const fs::path& directory)
{
    // this must be called before the class is created. It sets up the directory
    // watcher to monitor the directory for changes, and reads the files in the
    // directory, if any.
    if (watcher_) {
        logger::error("FastFileSearchDialog::initialize_data called more than once");
        return;
    }

    path_ = directory;
    watcher_ = new DirectoryWatcher(file_ending_);
    connect(watcher_, &DirectoryWatcher::file_changed, &FastFileSearchDialog::class_file_changed);

    if (!directory.empty())
        watcher_->start(to_qstring(path_));

    scan_async(path_);
}


void FastFileSearchDialog::scan_async(const fs::path& directory)
{
    ++scans_running_;
    if (instance_)
        instance_->set_title();

    // The scan runs on a worker thread and its result is stored on the UI thread, so only the UI thread touches
    // files_ and details_.
    using ScanResult = pair<QStringList, QHash<QString, FileDetails>>;
    (void)QtConcurrent::run([directory, ending = file_ending_] {
        QString extension = ending;
        ScanResult result;
        result.first = find_files(directory, extension);
        for (const auto& file : result.first)
            result.second.insert(file, read_details(file));
        return result;
    }).then(&UpdateSignal::instance(), [directory](const ScanResult& result) {
        --scans_running_;

        // The result of a directory that is no longer the search directory is dropped.
        bool current = directory == path_;
        if (current) {
            files_ = result.first;
            details_ = result.second;

            // The scan may have read a changed directory before the change, so the result would undo the
            // watcher's update of files_. Those directories are read again.
            if (scans_running_ == 0 && !changed_during_scan_.isEmpty())
                class_file_changed(exchange(changed_during_scan_, {}));
        }
        if (!instance_)
            return; // the constructor fills the table from files_

        instance_->set_title();

        // The table is filled even while the dialog is hidden, so the first open does not have to build it.
        if (current)
            instance_->fill_table();
    });
}


void FastFileSearchDialog::show_dialog()
{
    if (!positioned_) {
        resize(800, 400);
        if (parentWidget()) {
            QRect parent_rect = parentWidget()->geometry();
            move(parent_rect.center() - rect().center());
        }
        positioned_ = true;
    }

    file_table_->clearSelection();

    // Clearing a search term displays every file, so the table is rebuilt only when there was none.
    bool searching = search_term_entered();
    search_field_->clear();
    if (table_stale_ && !searching)
        display_files(files_, true);
    table_stale_ = false;

    search_field_->setFocus();

    show();

    if (config_.music_directory().empty())
        on_select_directory();
    exec();
}


void FastFileSearchDialog::on_search()
{
    QString search_text = search_field_->text().trimmed();
    if (search_text.isEmpty()) {
        display_files(files_);
        return;
    }

    QStringList search_terms = search_text.split(' ', Qt::SkipEmptyParts);

    QStringList filtered_files;
    for (const auto& file : files_) {
        bool match = all_of(search_terms.begin(), search_terms.end(), [&](const QString& term) {
            u8string term_u8 = reinterpret_cast<const char8_t*>(term.toUtf8().constData());
            u8string file_u8 = reinterpret_cast<const char8_t*>(file.toUtf8().constData());
            return human_search(term_u8, file_u8);
        });

        if (match)
            filtered_files.append(file);
    }

    display_files(filtered_files);
}


void FastFileSearchDialog::display_files(const QStringList& file_paths, bool resize)
{
    file_table_->setSortingEnabled(false);
    file_table_->setRowCount(0);

    auto base_dir = to_qstring(path_);

    for (int i = 0; i < file_paths.size(); ++i) {
        // A file found since the last worker read has no details yet, so they are read here.
        auto it = details_.constFind(file_paths[i]);
        if (it == details_.cend())
            it = details_.insert(file_paths[i], read_details(file_paths[i]));
        const FileDetails& details = *it;

        QString relative_path = QDir(base_dir).relativeFilePath(file_paths[i]); // Strip directory
        QString date_text = QLocale().toString(details.modified, QLocale::ShortFormat);
        QString size_text = QString::fromStdString(format_byte_size(details.size));
        bool favorite = details.favorite;

        // Name sorts by text, date/size by their numeric value. Every item
        // also carries the favorite flag so favorites sort to the top.
        auto* path_item = new SortableTableWidgetItem(relative_path, favorite);
        auto* date_item = new SortableTableWidgetItem(details.modified.toSecsSinceEpoch(), date_text, favorite);
        auto* size_item = new SortableTableWidgetItem(details.size, size_text, favorite);

        // Favorite star: a yellow star icon for favorites, an empty cell
        // otherwise. An icon keeps its colour even when the row is selected.
        auto* favorite_item = new SortableTableWidgetItem(QString(), favorite);
        if (favorite)
            favorite_item->setIcon(favorite_star_icon());

        path_item->setFlags(path_item->flags() ^ Qt::ItemIsEditable);
        date_item->setFlags(date_item->flags() ^ Qt::ItemIsEditable);
        size_item->setFlags(size_item->flags() ^ Qt::ItemIsEditable);
        favorite_item->setFlags(favorite_item->flags() ^ Qt::ItemIsEditable);

        int row_position = file_table_->rowCount();
        file_table_->insertRow(row_position);
        file_table_->setItem(row_position, 0, path_item);
        file_table_->setItem(row_position, 1, date_item);
        file_table_->setItem(row_position, 2, size_item);
        file_table_->setItem(row_position, favorite_column, favorite_item);
    }

    file_table_->setSortingEnabled(true);

    // Only resize columns 1 and 2 (date and size), never column 0 (name)
    // This preserves the stretch behavior for column 0
    if (resize) {
        file_table_->resizeColumnToContents(1);
        file_table_->resizeColumnToContents(2);
    }

    // Select the only file so the user can just press return to open it.
    if (file_paths.size() == 1) {
        file_table_->selectAll();
        return;
    }

    // If exactly one favorite is shown, preselect it so return opens it.
    int favorite_row = -1;
    int favorite_count = 0;
    for (int row = 0; row < file_table_->rowCount(); ++row) {
        auto* item = dynamic_cast<SortableTableWidgetItem*>(file_table_->item(row, 0));
        if (item && item->is_favorite()) {
            ++favorite_count;
            favorite_row = row;
        }
    }
    if (favorite_count == 1)
        file_table_->selectRow(favorite_row);
}


void FastFileSearchDialog::class_file_changed(const QStringList& directories)
{
    if (scans_running_ > 0)
        changed_during_scan_.append(directories);

    // The scan of a directory includes its subdirectories, so it finds the files of a subdirectory that was added
    // or renamed, and drops those of one that was deleted.
    QStringList found_files;
    for (const auto& directory : directories) {
        QString prefix = directory + '/';
        bool inside_other = any_of(directories.begin(), directories.end(), [&](const QString& other) {
            return other != directory && prefix.startsWith(other + '/');
        });
        if (inside_other)
            continue;

        files_.removeIf([&](const QString& file) {
            if (!file.startsWith(prefix))
                return false;
            details_.remove(file);
            return true;
        });
        found_files.append(find_files(path_from_qstring(directory), file_ending_));
    }
    files_.append(found_files);

    // A change to a .mrd file also calls this, so the favorites of every file in the changed directories are read
    // again.
    read_details_async(found_files);
}


FastFileSearchDialog::FileDetails FastFileSearchDialog::read_details(const QString& file)
{
    QFileInfo file_info(file);
    return {file_info.lastModified(), file_info.size(), document_info::is_favorite(path_from_qstring(file))};
}


void FastFileSearchDialog::read_details_async(const QStringList& files)
{
    // One thread, so the results are stored in the order the reads were started.
    static QThreadPool pool;
    [[maybe_unused]] static bool one_thread = (pool.setMaxThreadCount(1), true);

    (void)QtConcurrent::run(&pool, [files] {
        QHash<QString, FileDetails> details;
        for (const auto& file : files)
            details.insert(file, read_details(file));
        return details;
    }).then(&UpdateSignal::instance(), [](const QHash<QString, FileDetails>& details) {
        details_.insert(details);
        emit UpdateSignal::instance().files_updated();
    });
}


void FastFileSearchDialog::instance_update_files()
{
    set_title();

    // A hidden dialog rebuilds its table when it is next shown.
    if (!isVisible()) {
        table_stale_ = true;
        return;
    }

    fill_table();
}


void FastFileSearchDialog::fill_table()
{
    table_stale_ = false;
    if (search_term_entered())
        on_search();
    else
        display_files(files_, true);
}


bool FastFileSearchDialog::search_term_entered() const
{
    return search_field_->text().trimmed().isEmpty() == false;
}


void FastFileSearchDialog::update_files()
{
    // The table keeps the current files until the scan finishes and fills it.
    scan_async(path_);
}


void FastFileSearchDialog::on_select_directory()
{
    auto new_search_path = QFileDialog::getExistingDirectory(this, "Select Sheet Music Directory", to_qstring(path_));
    if (!new_search_path.isEmpty())
        directory_changed(path_from_qstring(new_search_path), this);
}


void FastFileSearchDialog::on_open_file_dialog()
{
    selected_items_.clear();
    selected_items_ = QFileDialog::getOpenFileNames(this, "Open Files", to_qstring(path_), "PDF Files (*.pdf)");
    accept();
}


void FastFileSearchDialog::accept()
{
    hide();
}


void FastFileSearchDialog::size_button(QPushButton* button)
{
    button->setFixedWidth(button->fontMetrics().boundingRect(button->text()).width() + 10);
}


void FastFileSearchDialog::show_context_menu(const QPoint& pos)
{
    QMenu menu(this);
    QAction* browse_action = menu.addAction("Browse to Directory...");
    connect(browse_action, &QAction::triggered, this, &FastFileSearchDialog::browse_to_directory);
    menu.exec(file_table_->mapToGlobal(pos));
}


void FastFileSearchDialog::browse_to_directory()
{
    QList<QTableWidgetItem*> selected_items = file_table_->selectedItems();
    if (!selected_items.isEmpty()) {
        auto file_path = to_qstring(path_ / path_from_qstring(selected_items[0]->text()));
        QString directory_path = QFileInfo(file_path).absolutePath();
        on_open_file_dialog();
    }
}


void FastFileSearchDialog::on_item_double_click(QTableWidgetItem* item)
{
    // The clicked cell may be in any column; always open the row's file name.
    QTableWidgetItem* name_item = file_table_->item(item->row(), 0);
    if (!name_item)
        return;
    selected_items_.clear();
    selected_items_.append(to_qstring(path_ / path_from_qstring(name_item->text())));
    accept();
}


void FastFileSearchDialog::on_favorite_clicked(int row, int column)
{
    if (column != favorite_column)
        return;

    QTableWidgetItem* name_item = file_table_->item(row, 0);
    if (!name_item)
        return;

    auto file = path_ / path_from_qstring(name_item->text());
    bool favorite = !document_info::is_favorite(file);
    document_info::set_favorite(file, favorite);

    // The rebuild reads the favorite flag from details_. The key is the path as find_files gives it.
    if (auto it = details_.find(QDir(to_qstring(path_)).filePath(name_item->text())); it != details_.end())
        it->favorite = favorite;

    // Rebuild so the toggled row moves into or out of the favorites group
    // and the single favorite auto selection is reapplied.
    on_search();
}


void FastFileSearchDialog::show_help()
{
    QDesktopServices::openUrl(QUrl(":/MusicReader/help/fast_search_help.html"));
}


pair<vector<fs::path>, fs::path> FastFileSearchDialog::selected_files() const
{
    vector<fs::path> selected_paths;
    fs::path base_path = path_;

    for (const QModelIndex& index : file_table_->selectionModel()->selectedRows()) {
        auto* item = file_table_->item(index.row(), 0); // Get file name from first column
        if (item) {
            auto full_path = base_path / path_from_qstring(item->text());
            selected_paths.push_back(full_path.lexically_normal()); // Normalize the path
        }
    }

    return {selected_paths, base_path};
}


void FastFileSearchDialog::delete_selected_files()
{
    if (!config_.allow_file_delete())
        return;

    auto [selected_paths, base_path] = selected_files();
    if (selected_paths.empty())
        return;

    QString message =
        QString("Delete %1 file%2?").arg(selected_paths.size()).arg(selected_paths.size() == 1 ? "" : "s");
    if (QMessageBox::question(this, "Confirm Delete", message, QMessageBox::Yes | QMessageBox::No, QMessageBox::No) !=
        QMessageBox::Yes)
        return;

    QStringList failed_files;
    recently_deleted_.clear();

    for (const auto& file_path : selected_paths) {
        auto qfile_path = to_qstring(file_path);
        if (QFile::moveToTrash(qfile_path))
            recently_deleted_.push_back(file_path);
        else
            failed_files.append(qfile_path);
    }

    if (!failed_files.isEmpty()) {
        QString error_msg = QString("Failed to delete %1 file%2:\n%3")
                                .arg(failed_files.size())
                                .arg(failed_files.size() == 1 ? "" : "s")
                                .arg(failed_files.join("\n"));
        QMessageBox::warning(this, "Delete Failed", error_msg);
    }
}


void FastFileSearchDialog::restore_deleted_files()
{
    if (recently_deleted_.empty())
        return;

    HRESULT hr = CoInitialize(NULL);
    if (FAILED(hr)) {
        logger::error("Failed to initialize COM");
        return;
    }

    IShellFolder2* recycle_bin_folder = nullptr;
    hr = SHGetDesktopFolder((IShellFolder**)&recycle_bin_folder);
    if (FAILED(hr)) {
        logger::error("Failed to get desktop folder");
        return;
    }

    LPITEMIDLIST recycle_bin_id_list = nullptr;
    hr = SHGetSpecialFolderLocation(NULL, CSIDL_BITBUCKET, &recycle_bin_id_list);
    if (FAILED(hr)) {
        logger::error("Failed to find recycle bin");
        recycle_bin_folder->Release();
        CoUninitialize();
        return;
    }

    IShellFolder* shell_folder = nullptr;
    hr = recycle_bin_folder->BindToObject(recycle_bin_id_list, NULL, IID_IShellFolder, (void**)&shell_folder);
    CoTaskMemFree(recycle_bin_id_list);
    recycle_bin_folder->Release();

    if (FAILED(hr)) {
        logger::error("Failed to bind to recycle bin folder.");
        CoUninitialize();
        return;
    }

    IEnumIDList* id_list = nullptr;
    hr = shell_folder->EnumObjects(NULL, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, &id_list);
    if (hr != S_OK) {
        logger::error("Failed to enumerate recycle bin items.");
        shell_folder->Release();
        CoUninitialize();
        return;
    }

    vector<LPITEMIDLIST> items_to_restore;
    LPITEMIDLIST item_id_list = nullptr;
    int items_found = 0;

    while (id_list->Next(1, &item_id_list, NULL) == S_OK) {
        items_found++;

        // Get original path from recycle bin metadata
        STRRET strret;
        if (SUCCEEDED(shell_folder->GetDisplayNameOf(item_id_list, SHGDN_FORPARSING | SHGDN_INFOLDER, &strret))) {
            LPWSTR original_path_buffer = nullptr;
            if (SUCCEEDED(StrRetToStrW(&strret, item_id_list, &original_path_buffer))) {
                wstring original_path(original_path_buffer);
                CoTaskMemFree(original_path_buffer);

                for (const auto& deleted_path : recently_deleted_) {
                    wstring deleted_path_string = deleted_path.wstring();
                    if (original_path == deleted_path_string ||
                        original_path.find(deleted_path_string) != wstring::npos) {
                        items_to_restore.push_back(item_id_list);
                        item_id_list = nullptr;
                        break;
                    }
                }
            }
        }

        // If that didn't work, try the display name
        if (item_id_list) {
            if (SUCCEEDED(shell_folder->GetDisplayNameOf(item_id_list, SHGDN_NORMAL, &strret))) {
                LPWSTR display_name_buffer = nullptr;
                if (SUCCEEDED(StrRetToStrW(&strret, item_id_list, &display_name_buffer))) {
                    wstring display_name(display_name_buffer);
                    CoTaskMemFree(display_name_buffer);

                    for (const auto& deleted_path : recently_deleted_) {
                        if (display_name.find(deleted_path.filename().wstring()) != wstring::npos) {
                            items_to_restore.push_back(item_id_list);
                            item_id_list = nullptr;
                            break;
                        }
                    }
                }
            }
        }

        if (item_id_list) {
            CoTaskMemFree(item_id_list);
            item_id_list = nullptr;
        }
    }

    QString msg = QString("Found %1 items in recycle bin, %2 to restore").arg(items_found).arg(items_to_restore.size());

    if (items_to_restore.empty()) {
        QMessageBox::information(this, "Restore", msg + ". No matching files found in recycle bin.");
    } else {
        IContextMenu* context_menu = nullptr;
        hr = shell_folder->GetUIObjectOf(NULL, static_cast<UINT>(items_to_restore.size()),
                                         (LPCITEMIDLIST*)items_to_restore.data(), IID_IContextMenu, NULL,
                                         (void**)&context_menu);
        if (SUCCEEDED(hr)) {
            HMENU hmenu = CreatePopupMenu();
            if (hmenu) {
                hr = context_menu->QueryContextMenu(hmenu, 0, 1, 0x7FFF, CMF_NORMAL);
                if (SUCCEEDED(hr)) {
                    CMINVOKECOMMANDINFO info = {};
                    info.cbSize = sizeof(info);
                    info.lpVerb = "undelete";
                    hr = context_menu->InvokeCommand(&info);
                    if (!SUCCEEDED(hr)) {

                        logger::error("InvokeCommand failed with error: {:x}", hr);
                        QMessageBox::warning(this, "Error", "Restore failed. Go to recycle bin and restore manually");
                    }

                } else {
                    logger::error("QueryContextMenu failed with error: {:x}", hr);
                    QMessageBox::warning(this, "Error", "Restore failed. Go to recycle bin and restore manually");
                }
                DestroyMenu(hmenu);
            }
            context_menu->Release();
        } else {
            logger::error("GetUIObjectOf failed with error: {:x}", hr);
            QMessageBox::warning(this, "Error", "Restore failed. Go to recycle bin and restore manually");
        }
    }

    for (auto pidl : items_to_restore) {
        CoTaskMemFree(pidl);
    }
    id_list->Release();
    shell_folder->Release();
    CoUninitialize();
    recently_deleted_.clear();
}


void FastFileSearchDialog::reject()
{
    // handle esc or whatever; clear the selection (if any) so the app
    // doesn't try to open the file, and of course hide the dialog.
    file_table_->clearSelection();
    hide();
}


void FastFileSearchDialog::closeEvent(QCloseEvent* event)
{
    file_table_->clearSelection();
    hide();
    event->ignore();
}


void FastFileSearchDialog::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        if (file_table_->selectionModel()->hasSelection())
            accept();
        event->accept();
    } else if (event->key() == Qt::Key_Escape) {
        reject();
        event->accept();
    } else if (event->key() == Qt::Key_F1) {
        show_help();
        event->accept();
    } else if (event->key() == Qt::Key_Delete) {
        delete_selected_files();
        event->accept();
    } else if (event->modifiers() == Qt::ControlModifier && event->key() == Qt::Key_Z) {
        restore_deleted_files();
        event->accept();
    } else {
        QDialog::keyPressEvent(event);
    }
}


bool FastFileSearchDialog::eventFilter(QObject* object, QEvent* event)
{
    if (event->type() == QEvent::EnterWhatsThisMode) {
        show_help();
        return true;
    }
    return QDialog::eventFilter(object, event);
}


QStringList FastFileSearchDialog::find_files(const fs::path& path, QString& file_ending)
{
    if (path.empty())
        return {};

    QStringList file_paths;
    QDirIterator it(to_qstring(path), QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        QString file_path = it.next();
        if (file_ending.isEmpty() ||
            file_path.endsWith((file_ending.startsWith('.') ? file_ending : "." + file_ending), Qt::CaseInsensitive))
            file_paths.append(file_path);
    }
    return file_paths;
}

void FastFileSearchDialog::directory_changed(const fs::path& new_search_path, FastFileSearchDialog* self)
{
    if (new_search_path.empty())
        return;

    // The old directory's files are removed at once, so they are not shown under the new directory's name while
    // the scan runs.
    path_ = new_search_path;
    files_.clear();
    details_.clear();
    changed_during_scan_.clear();

    if (watcher_)
        watcher_->start(to_qstring(path_));

    if (self) {
        self->display_files(files_);
        self->update_files();
    }
}


void FastFileSearchDialog::set_title()
{
    QString title =
        path_.empty() ? QString("Fast File Search") : QString("Fast File Search: %1").arg(to_qstring(path_));
    if (scans_running_ > 0)
        title += " (scanning...)";
    setWindowTitle(title);
}