#pragma once
#include <QtWidgets>
#include <string>

class FileViewer : public QMainWindow {
    Q_OBJECT
public:
    explicit FileViewer(const std::string& filename,
                        QWidget* parent = nullptr,
                        const QString& initial_search = QString())
        : QMainWindow(parent)
        , filename_(filename)
        , search_text_(initial_search)
    {
        QString q_filename = QString::fromStdString(filename);
        setWindowTitle(q_filename);
        setAttribute(Qt::WA_DeleteOnClose);

        auto* centralWidget = new QWidget(this);
        auto* layout = new QVBoxLayout(centralWidget);

        auto* buttonLayout = new QHBoxLayout();
        auto* refreshButton = new QPushButton("Refresh", this);
        connect(refreshButton, &QPushButton::clicked, this, &FileViewer::loadFile);
        buttonLayout->addWidget(refreshButton);

        auto* clearButton = new QPushButton("Clear", this);
        connect(clearButton, &QPushButton::clicked, this, &FileViewer::clearFile);
        buttonLayout->addWidget(clearButton);

        buttonLayout->addStretch();
        layout->addLayout(buttonLayout);

        text_edit_ = new QTextEdit(this);
        text_edit_->setReadOnly(true);
        layout->addWidget(text_edit_);

        setCentralWidget(centralWidget);
        loadFile();
        resize(800, 600);
    }

protected:
    void showEvent(QShowEvent* event) override
    {
        QMainWindow::showEvent(event);
        if (!initial_search_done_ && !search_text_.isEmpty()) {
            initial_search_done_ = true;
            QTimer::singleShot(0, this, &FileViewer::searchNext);
        }
    }

    void keyPressEvent(QKeyEvent* event) override
    {
        if (event->modifiers() & Qt::ControlModifier && event->key() == Qt::Key_F) {
            showSearchDialog();
            return;
        }
        if (event->key() == Qt::Key_F3) {
            if (event->modifiers() & Qt::ShiftModifier)
                searchPrevious();
            else
                searchNext();
            return;
        }
        QMainWindow::keyPressEvent(event);
    }

private slots:
    void loadFile()
    {
        QString q_filename = QString::fromStdString(filename_);
        QFile file(q_filename);
        if (file.open(QIODevice::ReadOnly | QIODevice::Text)) {
            text_edit_->setPlainText(QString::fromUtf8(file.readAll()));
            text_edit_->moveCursor(QTextCursor::End);
        }
    }

    void clearFile()
    {
        QString q_filename = QString::fromStdString(filename_);
        QFile file(q_filename);
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            file.close();
            text_edit_->clear();
        }
    }

    void showSearchDialog()
    {
        bool ok;
        QString text = QInputDialog::getText(this, "Search", "Find:", QLineEdit::Normal, search_text_, &ok);
        if (ok && !text.isEmpty()) {
            search_text_ = text;
            searchNext();
        }
    }

    void searchNext()
    {
        if (search_text_.isEmpty())
            return;

        bool found = text_edit_->find(search_text_);
        if (!found) {
            QTextCursor cursor = text_edit_->textCursor();
            cursor.movePosition(QTextCursor::Start);
            text_edit_->setTextCursor(cursor);
            found = text_edit_->find(search_text_);
        }
        if (found)
            selectCurrentLine();
    }

    void searchPrevious()
    {
        if (search_text_.isEmpty())
            return;

        bool found = text_edit_->find(search_text_, QTextDocument::FindBackward);
        if (!found) {
            QTextCursor cursor = text_edit_->textCursor();
            cursor.movePosition(QTextCursor::End);
            text_edit_->setTextCursor(cursor);
            found = text_edit_->find(search_text_, QTextDocument::FindBackward);
        }
        if (found)
            selectCurrentLine();
    }

    void selectCurrentLine()
    {
        QTextCursor cursor = text_edit_->textCursor();
        cursor.movePosition(QTextCursor::StartOfBlock);
        cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        text_edit_->setTextCursor(cursor);
        text_edit_->setFocus();
    }

private:
    std::string filename_;
    QTextEdit* text_edit_;
    QString search_text_;
    bool initial_search_done_ = false;
};