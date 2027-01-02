#pragma once

#include <QtWidgets>

// A tab widget that draws the clef image in its center while it has no tabs.
class ClefTabWidget : public QTabWidget {
public:
    explicit ClefTabWidget(QWidget* parent = nullptr)
        : QTabWidget(parent)
        , clef_(":/MusicReader/images/gclef.png")
    {
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        QTabWidget::paintEvent(event);
        if (count() > 0)
            return;

        QPainter painter(this);
        QRect target = clef_.rect();
        target.moveCenter(rect().center());
        painter.drawPixmap(target, clef_);
    }

    void tabInserted(int index) override
    {
        QTabWidget::tabInserted(index);
        update();
    }

    void tabRemoved(int index) override
    {
        QTabWidget::tabRemoved(index);
        update();
    }

private:
    QPixmap clef_;
};
