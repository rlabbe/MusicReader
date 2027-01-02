#include "music_reader.h"
#include <QtWidgets/QApplication>
#include <QtWidgets/QMessageBox>
#include "book.h"
#include "file_utils.h"
#include "qt_utils.h"
#include "logger.h"
#include <iostream>
#include "fitz_utils.h"
#include "font_info.h"
#include <filesystem>
#include <QImage>
#include <QPainter>
#include "wake_dpi_fixer.h"

#pragma warning(push, 0)
#include <mupdf/fitz.h>
#include <mupdf/pdf.h>
#pragma warning(pop)

#ifdef MUSICREADER_TESTS
#define DOCTEST_CONFIG_IMPLEMENT
#pragma warning(push, 0)
#include "tests/doctest.h"
#pragma warning(pop)
#endif

using namespace std;
namespace fs = std::filesystem;


BOOL WINAPI ctrl_handler(DWORD /*ctrl_type*/)
{
    return FALSE; // Allow default behavior (process exits)
}


// Make QMessageBox's text selectable using the Fusion style. QMessageBox reads
// its text interaction flags from this style hint, including the boxes made by
// the static helpers.
class SelectableMessageBoxStyle : public QProxyStyle {
public:
    SelectableMessageBoxStyle()
        : QProxyStyle("fusion")
    {
    }

    // Every other hint is answered by the Fusion style, which receives the
    // remaining arguments.
    int styleHint(StyleHint hint,
                  const QStyleOption* option,
                  const QWidget* widget,
                  QStyleHintReturn* return_data) const override
    {
        if (hint == SH_MessageBox_TextInteractionFlags)
            return (Qt::TextSelectableByMouse | Qt::LinksAccessibleByMouse).toInt();
        return QProxyStyle::styleHint(hint, option, widget, return_data);
    }
};


#ifdef MUSICREADER_TESTS
// Makes the test output visible when the exe is started from a terminal. A
// Windows subsystem program has no console of its own.
void attach_test_console()
{
    if (!AttachConsole(ATTACH_PARENT_PROCESS))
        AllocConsole();

    freopen("CONOUT$", "w", stdout);
    freopen("CONOUT$", "w", stderr);
}
#endif


int main([[maybe_unused]] int argc, [[maybe_unused]] char* argv[])
{
    logger::install_crash_handler();
    SetConsoleCtrlHandler(ctrl_handler, TRUE);

#ifdef MUSICREADER_TESTS
    for (int i = 1; i < argc; ++i) {
        if (string(argv[i]) == "--test") {
            attach_test_console();
            // the first line gets printed to the console's next prompt,
            // which is unreadable, so print out some blank lines first.
            cout << endl << endl;
            doctest::Context context;
            return context.run();
        }
    }
#endif

    int result = 0;

    // Scoped so the documents save and their errors are logged before the
    // logger shuts down.
    {
        // Started first, so everything before the main window is logged too.
        logger::initialize(true, ConfigFile::instance(), 1024);

        QApplication app(argc, argv);

        // Route Qt's qInfo/qDebug/qWarning/qCritical (used by WakeDpiFixer and
        // anything else in Qt or third party libs) into our file logger so
        // every message ends up in MusicReader.log.
        qInstallMessageHandler([](QtMsgType type, const QMessageLogContext&, const QString& msg) {
            string s = msg.toStdString();
            switch (type) {
                case QtDebugMsg: logger::debug(s); break;
                case QtInfoMsg: logger::info(s); break;
                case QtWarningMsg: logger::warning(s); break;
                case QtCriticalMsg: logger::error(s); break;
                case QtFatalMsg: logger::error(s); break;
            }
        });

        WakeDpiFixer dpi_fixer;

        app.setStyle(new SelectableMessageBoxStyle);
        QStyleHints* hints = QGuiApplication::styleHints();
        hints->setColorScheme(Qt::ColorScheme::Dark);

        // Before the window opens any document, because an open file cannot be
        // deleted.
        fs::path book_path;
        vector<fs::path> leftover_files;
        QMessageBox::StandardButton answer = QMessageBox::No;
        if (find_unfinished_build(book_path, leftover_files)) {
            QString text = "The last build of " + to_qstring(book_path) + " did not finish.";
            if (leftover_files.empty()) {
                QMessageBox::warning(nullptr, "Create Book", text + "\n\nIt left no files behind.");
            } else {
                text += "\n\nIt left these files behind:\n";
                for (const fs::path& file : leftover_files)
                    text += to_qstring(file) + "\n";
                text += "\nDelete them?";
                answer = QMessageBox::warning(nullptr, "Create Book", text, QMessageBox::Yes | QMessageBox::No,
                                              QMessageBox::No);
            }
        }
        clear_unfinished_build(answer == QMessageBox::Yes);

        MusicReader w;
        w.show();

        // argv holds the names in the ANSI code page, which cannot represent
        // every character. Qt reads the arguments from the UTF-16 command line.
        for (const QString& name : QCoreApplication::arguments().sliced(1))
            w.open_pdf_in_tab(path_from_qstring(name), 1);

        result = app.exec();
    }
    logger::shutdown();

    return result;
}
