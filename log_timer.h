#pragma once
#include <chrono>
#include <format>
#include <string>
#include <iomanip>
#include "logger.h"


#ifdef LOG_TIMER_ENABLED


class LogTimer {
public:
    // The log line shows the label, then the location, separated by a space when both are given.
    explicit LogTimer(const std::string& label, const std::string& location = "")
        : label_(label.empty() || location.empty() ? label + location : label + " " + location)
        , stopped_(false)
    {
        start_time_ = std::chrono::steady_clock::now();

    }


    ~LogTimer()
    {
        if (!stopped_)
            stop();
    }

    void stop()
    {
        auto end_time = std::chrono::steady_clock::now();
        auto elapsed = end_time - start_time_;
        logger::debug("{} {}", label_, format_duration(elapsed));
        logger::flush();
        stopped_ = true;
    }

    void start(const std::string& label = "")
    {
        stopped_ = false;
        start_time_ = std::chrono::steady_clock::now();
        if (label.size() > 0)
            label_ = label;
    }


private:
    std::string label_;
    std::chrono::steady_clock::time_point start_time_;
    bool stopped_;

    static std::string format_duration(std::chrono::nanoseconds ns)
    {
        using namespace std::chrono;

        if (ns < 1us)
            return std::to_string(ns.count()) + " ns";
        else if (ns < 1ms)
            return std::to_string(duration_cast<microseconds>(ns).count()) + " us";
        else if (ns < 1s)
            return std::to_string(duration_cast<milliseconds>(ns).count()) + " ms";
        else
            return std::format("{:.2f} s", duration_cast<duration<double>>(ns).count());
    }
};


#define CONCATENATE_DETAIL(x, y) x##y
#define CONCATENATE(x, y) CONCATENATE_DETAIL(x, y)
#define STRINGIFY(x) #x
#define TOSTRING(x) STRINGIFY(x)

// LOG_TIMER() or LOG_TIMER("label"). "" __VA_ARGS__ is an empty label when no argument is given.
#define LOG_TIMER(...)                                                                                                 \
    LogTimer CONCATENATE(log_timer_, __LINE__)("" __VA_ARGS__, __FILE__ ":" TOSTRING(__LINE__) ":" __FUNCTION__)


#else

class LogTimer {
public:
    explicit LogTimer([[maybe_unused]] const std::string& label, [[maybe_unused]] const std::string& location = "") {}
    void stop() {}
    void start([[maybe_unused]] const std::string& label = "") {}
};

#define LOG_TIMER(...)
#endif