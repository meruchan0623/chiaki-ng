#pragma once

#include "streammetrics.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <cmath>
#include <memory>
#include <vector>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
}

// A conservative cadence classifier. Training uses observed cluster boundaries;
// it never assumes a source rate or divides the presentation rate by a constant.
class VideoContentCadence
{
public:
    enum class Decision { Changed, Duplicate, Unknown };
    struct Features { double mean = 0, q99 = 0, maximum = 0; };
    struct Snapshot {
        double fps = -1;
        int changed = 0, duplicate = 0, unknown = 0;
        bool calibrated = false;
        Features boundary;
    };
    void reset() { *this = VideoContentCadence{}; }
    void start(std::int64_t now_us) { if (started_us < 0) started_us = now_us; }
    void record(std::int64_t now_us, const Features &features, bool exact_equal,
                double accumulated_max = -1)
    {
        if (now_us < 0 || now_us <= last_us)
            return;
        start(now_us);
        last_us = now_us;
        history.push_back({now_us, features, exact_equal, Decision::Unknown, false});
        while (!history.empty() && now_us - history.front().time_us >= training_us)
            history.pop_front();
        if (now_us - started_us >= training_us &&
            (last_fit_us < 0 || now_us - last_fit_us >= 200000)) {
            fit();
            last_fit_us = now_us;
        }
        // Bootstrap is an observed codec-noise envelope, not a frame-rate
        // target. A trusted repeated-cadence fit replaces it in this session.
        const bool global_change = features.mean > boundary.mean && features.q99 > boundary.q99;
        const bool local_change = features.maximum > boundary.maximum;
        const bool accumulated_change = accumulated_max > boundary.maximum;
        const bool changed = !exact_equal && (global_change || local_change || accumulated_change);
        history.back().changed = changed;
        history.back().decision = exact_equal ? Decision::Duplicate
            : (!calibrated || ambiguous) ? Decision::Unknown
            : changed ? Decision::Changed : Decision::Duplicate;
    }
    bool lastChanged() const { return !history.empty() && history.back().changed; }
    Decision lastDecision() const { return history.empty() ? Decision::Unknown : history.back().decision; }
    Snapshot snapshot(std::int64_t now_us) const
    {
        Snapshot result;
        result.calibrated = calibrated;
        result.boundary = boundary;
        if (started_us < 0 || now_us < last_us || now_us - started_us < counting_us)
            return result;
        for (const auto &entry : history) {
            if (entry.time_us > now_us || now_us - entry.time_us >= counting_us)
                continue;
            if (entry.changed) ++result.changed;
            else ++result.duplicate;
            if (entry.decision == Decision::Unknown) ++result.unknown;
        }
        result.fps = result.changed;
        return result;
    }
private:
    static constexpr std::int64_t training_us = 2000000, counting_us = 1000000;
    struct Entry { std::int64_t time_us; Features features; bool exact; Decision decision; bool changed; };
    static double quantile(std::vector<double> values, double p)
    {
        std::sort(values.begin(), values.end());
        return values[static_cast<std::size_t>(p * (values.size() - 1))];
    }
    static bool separates(double low, double high, double ratio)
    {
        return high > low && (low == 0 || high / low >= ratio);
    }
    static double between(double low, double high)
    {
        return low > 0 ? std::sqrt(low * high) : high * 0.5;
    }
    void fit()
    {
        // Ignore extreme tails when testing a gap, but keep an eighth of the
        // samples on each side. A tiny zero/noise subcluster cannot hijack fit.
        if (history.size() < 24)
            return;
        std::vector<const Entry *> sorted;
        // Exact buffer reuse is a known duplicate, not codec-noise evidence.
        // Including its zeros could select a zero/nonzero split on a display
        // faster than the decoder and collapse the learned noise envelope.
        for (const auto &entry : history)
            if (!entry.exact && entry.features.mean > 0)
                sorted.push_back(&entry);
        if (sorted.size() < 24)
            return;
        std::sort(sorted.begin(), sorted.end(), [](const Entry *a, const Entry *b) {
            return a->features.mean < b->features.mean;
        });
        const auto minimum = std::max<std::size_t>(6, sorted.size() / 8);
        double best = 0;
        Features best_boundary;
        for (std::size_t cut = minimum; cut + minimum <= sorted.size(); ++cut) {
            if (!separates(sorted[cut - 1]->features.mean, sorted[cut]->features.mean, 2.0))
                continue;
            std::array<std::vector<double>, 3> low, high;
            for (std::size_t i = 0; i < sorted.size(); ++i) {
                auto &group = i < cut ? low : high;
                group[0].push_back(sorted[i]->features.mean);
                group[1].push_back(sorted[i]->features.q99);
                group[2].push_back(sorted[i]->features.maximum);
            }
            std::array<double, 3> upper{}, lower{};
            for (int i = 0; i < 3; ++i) {
                upper[i] = quantile(low[i], 0.95);
                lower[i] = quantile(high[i], 0.05);
            }
            // Periodic weak/strong real motion is not evidence that the weak
            // group is noise. Its upper residuals must also fit the bootstrap
            // codec-noise bounds observed in the diagnostic capture.
            if (upper[0] > 0.1 || upper[1] > 0.8 || upper[2] > 2.0)
                continue;
            if (!separates(upper[0], lower[0], 4.0)
                || !separates(upper[1], lower[1], 2.0)
                || !separates(upper[2], lower[2], 1.5))
                continue;
            const double mean_cut = between(upper[0], lower[0]);
            std::size_t transitions = 0, lows = 0, highs = 0;
            bool previous = false, first = true;
            std::vector<double> intervals;
            std::int64_t last_high = -1;
            for (const auto &entry : history) {
                const bool high_sample = entry.features.mean > mean_cut;
                high_sample ? ++highs : ++lows;
                if (!first) transitions += previous != high_sample;
                previous = high_sample;
                first = false;
                if (high_sample) {
                    if (last_high >= 0) intervals.push_back(entry.time_us - last_high);
                    last_high = entry.time_us;
                }
            }
            // Repeated cadence, rather than a scene cut or random two-level
            // noise. This accepts non-integer repeat patterns such as 24/45 Hz.
            const double alternation = double(transitions) / (2 * std::min(lows, highs));
            double sum = 0, squares = 0;
            for (double interval : intervals) { sum += interval; squares += interval * interval; }
            const double mean_interval = sum / intervals.size();
            const double variance = std::max(0.0, squares / intervals.size() - mean_interval * mean_interval);
            if (alternation < 0.75 || std::sqrt(variance) > mean_interval * 0.45)
                continue;
            const double score = lower[0] / std::max(upper[0], 1e-12) * alternation;
            if (score > best) {
                best = score;
                best_boundary = {upper[0] * 1.25, upper[1] * 1.25, upper[2] * 1.25};
            }
        }
        if (best > 0) {
            if (calibrated) {
                // A temporary near-zero subcluster must not erase noise already
                // observed with a trusted cadence earlier in this session.
                best_boundary.mean = std::max(best_boundary.mean, boundary.mean);
                best_boundary.q99 = std::max(best_boundary.q99, boundary.q99);
                best_boundary.maximum = std::max(best_boundary.maximum, boundary.maximum);
            }
            calibrated = true;
            ambiguous = false;
            boundary = best_boundary;
        } else if (calibrated) {
            // Retain the learned envelope through a real 30->60 transition.
            // A mixed window without repeat evidence is ambiguous; a single
            // cluster clearly above (or below) that envelope remains usable.
            std::size_t low = 0, high = 0;
            for (const auto &entry : history) {
                if (entry.features.mean <= boundary.mean) ++low;
                else ++high;
            }
            ambiguous = std::min(low, high) >= minimum;
        }
    }
    std::deque<Entry> history;
    std::int64_t started_us = -1, last_us = -1, last_fit_us = -1;
    bool calibrated = false, ambiguous = false;
    // Bounds measured in the diagnostic capture of this stream. They suppress
    // small codec residuals during bootstrap; no 30/60 cadence is encoded here.
    Features boundary{0.1, 0.8, 2.0};
};

// Only CPU-readable mapped source pixels are measured. References retain the
// decoder buffer (including a mapped surface's lock), without copying pixels.
// FFmpeg producers must respect refcounted buffers' usual immutability contract.
class VideoContentMetrics
{
public:
    using Frame = std::shared_ptr<AVFrame>;
    struct Presentation {
        Frame frame;
        std::uint64_t generation = 0;
    };

    // Diagnostic values only: no perceptual threshold changes FPS yet. Deltas
    // are normalized to [0,255] independent of the source sample bit depth.
    struct LumaProbe {
        bool available = false;
        bool exact_equal = false;
        std::int64_t dt_us = 0;
        double y_mad8 = 0.0;
        std::array<double, 4> ratio_gt{}; // Strictly greater than 1, 2, 4, 8.
        std::array<double, 4> block_quantiles{}; // q50, q90, q99, max.
        double block_mean = 0.0;
        double block_gt1_fraction = 0.0;
        int width = 0;
        int height = 0;
    };

    static Frame retain(const AVFrame *source)
    {
        if (!source)
            return {};
        Frame frame(av_frame_clone(source), [](AVFrame *p) { av_frame_free(&p); });
        Layout layout;
        if (!frame || !describe(*frame, layout)
            || av_frame_apply_cropping(frame.get(), AV_FRAME_CROP_UNALIGNED) < 0
            || !describe(*frame, layout))
            return {};
        return frame;
    }

    void reset()
    {
        ++generation_;
        baseline.reset();
        rate.reset();
        last_us = -1;
        cadence.reset();
        previous_signature.clear();
        accepted_signature.clear();
        prepared_frame.reset();
    }

    std::uint64_t generation() const { return generation_; }

    // Read source pixels while the submitted frame is still rendering. The
    // cadence and pixel baseline advance only when record() confirms completion.
    void prepare(const Presentation &sample)
    {
        prepared_frame.reset();
        Layout layout;
        if (sample.generation != generation_ || !sample.frame || !describe(*sample.frame, layout))
            return;
        prepared_baseline_us = last_us;
        prepared_exact_equal = baseline && equal(*baseline, *sample.frame);
        prepared_signature.clear();
        if (!prepared_exact_equal || previous_signature.empty())
            signature(*sample.frame, prepared_signature);
        prepared_frame = sample.frame;
    }

    // Called exclusively after successful submit + swap. Failed/cancelled work
    // must never call this method or advance the pixel baseline.
    LumaProbe record(const Presentation &sample, std::int64_t now_us, bool collect_probe = false)
    {
        LumaProbe probe;
        if (sample.generation != generation_ || now_us < 0 || now_us <= last_us)
            return probe;
        const auto previous_us = last_us;
        last_us = now_us;
        Layout layout;
        if (!sample.frame || !describe(*sample.frame, layout)) {
            baseline.reset();
            rate.reset();
            cadence.reset();
            previous_signature.clear();
            accepted_signature.clear();
            return probe;
        }
        if (baseline && (baseline->width != sample.frame->width || baseline->height != sample.frame->height
            || baseline->format != sample.frame->format)) {
            cadence.reset();
            previous_signature.clear();
            accepted_signature.clear();
        }
        const bool prepared = prepared_frame.lock() == sample.frame;
        const bool exact_equal = prepared && prepared_baseline_us == previous_us
            ? prepared_exact_equal : baseline && equal(*baseline, *sample.frame);
        const bool changed = baseline && !exact_equal;
        if (collect_probe && baseline) {
            probe = probeLuma(*baseline, *sample.frame, exact_equal);
            probe.dt_us = now_us - previous_us;
        }
        // Ordinary rendering computes one small lowpass signature. The detailed
        // pixel histogram above is reserved for the diagnostic lease.
        if (!exact_equal || previous_signature.empty()) {
            current_signature.clear();
            if (prepared && !prepared_signature.empty())
                current_signature.swap(prepared_signature);
            else
                signature(*sample.frame, current_signature);
            if (current_signature.empty()) {
                cadence.reset();
                previous_signature.clear();
                accepted_signature.clear();
            } else {
                cadence.start(now_us);
                if (previous_signature.size() == current_signature.size() && baseline) {
                    const auto features = compareSignatures(previous_signature, current_signature);
                    const double accumulated = accepted_signature.size() == current_signature.size()
                        ? maximumDifference(accepted_signature, current_signature) : -1;
                    cadence.record(now_us, features, exact_equal, accumulated);
                }
                previous_signature.swap(current_signature);
                if (accepted_signature.empty() || cadence.lastChanged())
                    accepted_signature = previous_signature;
            }
        } else {
            cadence.record(now_us, {}, true);
        }
        baseline = sample.frame;
        rate.record(now_us, changed);
        return probe;
    }

    double fps(std::int64_t now_us) const { return rate.fps(now_us); }
    VideoContentCadence::Snapshot estimate(std::int64_t now_us) const { return cadence.snapshot(now_us); }

private:
    static constexpr int probe_tile_size = 16;
    struct Layout {
        std::array<int, 4> bytes{};
        std::array<int, 4> rows{};
        int depth = 8;
        int shift = 0;
        bool big_endian = false;
    };

    static bool describe(const AVFrame &f, Layout &layout)
    {
        const auto format = static_cast<AVPixelFormat>(f.format);
        // Explicit formats avoid palette, bitstream, hardware, Bayer and packed
        // formats with invisible components or byte padding inside each pixel.
        switch (format) {
        case AV_PIX_FMT_YUV420P: case AV_PIX_FMT_YUVJ420P:
        case AV_PIX_FMT_YUV422P: case AV_PIX_FMT_YUVJ422P:
        case AV_PIX_FMT_YUV444P: case AV_PIX_FMT_YUVJ444P:
        case AV_PIX_FMT_NV12: case AV_PIX_FMT_NV21:
        case AV_PIX_FMT_P010LE: case AV_PIX_FMT_P010BE:
        case AV_PIX_FMT_YUV420P10LE: case AV_PIX_FMT_YUV420P10BE:
        case AV_PIX_FMT_RGB24: case AV_PIX_FMT_BGR24:
        case AV_PIX_FMT_RGBA: case AV_PIX_FMT_BGRA:
        case AV_PIX_FMT_ARGB: case AV_PIX_FMT_ABGR:
        case AV_PIX_FMT_GBRP: case AV_PIX_FMT_GRAY8:
        case AV_PIX_FMT_GRAY16LE: case AV_PIX_FMT_GRAY16BE:
            break;
        default:
            return false;
        }
        if (f.width <= 0 || f.height <= 0
            || av_image_fill_linesizes(layout.bytes.data(), format, f.width) < 0)
            return false;
        const AVPixFmtDescriptor *desc = av_pix_fmt_desc_get(format);
        if (!desc)
            return false;
        layout.depth = desc->comp[0].depth;
        layout.shift = desc->comp[0].shift;
        layout.big_endian = desc->flags & AV_PIX_FMT_FLAG_BE;
        for (int i = 0; i < desc->nb_components; ++i) {
            const int plane = desc->comp[i].plane;
            const bool chroma = !(desc->flags & AV_PIX_FMT_FLAG_RGB) && (i == 1 || i == 2);
            const int rows = chroma ? AV_CEIL_RSHIFT(f.height, desc->log2_chroma_h) : f.height;
            if (rows > layout.rows[plane])
                layout.rows[plane] = rows;
        }
        for (int p = 0; p < 4; ++p) {
            if (!layout.bytes[p])
                continue;
            const auto stride = static_cast<std::int64_t>(f.linesize[p]);
            if (!f.data[p] || !layout.rows[p]
                || (stride < 0 ? -stride : stride) < layout.bytes[p])
                return false;
        }
        return true;
    }

    static bool equal(const AVFrame &a, const AVFrame &b)
    {
        if (a.width != b.width || a.height != b.height || a.format != b.format)
            return false;
        Layout layout;
        if (!describe(a, layout))
            return false;
        bool same_storage = true;
        for (int p = 0; p < 4; ++p)
            if (layout.bytes[p] && (a.data[p] != b.data[p] || a.linesize[p] != b.linesize[p]))
                same_storage = false;
        if (same_storage)
            return true; // Retained FFmpeg buffers are immutable while referenced.
        for (int p = 0; p < 4; ++p) {
            for (int y = 0; y < layout.rows[p]; ++y) {
                const auto *arow = a.data[p] + static_cast<std::ptrdiff_t>(y) * a.linesize[p];
                const auto *brow = b.data[p] + static_cast<std::ptrdiff_t>(y) * b.linesize[p];
                if (std::memcmp(arow, brow, layout.bytes[p]) == 0)
                    continue;
                if (layout.depth == 8 || layout.depth == 16)
                    return false;
                else {
                    // P010 and planar 10-bit formats contain unused sample bits.
                    const unsigned mask = ((1u << layout.depth) - 1) << layout.shift;
                    for (int x = 0; x < layout.bytes[p]; x += 2) {
                        const auto word = [&](const std::uint8_t *row) {
                            return layout.big_endian ? (unsigned(row[x]) << 8) | row[x + 1]
                                                     : unsigned(row[x]) | (unsigned(row[x + 1]) << 8);
                        };
                        if ((word(arow) & mask) != (word(brow) & mask))
                            return false;
                    }
                }
            }
        }
        return true;
    }

    static bool signature(const AVFrame &frame, std::vector<float> &result)
    {
        const auto *desc = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(frame.format));
        if (!desc || (desc->flags & AV_PIX_FMT_FLAG_RGB) || desc->comp[0].plane != 0
            || desc->comp[0].offset != 0 || desc->comp[0].step != (desc->comp[0].depth > 8 ? 2 : 1))
            return false;
        if (desc->comp[0].depth > 8)
            signaturePixels<true>(frame, *desc, result);
        else
            signaturePixels<false>(frame, *desc, result);
        return true;
    }

    template<bool wide>
    static void signaturePixels(const AVFrame &frame, const AVPixFmtDescriptor &desc, std::vector<float> &result)
    {
        const unsigned maximum = (1u << desc.comp[0].depth) - 1;
        const unsigned shift = desc.comp[0].shift;
        const bool big_endian = desc.flags & AV_PIX_FMT_FLAG_BE;
        const double scale = 255.0 / maximum;
        const int columns = (frame.width + probe_tile_size - 1) / probe_tile_size;
        const int rows = (frame.height + probe_tile_size - 1) / probe_tile_size;
        result.reserve(static_cast<std::size_t>(columns) * rows * 3);
        for (int by = 0; by < frame.height; by += probe_tile_size) {
            const int end_y = std::min(by + probe_tile_size, frame.height);
            for (int bx = 0; bx < frame.width; bx += probe_tile_size) {
                const int end_x = std::min(bx + probe_tile_size, frame.width);
                unsigned sum = 0;
                std::int32_t horizontal = 0, vertical = 0;
                const int middle_x = bx + (end_x - bx) / 2;
                const int middle_y = by + (end_y - by) / 2;
                for (int y = by; y < end_y; ++y) {
                    const auto *row = frame.data[0] + static_cast<std::ptrdiff_t>(y) * frame.linesize[0];
                    for (int x = bx; x < end_x; ++x) {
                        int value;
                        if constexpr (wide) {
                            const unsigned word = big_endian
                                ? (unsigned(row[x * 2]) << 8) | row[x * 2 + 1]
                                : unsigned(row[x * 2]) | (unsigned(row[x * 2 + 1]) << 8);
                            value = (word >> shift) & maximum;
                        } else {
                            value = row[x];
                        }
                        sum += value;
                        horizontal += x < middle_x ? value : -value;
                        vertical += y < middle_y ? value : -value;
                    }
                }
                const double divisor = (end_x - bx) * (end_y - by);
                result.push_back(sum * scale / divisor);
                result.push_back(horizontal * scale / divisor);
                result.push_back(vertical * scale / divisor);
            }
        }
    }

    VideoContentCadence::Features compareSignatures(const std::vector<float> &a, const std::vector<float> &b)
    {
        VideoContentCadence::Features result;
        signature_diffs.resize(a.size() / 3);
        for (std::size_t i = 0; i < a.size(); ++i) {
            const double difference = std::abs(double(a[i]) - b[i]);
            if (i % 3 == 0) {
                signature_diffs[i / 3] = difference;
                result.mean += difference;
            }
            result.maximum = std::max(result.maximum, difference);
        }
        result.mean /= signature_diffs.size();
        const auto index = (signature_diffs.size() * 99 + 99) / 100 - 1;
        std::nth_element(signature_diffs.begin(), signature_diffs.begin() + index, signature_diffs.end());
        result.q99 = signature_diffs[index];
        return result;
    }

    static double maximumDifference(const std::vector<float> &a, const std::vector<float> &b)
    {
        double result = 0;
        for (std::size_t i = 0; i < a.size(); ++i)
            result = std::max(result, std::abs(double(a[i]) - b[i]));
        return result;
    }

    LumaProbe probeLuma(const AVFrame &a, const AVFrame &b, bool exact_equal)
    {
        LumaProbe probe;
        if (a.width != b.width || a.height != b.height || a.format != b.format)
            return probe;
        const auto *desc = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(a.format));
        if (!desc || (desc->flags & AV_PIX_FMT_FLAG_RGB)
            || desc->comp[0].plane != 0 || desc->comp[0].offset != 0)
            return probe;
        const auto &component = desc->comp[0];
        const bool wide = component.depth > 8;
        if (component.step != (wide ? 2 : 1))
            return probe;
        probe.available = true;
        probe.exact_equal = exact_equal;
        probe.width = b.width;
        probe.height = b.height;
        if (exact_equal)
            return probe; // Equal full pixels imply all luma statistics are zero.
        if (wide)
            scanLuma<true>(a, b, *desc, probe);
        else
            scanLuma<false>(a, b, *desc, probe);
        return probe;
    }

    template<bool wide>
    void scanLuma(const AVFrame &a, const AVFrame &b, const AVPixFmtDescriptor &desc, LumaProbe &probe)
    {
        const unsigned sample_max = (1u << desc.comp[0].depth) - 1;
        const unsigned shift = desc.comp[0].shift;
        const bool big_endian = desc.flags & AV_PIX_FMT_FLAG_BE;
        const double scale = 255.0 / sample_max;
        std::uint64_t total_abs = 0;
        std::array<std::uint64_t, 4> greater{};
        // For integral samples, d*255 > t*sample_max is exactly equivalent to
        // d > floor(t*sample_max/255). Compute that conversion once per frame.
        const std::array<unsigned, 4> thresholds{sample_max / 255, 2 * sample_max / 255,
                                               4 * sample_max / 255, 8 * sample_max / 255};
        block_diffs.clear();
        const auto columns = (b.width + probe_tile_size - 1) / probe_tile_size;
        const auto rows = (b.height + probe_tile_size - 1) / probe_tile_size;
        block_diffs.reserve(static_cast<std::size_t>(columns) * rows);
        for (int by = 0; by < b.height; by += probe_tile_size) {
            const int end_y = std::min(by + probe_tile_size, b.height);
            for (int bx = 0; bx < b.width; bx += probe_tile_size) {
                const int end_x = std::min(bx + probe_tile_size, b.width);
                // A 16x16 tile of 16-bit samples fits in 32-bit accumulators.
                // Keep the pixel loop narrow; widen only when combining tiles.
                std::int32_t signed_sum = 0;
                unsigned block_abs = 0;
                std::array<unsigned, 4> block_greater{};
                for (int y = by; y < end_y; ++y) {
                    const auto *arow = a.data[0] + static_cast<std::ptrdiff_t>(y) * a.linesize[0];
                    const auto *brow = b.data[0] + static_cast<std::ptrdiff_t>(y) * b.linesize[0];
                    for (int x = bx; x < end_x; ++x) {
                        const auto value = [&](const std::uint8_t *row) -> int {
                            if constexpr (wide) {
                                const unsigned word = big_endian
                                    ? (unsigned(row[2 * x]) << 8) | row[2 * x + 1]
                                    : unsigned(row[2 * x]) | (unsigned(row[2 * x + 1]) << 8);
                                return (word >> shift) & sample_max;
                            } else {
                                return row[x];
                            }
                        };
                        const int difference = value(brow) - value(arow);
                        const auto absolute = static_cast<unsigned>(difference < 0 ? -difference : difference);
                        signed_sum += difference;
                        block_abs += absolute;
                        for (int i = 0; i < 4; ++i)
                            block_greater[i] += absolute > thresholds[i];
                    }
                }
                const auto count = (end_x - bx) * (end_y - by);
                total_abs += block_abs;
                for (int i = 0; i < 4; ++i)
                    greater[i] += block_greater[i];
                block_diffs.push_back((signed_sum < 0 ? -signed_sum : signed_sum) * scale / count);
            }
        }
        const auto pixel_count = static_cast<std::uint64_t>(b.width) * b.height;
        probe.y_mad8 = total_abs * scale / pixel_count;
        for (int i = 0; i < 4; ++i)
            probe.ratio_gt[i] = static_cast<double>(greater[i]) / pixel_count;
        std::size_t blocks_gt1 = 0;
        for (const double delta : block_diffs) {
            probe.block_mean += delta;
            blocks_gt1 += delta > 1.0;
        }
        probe.block_mean /= block_diffs.size();
        probe.block_gt1_fraction = static_cast<double>(blocks_gt1) / block_diffs.size();
        std::sort(block_diffs.begin(), block_diffs.end());
        const std::array<std::size_t, 4> percentiles{50, 90, 99, 100};
        for (int i = 0; i < 4; ++i)
            probe.block_quantiles[i] = block_diffs[(block_diffs.size() * percentiles[i] + 99) / 100 - 1];
    }

    Frame baseline;
    StreamPresentationMetrics rate;
    VideoContentCadence cadence;
    std::vector<float> previous_signature, current_signature, accepted_signature, signature_diffs;
    std::weak_ptr<AVFrame> prepared_frame;
    std::vector<float> prepared_signature;
    std::int64_t prepared_baseline_us = -1;
    bool prepared_exact_equal = false;
    std::vector<double> block_diffs;
    std::int64_t last_us = -1;
    std::uint64_t generation_ = 0;
};
