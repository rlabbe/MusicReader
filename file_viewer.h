#pragma once
#include <QtWidgets>
#include <string>

class FileViewer : public QMainWindow {
    Q_OBJECT
public:
    explicit FileViewer(const std::string& filename,
                        QWidget* parent = nullptr,
                        const QString& initial_search = QString());

protected:
    void showEvent(QShowEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private slots:
    void load_file();
    void clear_file();
    void show_search_dialog();
    void search_next();
    void search_previous();
    void select_current_line();

private:
    std::string filename_;
    QTextEdit* text_edit_;
    QString search_text_;
    bool initial_search_done_ = false;
};
