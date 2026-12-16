#pragma once

#include <QtWidgets>
#include <functional>

// Tab bar that lets the user drag a tab out of the window. Tabs reorder while
// the pointer is inside the bar. After the pointer leaves, a top level label
// with the tab text follows it. On release, drag_finished receives the pressed
// tab index and the release position; the caller moves the page and decides
// which window receives it.
class DetachableTabBar : public QTabBar {
public:
    explicit DetachableTabBar(QWidget* parent = nullptr);
    ~DetachableTabBar() override;

    std::function<void(int, const QPoint&)> drag_finished;

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    void start_drag(const QString& text);
    void move_drag(const QPoint& global_pos);
    void stop_drag();

    int pressed_index_ = -1;
    QPoint press_pos_;
    QLabel* drag_label_ = nullptr;
};
