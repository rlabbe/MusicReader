#pragma once

#include <QtWidgets>
#include <filesystem>

class MusicReader;

// Dialog to create a book from musescore files
//
// The user picks an .mrb file, which names the documents and the output PDF.
// Create exports every score with MuseScore, merges them, and writes the
// outline and the book's .mrd file. Both checkboxes are stored in ConfigFile, so
// the next open of the dialog starts with the same choices.
class CreateBookDialog : public QDialog {
    Q_OBJECT

public:
    explicit CreateBookDialog(MusicReader* parent);

protected:
    void reject() override;

private slots:

    // Opens the book file browser in the folder of the file in the path edit,
    // or in the music directory when the edit is empty.
    void on_browse();
    void on_create();

private:
    void setup_ui();
    void set_busy(bool busy);
    void report_failure(const QString& message);

    MusicReader* main_window_;
    QLineEdit* mrb_edit_ = nullptr;
    QPushButton* browse_button_ = nullptr;
    QCheckBox* overwrite_checkbox_ = nullptr;
    QCheckBox* open_after_checkbox_ = nullptr;
    QCheckBox* save_exports_checkbox_ = nullptr;
    QLabel* status_label_ = nullptr;
    QPushButton* create_button_ = nullptr;
    QPushButton* cancel_button_ = nullptr;

    // Set when the user declines to replace the files the build would overwrite.
    bool overwrite_declined_ = false;

    // True while build_book runs, so reject can ignore Escape.
    bool building_ = false;

    // The book file of the last Create, filled into the path edit when the dialog opens. Kept while the app runs.
    static inline std::filesystem::path last_file_;
};
