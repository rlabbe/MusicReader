#include "tour_dialog.h"
#include "file_utils.h"
#include "logger.h"
#include "qt_utils.h"
#include <fstream>

using namespace std;
namespace fs = std::filesystem;

TourDialog::TourDialog(QWidget* parent)
    : QDialog(parent)
    , image_label_(nullptr)
    , prev_button_(nullptr)
    , next_button_(nullptr)
    , page_label_(nullptr)
    , current_slide_(0)
{
    setWindowTitle("MusicReader Tour");
    setModal(true);
    setFixedSize(800, 650);

    QVBoxLayout* main_layout = new QVBoxLayout(this);

    image_label_ = new QLabel;
    image_label_->setAlignment(Qt::AlignCenter);
    image_label_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    image_label_->setScaledContents(true);
    main_layout->addWidget(image_label_);

    QHBoxLayout* button_layout = new QHBoxLayout;
    prev_button_ = new QPushButton("Previous");
    next_button_ = new QPushButton("Next");
    page_label_ = new QLabel;
    page_label_->setAlignment(Qt::AlignCenter);

    button_layout->addWidget(prev_button_);
    button_layout->addStretch();
    button_layout->addWidget(page_label_);
    button_layout->addStretch();
    button_layout->addWidget(next_button_);

    main_layout->addLayout(button_layout);

    connect(prev_button_, &QPushButton::clicked, this, &TourDialog::prev_slide);
    connect(next_button_, &QPushButton::clicked, this, &TourDialog::next_slide);

    load_tour_data();
    update_display();
    update_buttons();
}

void TourDialog::load_tour_data()
{
    fs::path tour_file = "./documentation/tour.dat";

    if (!file_exists(tour_file)) {
        logger::error("Tour data file not found: {}", path_to_utf8(tour_file));
        return;
    }

    ifstream file(tour_file);
    if (!file.is_open()) {
        logger::error("Failed to open tour data file: {}", path_to_utf8(tour_file));
        return;
    }

    string filename;
    while (getline(file, filename)) {
        if (filename.empty() || filename[0] == '#')
            continue;

        auto image_path = fs::path("./documentation") / path_from_utf8(filename);

        if (!file_exists(image_path)) {
            logger::warning("Tour image not found: {}", path_to_utf8(image_path));
            continue;
        }

        slide_names_.push_back(filename);
    }

    if (slide_names_.empty()) {
        logger::error("No valid tour images found");
        slide_names_.push_back("placeholder");
    }
}


void TourDialog::update_display()
{
    if (current_slide_ >= 0 && current_slide_ < static_cast<int>(slide_names_.size())) {
        auto image_path = fs::path("./documentation") / path_from_utf8(slide_names_[current_slide_]);
        QPixmap pixmap(to_qstring(image_path));
        if (!pixmap.isNull())
            image_label_->setPixmap(pixmap.scaled(image_label_->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));

        page_label_->setText(QString("%1 of %2").arg(current_slide_ + 1).arg(slide_names_.size()));
    }
}


void TourDialog::update_buttons()
{
    prev_button_->setEnabled(current_slide_ > 0);

    if (current_slide_ >= static_cast<int>(slide_names_.size()) - 1) {
        next_button_->setText("Done");
    } else {
        next_button_->setText("Next");
    }
}


void TourDialog::next_slide()
{
    if (current_slide_ >= static_cast<int>(slide_names_.size()) - 1) {
        accept();
        return;
    }

    current_slide_++;
    update_display();
    update_buttons();
}


void TourDialog::prev_slide()
{
    if (current_slide_ > 0) {
        current_slide_--;
        update_display();
        update_buttons();
    }
}
