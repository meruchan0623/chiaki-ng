#pragma once

#include <cstdint>
#include <deque>

// Timestamped HUD samples over (now - 60 seconds, now]. Access is serialized
// by the GUI thread. Counter samples contain increments, never running totals.
template<typename T>
class StreamMetricWindow
{
public:
    static constexpr std::int64_t window_us = 60000000;

    void reset() { samples.clear(); previous_total = {}; }

    void record(std::int64_t now_us, T value)
    {
        while (!samples.empty() && now_us - samples.front().timestamp >= window_us)
            samples.pop_front();
        samples.push_back({now_us, value});
    }

    void recordTotal(std::int64_t now_us, T total)
    {
        // A restarted producer must not underflow an unsigned counter.
        if (total < previous_total)
            reset();
        record(now_us, total - previous_total);
        previous_total = total;
    }

    T sum(std::int64_t now_us) const
    {
        T result = {};
        for (const auto &sample : samples)
            if (recent(sample, now_us))
                result += sample.value;
        return result;
    }

    double average(std::int64_t now_us) const
    {
        double total = 0;
        std::size_t count = 0;
        for (const auto &sample : samples) {
            if (recent(sample, now_us)) {
                total += sample.value;
                ++count;
            }
        }
        return count ? total / count : 0.0;
    }

private:
    struct Sample { std::int64_t timestamp; T value; };
    static bool recent(const Sample &sample, std::int64_t now_us)
    {
        return now_us >= sample.timestamp && now_us - sample.timestamp < window_us;
    }
    std::deque<Sample> samples;
    T previous_total = {};
};

// Local decoded-frame delivery and ready-to-render-consumption measurements.
// All timestamps use the same local monotonic clock. This does not measure
// network, console processing, GPU completion, or display scanout latency.
// The caller serializes access; this helper deliberately has no Qt dependency.
class StreamFrameMetrics
{
public:
    static constexpr std::int64_t window_us = 2000000;

    struct Snapshot {
        bool recent_frames = false;
        double arrival_fps = -1.0;
        double mean_wait_ms = -1.0;
    };

    void reset()
    {
        arrivals.clear();
        waits.clear();
    }

    void recordArrival(std::int64_t ready_us)
    {
        if (ready_us <= 0 || (!arrivals.empty() && ready_us <= arrivals.back()))
            return;
        arrivals.push_back(ready_us);
        while (!arrivals.empty() && ready_us - arrivals.front() >= window_us)
            arrivals.pop_front();
    }

    void recordConsumption(std::int64_t ready_us, std::int64_t consumed_us)
    {
        if (ready_us <= 0 || consumed_us < ready_us
            || (!waits.empty() && consumed_us < waits.back().consumed_us))
            return;
        waits.push_back({consumed_us, consumed_us - ready_us});
        while (!waits.empty() && consumed_us - waits.front().consumed_us >= window_us)
            waits.pop_front();
    }

    Snapshot snapshot(std::int64_t now_us) const
    {
        Snapshot result;
        std::int64_t first_arrival = 0;
        std::int64_t last_arrival = 0;
        std::size_t arrival_count = 0;
        for (const auto timestamp : arrivals) {
            if (!isRecent(timestamp, now_us))
                continue;
            if (arrival_count++ == 0)
                first_arrival = timestamp;
            last_arrival = timestamp;
        }
        result.recent_frames = arrival_count > 0;
        if (arrival_count >= 2 && last_arrival > first_arrival)
            result.arrival_fps = static_cast<double>(arrival_count - 1) * 1000000.0
                / static_cast<double>(last_arrival - first_arrival);

        double total_wait_us = 0.0;
        std::size_t wait_count = 0;
        for (const auto &sample : waits) {
            if (!isRecent(sample.consumed_us, now_us))
                continue;
            total_wait_us += static_cast<double>(sample.wait_us);
            ++wait_count;
        }
        if (wait_count > 0)
            result.mean_wait_ms = total_wait_us / static_cast<double>(wait_count) / 1000.0;
        return result;
    }

private:
    static bool isRecent(std::int64_t timestamp, std::int64_t now_us)
    {
        return now_us >= timestamp && now_us - timestamp < window_us;
    }

    struct WaitSample {
        std::int64_t consumed_us;
        std::int64_t wait_us;
    };
    std::deque<std::int64_t> arrivals;
    std::deque<WaitSample> waits;
};

// Successful video content changes per complete wall-clock second.
// Caller supplies the pixel comparison result and serializes access. Repeated
// content and idle time remain in the denominator; startup is unavailable until
// a full window has elapsed. This does not measure physical panel scanout.
class StreamPresentationMetrics
{
public:
    static constexpr std::int64_t window_us = 1000000;

    void reset() { started_us = -1; last_us = -1; presentations.clear(); }

    void record(std::int64_t now_us, bool changed = true)
    {
        if (now_us < 0 || now_us <= last_us)
            return;
        last_us = now_us;
        if (started_us < 0) {
            started_us = now_us;
            return; // First presentation establishes the observation baseline.
        }
        if (changed)
            presentations.push_back(now_us);
        while (!presentations.empty() && now_us - presentations.front() >= window_us)
            presentations.pop_front();
    }

    double fps(std::int64_t now_us) const
    {
        if (started_us < 0 || now_us - started_us < window_us || now_us < last_us)
            return -1.0;
        constexpr auto elapsed = window_us;
        std::size_t count = 0;
        for (const auto timestamp : presentations)
            if (timestamp <= now_us && now_us - timestamp < elapsed)
                ++count;
        return static_cast<double>(count) * 1000000.0 / static_cast<double>(elapsed);
    }

private:
    std::int64_t started_us = -1;
    std::int64_t last_us = -1;
    std::deque<std::int64_t> presentations;
};
