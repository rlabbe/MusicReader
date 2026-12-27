#pragma once

#include <QObject>
#include <QFileSystemWatcher>
#include <QTimer>
#include <QString>
#include <QOperatingSystemVersion>
#include <QDir>
#include <QDirIterator>


class EventHandler : public QFileSystemWatcher {
    Q_OBJECT

public:
    explicit EventHandler(const QString& file_ending, int debounce_time_ms = 500)
        : file_ending_(file_ending)
        , debounce_time_(debounce_time_ms)
    {
        connect(&timer_, &QTimer::timeout, this, &EventHandler::emit_signal);
        timer_.setSingleShot(true);
    }

    void on_file_changed(const QString& path)
    {
        if (path.endsWith(file_ending_))
            add_directory(QFileInfo(path).path());
    }

    void on_directory_changed(const QString& path) { add_directory(path); }

signals:

    // The directories whose contents changed during the debounce time.
    void file_changed_signal(const QStringList& directories);

private:
    void add_directory(const QString& directory)
    {
        if (!directories_.contains(directory))
            directories_.append(directory);
        timer_.start(debounce_time_);
    }

    void emit_signal() { emit file_changed_signal(std::exchange(directories_, {})); }

    QStringList directories_;
    QString file_ending_;
    QTimer timer_;
    int debounce_time_;
};


class DirectoryWatcher : public QObject {
    Q_OBJECT

public:
    explicit DirectoryWatcher(const QString& file_ending, QObject* parent = nullptr)
        : QObject(parent)
        , file_ending_(file_ending)
    {
        supported_ = QOperatingSystemVersion::currentType() != QOperatingSystemVersion::Unknown;
        if (supported_) {
            event_handler_ = new EventHandler(file_ending_);
            connect(event_handler_, &EventHandler::file_changed_signal, this, &DirectoryWatcher::file_changed);
        }
    }

    void start(const QString& directory)
    {
        if (!supported_)
            return;

        stop();

        // The changed directories are compared as strings, so the root uses the form QDirIterator gives subdirectories.
        directory_ = QDir::cleanPath(directory);
        if (!directory_.isEmpty()) {
            add_directories_recursively(directory_);
            connect(&watcher_, &QFileSystemWatcher::directoryChanged, this, &DirectoryWatcher::on_directory_changed);
            connect(&watcher_, &QFileSystemWatcher::fileChanged, event_handler_, &EventHandler::on_file_changed);
        }
    }

    void stop()
    {
        if (!supported_)
            return;

        if (!watcher_.directories().isEmpty())
            watcher_.removePaths(watcher_.directories());
        if (!watcher_.files().isEmpty())
            watcher_.removePaths(watcher_.files());
    }

signals:

    // The directories whose contents changed. A directory's subdirectories may have changed too.
    void file_changed(const QStringList& directories);

private:
    void add_directories_recursively(const QString& directory)
    {
        QDirIterator it(directory, QDir::Dirs | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        watcher_.addPath(directory);

        while (it.hasNext())
            watcher_.addPath(it.next());
    }

    void on_directory_changed(const QString& path)
    {
        if (!supported_ || !event_handler_)
            return;

        // Only the subdirectories of path can have been added, deleted or renamed.
        QStringList children;
        for (const auto& name : QDir(path).entryList(QDir::Dirs | QDir::NoDotAndDotDot))
            children.append(path + '/' + name);

        QStringList watched = watcher_.directories();
        QString prefix = path + '/';
        QStringList removed;
        for (const auto& dir : watched) {
            if (!dir.startsWith(prefix))
                continue;

            // The child of path that holds dir. A deleted or renamed child takes all its subdirectories with it.
            QString child = dir.left(dir.indexOf('/', prefix.size()));
            if (!children.contains(child))
                removed.append(dir);
        }
        if (!removed.isEmpty())
            watcher_.removePaths(removed);

        for (const auto& child : children)
            if (!watched.contains(child))
                add_directories_recursively(child);

        event_handler_->on_directory_changed(path);
    }

    bool supported_;
    QString file_ending_;
    QString directory_;
    QFileSystemWatcher watcher_;
    EventHandler* event_handler_ = nullptr;
};