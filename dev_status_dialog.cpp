#include "dev_status_dialog.h"
#include "config_file.h"
#include "utils.h"
#include <QTimer>
#include <QTextEdit>
#include <QVBoxLayout>
#include <QCloseEvent>
#include <QShowEvent>
#include <QApplication>
#include <QScreen>
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <chrono>
#include <optional>
#include <thread>

#pragma comment(lib, "psapi.lib")

using namespace std;

QString format_page_ranges(const vector<int>& pages);

DevStatusDialog* DevStatusDialog::instance_ = nullptr;


// Returns the CPU time this process has used, kernel plus user, and the steady clock time, both in 100 ns units.
static optional<pair<uint64_t, uint64_t>> process_times()
{
    FILETIME creation_time, exit_time, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &creation_time, &exit_time, &kernel, &user))
        return nullopt;

    auto to_uint64 = [](const FILETIME& time) {
        return (static_cast<uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
    };
    using ticks = chrono::duration<uint64_t, ratio<1, 10'000'000>>;
    uint64_t wall = chrono::duration_cast<ticks>(chrono::steady_clock::now().time_since_epoch()).count();
    return pair {to_uint64(kernel) + to_uint64(user), wall};
}


void DevStatusDialog::show(ConfigFile& config, QWidget* parent)
{
    if (!instance_)
        instance_ = new DevStatusDialog(config, parent);
    instance_->QDialog::show();
    instance_->raise();
    instance_->activateWindow();
}


void DevStatusDialog::close_if_open()
{
    if (instance_)
        instance_->close();
}


DevStatusDialog::DevStatusDialog(ConfigFile& config, QWidget* parent)
    : QDialog(nullptr)
    , config_(config)
    , parent_widget_(parent)
{
    setWindowTitle("Developer Status");
    setWindowFlags(Qt::Dialog | Qt::WindowTitleHint | Qt::WindowCloseButtonHint);
    setAttribute(Qt::WA_DeleteOnClose);
    instance_ = this;

    setup_ui();

    update_timer_ = new QTimer(this);
    connect(update_timer_, &QTimer::timeout, this, &DevStatusDialog::update_status);
    update_timer_->start(update_interval_ms);

    update_status();
}


DevStatusDialog::~DevStatusDialog()
{
    instance_ = nullptr;
}


void DevStatusDialog::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);

    // Get current geometry from config each time
    const auto& dialog_size = config_.dev_dialog_size();
    if (dialog_size.size() >= 4 && dialog_size[2] > 0 && dialog_size[3] > 0) {
        resize(dialog_size[2], dialog_size[3]);
        move(dialog_size[0], dialog_size[1]);
    } else {
        // Default size and center on parent widget (or screen if no parent)
        resize(500, 500);
        if (parent_widget_) {
            QRect parent_rect = parent_widget_->geometry();
            move(parent_rect.center() - rect().center());
        } else {
            QRect screen = QApplication::primaryScreen()->geometry();
            move(screen.center() - rect().center());
        }
    }
}

void DevStatusDialog::closeEvent(QCloseEvent* event)
{
    // Save size and position to config when dialog is closed
    QRect geom = geometry();
    array<int, 4> dialog_size = {geom.x(), geom.y(), geom.width(), geom.height()};
    config_.set_dev_size(dialog_size);

    QDialog::closeEvent(event);
}

void DevStatusDialog::setup_ui()
{
    QVBoxLayout* layout = new QVBoxLayout(this);

    status_display_ = new QTextEdit(this);
    status_display_->setReadOnly(true);
    layout->addWidget(status_display_);

    setLayout(layout);
}

DevStatusDialog::SystemStats DevStatusDialog::get_system_stats()
{
    SystemStats stats = {};

    // Get memory info
    PROCESS_MEMORY_COUNTERS mem_info;
    if (GetProcessMemoryInfo(GetCurrentProcess(), &mem_info, sizeof(mem_info)))
        stats.memory_usage_bytes = mem_info.WorkingSetSize;

    MEMORYSTATUSEX mem_status;
    mem_status.dwLength = sizeof(mem_status);
    if (GlobalMemoryStatusEx(&mem_status))
        stats.total_memory_bytes = mem_status.ullTotalPhys;

    // CPU use since the previous sample. Divided by the number of cores to match Task Manager's per-core average.
    // The first sample only records the times, so it shows 0.
    if (auto times = process_times()) {
        auto [cpu_time, wall_time] = *times;
        if (last_wall_time_ != 0 && wall_time > last_wall_time_) {
            double elapsed = static_cast<double>(wall_time - last_wall_time_) * thread::hardware_concurrency();
            stats.cpu_percentage = 100.0 * static_cast<double>(cpu_time - last_cpu_time_) / elapsed;
        }
        last_cpu_time_ = cpu_time;
        last_wall_time_ = wall_time;
    }

    // Get thread count
    DWORD thread_count = 0;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot != INVALID_HANDLE_VALUE) {
        THREADENTRY32 te32;
        te32.dwSize = sizeof(THREADENTRY32);

        if (Thread32First(snapshot, &te32)) {
            DWORD current_process_id = GetCurrentProcessId();
            do {
                if (te32.th32OwnerProcessID == current_process_id)
                    thread_count++;
            } while (Thread32Next(snapshot, &te32));
        }
        CloseHandle(snapshot);
    }
    stats.thread_count = static_cast<int>(thread_count);

    return stats;
}


void DevStatusDialog::update_status()
{
    // Save scroll position
    QScrollBar* scroll_bar = status_display_->verticalScrollBar();
    int scroll_position = scroll_bar->value();

    auto system_stats = get_system_stats();

    QString html = "<html><body>";

    // System stats
    html += "<h4>System Resources</h4>";
    html += "<table border='1' cellpadding='5' cellspacing='0'>";
    html += "<tr><th>Resource</th><th>Value</th></tr>";

    int memory_pct = static_cast<int>(100.0 * system_stats.memory_usage_bytes / system_stats.total_memory_bytes);
    html += QString("<tr><td>Process Memory</td><td>%1 (%2%)</td></tr>")
                .arg(QString::fromStdString(format_byte_size(system_stats.memory_usage_bytes, 3)))
                .arg(memory_pct);

    html += QString("<tr><td>Process CPU</td><td>%1%</td></tr>").arg(system_stats.cpu_percentage, 0, 'f', 1);

    html += QString("<tr><td>Process Threads</td><td>%1</td></tr>").arg(system_stats.thread_count);

    html += "</table>";
    html += "</body></html>";
    status_display_->setHtml(html);

    // Restore scroll position
    scroll_bar->setValue(scroll_position);
}