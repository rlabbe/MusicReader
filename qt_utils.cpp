#include "qt_utils.h"

#include <QGuiApplication>
#include <QScreen>

#include "logger.h"

using namespace std;
namespace fs = std::filesystem;


QString to_qstring(const fs::path& path)
{
    return QString::fromStdU16String(path.u16string());
}


fs::path path_from_qstring(const QString& text)
{
    return fs::path(text.toStdU16String()).make_preferred();
}


void ensure_window_is_visible(QWidget* win, bool move_only)
{
    try {
        if (!move_only) {
            win->setVisible(true);
        }

        QScreen* screen = QGuiApplication::screenAt(win->geometry().center());
        if (!screen) {
            screen = QGuiApplication::primaryScreen();
        }

        QRect screen_geometry = screen->geometry();
        QRect window_geometry = win->geometry();

        if (!screen_geometry.contains(window_geometry.topLeft())) {
            win->move(screen_geometry.topLeft() + QPoint(50, 50));
        }
    } catch (...) {
        logger::error("ensure_window_is_visible: unexpected error");
    }
}


string to_string(Qt::ApplicationState state)
{
    switch (state) {
        case Qt::ApplicationSuspended: return "Suspended";
        case Qt::ApplicationHidden: return "Hidden";
        case Qt::ApplicationInactive: return "Inactive";
        case Qt::ApplicationActive: return "Active";
        default: return "Unknown";
    }
}


#ifdef MUSICREADER_TESTS
#include "tests/qt_utils_test.cpp"
#endif
