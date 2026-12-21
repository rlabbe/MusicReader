#pragma once

#include <QString>
#include <QWidget>
#include <filesystem>
#include <string>

// Converts a path to a QString with the platform's own separators.
QString to_qstring(const std::filesystem::path& path);

// Converts a file name from Qt, which writes '/' on every platform, to a path
// with the platform's own separators.
std::filesystem::path path_from_qstring(const QString& text);

// Ensures win is visible and its top-left corner is on a screen.
void ensure_window_is_visible(QWidget* win, bool move_only = false);

// Returns the application state as a readable name.
std::string to_string(Qt::ApplicationState state);


// RAII class to save and restore the state of a variable
template<class T> class SaveState {
private:
    T& var_;
    T old_value_;

public:
    SaveState(T& var, T value)
        : var_(var)
    {
        old_value_ = var;
        var_ = value;
    }
    ~SaveState() { var_ = old_value_; }
};
