#pragma once

#include <QtWidgets>

class StatusBar : public QStatusBar {
    Q_OBJECT

public:
    explicit StatusBar(QWidget* parent = nullptr)
        : QStatusBar(parent)
    {
        auto make_label = []() {
            QLabel* label = new QLabel("");
            label->setFrameStyle(QFrame::Panel | QFrame::Sunken);
            return label;
        };

        read_only_ = make_label();
        read_only_->setText("Read only");
        addPermanentWidget(read_only_);
        read_only_->hide();

        memory_usage_ = make_label();
        addPermanentWidget(memory_usage_);
    }


    void set_memory_usage(const std::string& msg) { memory_usage_->setText(QString::fromStdString(msg)); }
    // Hidden rather than emptied, so no empty framed box is left in the bar.
    void set_read_only(bool read_only) { read_only_->setVisible(read_only); }

private:
    QLabel* read_only_ = nullptr;
    QLabel* memory_usage_ = nullptr;
};
