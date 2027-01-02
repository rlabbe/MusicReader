#pragma once

#include <QtWidgets>

#include "clef_tab_widget.h"
#include "detachable_tab_bar.h"

class VerticalTabBar : public DetachableTabBar {

public:
    explicit VerticalTabBar(QWidget* parent = nullptr)
        : DetachableTabBar(parent)
    {
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
        setDocumentMode(true);
        setElideMode(Qt::ElideRight);
        setTabsClosable(true);

        setStyleSheet(R"(
    QTabBar::tab {
        background: #454545;
        text-align: left;
        padding: 4px 8px;
        min-width: 150px;
        min-height: 24px;
        max-height: 28px;
        border-top-left-radius: 8px;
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

protected:
    QSize tabSizeHint(int index) const override
    {
        QSize size = QTabBar::tabSizeHint(index);
        size.setHeight(28);
        return size;
    }

    void paintEvent(QPaintEvent*) override
    {
        QStylePainter painter(this);
        for (int i = 0; i < count(); ++i) {
            QStyleOptionTab opt;
            initStyleOption(&opt, i);
            painter.drawControl(QStyle::CE_TabBarTab, opt);

            // Manually draw the text
            QRect text_rect = opt.rect.adjusted(10, 0, -30, 0);
            painter.setPen(Qt::white);
            painter.setFont(QApplication::font());
            painter.drawText(text_rect, Qt::AlignLeft | Qt::AlignVCenter, tabText(i));
        }
    }

    // Called by QTabBar after it lays out the tabs and their buttons, so these positions replace its own.
    void tabLayoutChange() override
    {
        if (!tabsClosable())
            return;

        for (int i = 0; i < count(); ++i) {
            if (QWidget* close_button = tabButton(i, QTabBar::RightSide)) {
                QRect tab_rect = tabRect(i);
                close_button->setGeometry(tab_rect.right() - 20, tab_rect.y() + 6, 16, 16);
            }
        }
    }

    void wheelEvent(QWheelEvent* event) override { event->ignore(); }
};


class VerticalTabsWidget : public ClefTabWidget {
public:
    explicit VerticalTabsWidget(QWidget* parent = nullptr)
        : ClefTabWidget(parent)
    {
        setTabBar(new VerticalTabBar(this));
        setTabPosition(QTabWidget::West);
    }

    void wheelEvent(QWheelEvent* event) override { event->ignore(); }
};
