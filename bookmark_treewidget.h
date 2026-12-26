#pragma once

#include <QTreeWidget>


class BookmarkPanel;
class MusicReader;

class BookmarkTreeWidget : public QTreeWidget {
    Q_OBJECT

public:
    explicit BookmarkTreeWidget(BookmarkPanel* parent, MusicReader* main_window);

protected:
    // Bookmarks can only be moved. Qt blocks dropping an item onto itself or its
    // children for a move, but not for a copy (Ctrl held while dragging).
    Qt::DropActions supportedDropActions() const override { return Qt::MoveAction; }
    void dropEvent(QDropEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void drawBranches(QPainter*, const QRect&, const QModelIndex&) const override {};


private:
    BookmarkPanel* parent_panel_;
    MusicReader* main_window_;
};
