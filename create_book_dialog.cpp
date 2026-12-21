#include "create_book_dialog.h"

#include <algorithm>
#include <memory>

#include "book.h"
#include "config_file.h"
#include "logger.h"
#include "music_reader.h"
#include "qt_utils.h"
#include "utils.h"

CreateBookDialog::CreateBookDialog(MusicReader* parent)
    : QDialog(parent)
    , main_window_(parent)
{
    TRACE_FUNCTION;

    setWindowTitle("Create Book");
    setModal(true);
    setup_ui();
}

void CreateBookDialog::setup_ui()
{
    TRACE_FUNCTION;

    const ConfigFile& config = main_window_->config();

    mrb_edit_ = new QLineEdit(this);
    mrb_edit_->setPlaceholderText("Path to a book .mrb file");

    browse_button_ = new QPushButton("&Browse...", this);

    auto* file_row = new QHBoxLayout;
    file_row->addWidget(new QLabel("Book file:", this));
    file_row->addWidget(mrb_edit_, 1);
    file_row->addWidget(browse_button_);

    overwrite_checkbox_ = new QCheckBox("Overwrite without asking", this);
    overwrite_checkbox_->setChecked(config.musescore_export_overwrite());

    open_after_checkbox_ = new QCheckBox("Open after converting", this);
    open_after_checkbox_->setChecked(config.musescore_export_open_after());

    save_exports_checkbox_ = new QCheckBox("Save individual PDFs", this);
    save_exports_checkbox_->setChecked(config.book_save_exports());
    save_exports_checkbox_->setToolTip("Keep each converted document as its own PDF in the output directory");

    status_label_ = new QLabel(this);
    status_label_->setWordWrap(true);

    auto* buttons = new QDialogButtonBox(this);
    create_button_ = buttons->addButton("&Create", QDialogButtonBox::AcceptRole);
    cancel_button_ = buttons->addButton(QDialogButtonBox::Cancel);
    create_button_->setEnabled(false);

    create_button_->setDefault(true);
    browse_button_->setAutoDefault(false);
    cancel_button_->setAutoDefault(false);

    auto* layout = new QVBoxLayout(this);
    layout->addLayout(file_row);
    layout->addWidget(overwrite_checkbox_);
    layout->addWidget(open_after_checkbox_);
    layout->addWidget(save_exports_checkbox_);
    layout->addWidget(status_label_);
    layout->addWidget(buttons);

    connect(browse_button_, &QPushButton::clicked, this, &CreateBookDialog::on_browse);
    connect(create_button_, &QPushButton::clicked, this, &CreateBookDialog::on_create);
    connect(cancel_button_, &QPushButton::clicked, this, &CreateBookDialog::reject);
    connect(mrb_edit_, &QLineEdit::textChanged, this, [this]() {
        create_button_->setEnabled(!building_ && !mrb_edit_->text().isEmpty());
    });

    // Saved as the user toggles them, so the choice survives a cancel.
    connect(overwrite_checkbox_, &QCheckBox::toggled, this, [this](bool checked) {
        main_window_->config().set_musescore_export_overwrite(checked);
    });
    connect(open_after_checkbox_, &QCheckBox::toggled, this, [this](bool checked) {
        main_window_->config().set_musescore_export_open_after(checked);
    });
    connect(save_exports_checkbox_, &QCheckBox::toggled, this, [this](bool checked) {
        main_window_->config().set_book_save_exports(checked);
    });

    resize(600, 180);
}

void CreateBookDialog::reject()
{
    if (building_)
        return;

    QDialog::reject();
}

void CreateBookDialog::on_browse()
{
    TRACE_FUNCTION;

    // Remember where we browsed last time so the user does not
    // have to traverse the file system again.
    static std::filesystem::path last_directory;

    std::filesystem::path start_directory = last_directory;
    if (start_directory.empty())
        start_directory = main_window_->config().music_directory();
    if (start_directory.empty())
        start_directory = std::filesystem::path(QDir::homePath().toStdU16String());

    QString filename =
        QFileDialog::getOpenFileName(this, "Select a Book File", to_qstring(start_directory), "Book Files (*.mrb)");

    if (!filename.isEmpty()) {
        mrb_edit_->setText(filename);
        last_directory = std::filesystem::path(filename.toStdU16String()).parent_path();
        create_button_->setFocus();
    }
}

void CreateBookDialog::on_create()
{
    TRACE_FUNCTION;

    std::filesystem::path mrb_path(mrb_edit_->text().toStdU16String());
    if (!std::filesystem::exists(mrb_path)) {
        report_failure("File not found:\n" + mrb_edit_->text());
        return;
    }

    MRBSpecification mrb;
    std::string error;
    if (!read_mrb(mrb_path, mrb, error)) {
        report_failure(QString::fromStdString(error));
        return;
    }

    // A book made only of PDFs needs no MuseScore. The path is checked here
    // rather than at startup, so a program on a drive that is offline right now
    // is not mistaken for an uninstalled one.
    std::filesystem::path musescore = main_window_->config().musescore_path();
    bool converts = std::ranges::any_of(mrb.entries, &BookEntry::convert_to_pdf);
    if (converts && (musescore.empty() || !std::filesystem::exists(musescore))) {
        report_failure("MuseScore program not found. Set its path in File, Settings.");
        return;
    }

    bool overwrite = overwrite_checkbox_->isChecked();
    BookConfirmFn confirm = [this, overwrite](const std::vector<std::filesystem::path>& existing_files) {
        if (overwrite)
            return true;

        size_t maximum_shown = 12;

        std::string text = "These files already exist and will be replaced:\n\n";
        size_t shown = 0;
        for (const auto& path : existing_files) {
            if (shown == maximum_shown) {
                text += "... and " + std::to_string(existing_files.size() - shown) + " more\n";
                break;
            }
            text += path_to_utf8(path) + "\n";
            ++shown;
        }
        text += "\nContinue?";

        if (main_window_->display_query(text))
            return true;

        overwrite_declined_ = true;
        return false;
    };

    // Created on the first progress report, so it cannot appear over the
    // overwrite confirmation.
    std::unique_ptr<QProgressDialog> progress;

    BookProgressFn report = [this, &progress](int current, int total, const std::string& status) {
        if (!progress) {
            progress = std::make_unique<QProgressDialog>("Building the book...", QString(), 0, total, this);
            progress->setWindowTitle("Create Book");
            progress->setWindowModality(Qt::WindowModal);
            progress->setMinimumDuration(0);
            progress->setAutoClose(false);
            progress->setAutoReset(false);
            progress->show();
        }

        progress->setLabelText(QString::fromStdString(status));
        progress->setMaximum(total);
        progress->setValue(current);
    };

    set_busy(true);
    status_label_->setText("Building...");
    std::vector<std::filesystem::path> saved_exports;
    bool save_exports = save_exports_checkbox_->isChecked();
    bool built = build_book(mrb, musescore, save_exports, confirm, report, saved_exports, error);
    set_busy(false);
    if (progress)
        progress->close();

    if (!built) {
        status_label_->clear();
        if (!overwrite_declined_)
            report_failure(QString::fromStdString(error));
        return;
    }

    status_label_->clear();
    logger::info("Created book {}", path_to_utf8(mrb.book_path));

    // Open tabs of the replaced files are reloaded to show the new files.
    for (const std::filesystem::path& path : saved_exports)
        main_window_->reload_open_pdf(path);
    main_window_->reload_open_pdf(mrb.book_path);

    // Opens the book, or brings its tab to the front when it is open.
    if (open_after_checkbox_->isChecked())
        main_window_->open_pdf_in_tab(mrb.book_path);

    accept();
}

void CreateBookDialog::set_busy(bool busy)
{
    building_ = busy;

    mrb_edit_->setEnabled(!busy);
    browse_button_->setEnabled(!busy);
    overwrite_checkbox_->setEnabled(!busy);
    open_after_checkbox_->setEnabled(!busy);
    save_exports_checkbox_->setEnabled(!busy);
    cancel_button_->setEnabled(!busy);
    create_button_->setEnabled(!busy && !mrb_edit_->text().isEmpty());

    if (busy) {
        setCursor(Qt::BusyCursor);
    } else {
        unsetCursor();
    }
}

void CreateBookDialog::report_failure(const QString& message)
{
    logger::error(message.toStdString());
    main_window_->display_error_message(message.toStdString());
}
