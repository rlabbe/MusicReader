#pragma once

#include <QtWidgets>

class ConfigFile;

class DevStatusDialog : public QDialog {
    Q_OBJECT

public:
    static void show(ConfigFile& config, QWidget* parent);
    static void close_if_open();
    ~DevStatusDialog();

protected:
    void closeEvent(QCloseEvent* event) override;
    void showEvent(QShowEvent* event) override;

private slots:
    void update_status();

private:
    DevStatusDialog(ConfigFile& config, QWidget* parent);

    struct SystemStats {
        size_t memory_usage_bytes;
        size_t total_memory_bytes;
        double cpu_percentage;
        int thread_count;
    };

    void setup_ui();
    SystemStats get_system_stats();

    QTextEdit* status_display_ = nullptr;
    QTimer* update_timer_ = nullptr;
    ConfigFile& config_;

    // The process CPU time and the steady clock time at the previous sample, in 100 ns units. 0 before the first
    // sample.
    std::uint64_t last_cpu_time_ = 0;
    std::uint64_t last_wall_time_ = 0;
    QWidget* parent_widget_ = nullptr;

    static DevStatusDialog* instance_;
    static constexpr int update_interval_ms = 1000;
};