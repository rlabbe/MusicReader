#pragma once


#include <QtWidgets>


class BookmarkTitleBar : public QWidget {
    Q_OBJECT

public:
    explicit BookmarkTitleBar(QWidget* parent = nullptr)
        : QWidget(parent)
    {

        auto* layout = new QHBoxLayout(this);
        layout->setContentsMargins(5, 2, 5, 2);
        layout->setSpacing(5);

        // Add a label for "Bookmarks"
        title_label_ = new QLabel("Bookmarks", this);
        title_label_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        layout->addWidget(title_label_, 1);

        // Add a close button
        close_button_ = new QPushButton("X", this);
        close_button_->setFixedSize(20, 20);
        close_button_->setToolTip("Close bookmarks");
        connect(close_button_, &QPushButton::clicked, this, &BookmarkTitleBar::close_clicked);
        layout->addWidget(close_button_, 0);

        setLayout(layout);
    }

signals:

    // Sent when the user clicks the X button. The main window hides the panel, so the View menu's check mark follows.
    void close_clicked();

private:
    QLabel* title_label_;
    QPushButton* close_button_;
};
