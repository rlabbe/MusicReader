#pragma once

#include <QtWidgets>

#include "clef_tab_widget.h"
#include "detachable_tab_bar.h"

class HorizontalTabBar : public DetachableTabBar {
    Q_OBJECT
public:
    explicit HorizontalTabBar(QWidget* parent = nullptr)
        : DetachableTabBar(parent)
    {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        setDocumentMode(true);
        setElideMode(Qt::ElideRight);

        setStyleSheet(R"(
    QTabBar::tab {
        background: #454545;
        text-align: center;
        padding: 4px 8px;
        min-width: 80px;
        min-height: 24px;
        max-height: 28px;
        border-top-left-radius: 8px;
        border-top-right-radius: 8px;
    }
    QTabBar::tab:selected {
        background: #404040;
        color: white;
        border-top: 2px solid #000000;
    }
    QTabBar::tab:!selected {
        color: white;
    }
)");
    }

    void tabLayoutChange() override
    {
        for (int i = 0; i < count(); ++i) {
            QWidget* close_button = tabButton(i, QTabBar::RightSide);
            if (close_button) {
                close_button->setFixedSize(16, 16);
                close_button->move(tabRect(i).right() - 20, tabRect(i).center().y() - 8);
            }
        }
    }


protected:
    void wheelEvent(QWheelEvent* event) override
    {
        // Do nothing. Ignore wheel events to prevent tab switching
        event->ignore();
    }

    QSize tabSizeHint(int index) const override
    {
        QSize size = QTabBar::tabSizeHint(index);
        size.setHeight(28);
        return size;
    }
};


class HorizontalTabWidget : public ClefTabWidget {
public:
    explicit HorizontalTabWidget(QWidget* parent = nullptr)
        : ClefTabWidget(parent)
    {
        setTabBar(new HorizontalTabBar(this));
        setTabPosition(QTabWidget::North);
    }

    void wheelEvent(QWheelEvent* event) override
    {
        // Do nothing. Ignore wheel events
        event->ignore();
    }
};
