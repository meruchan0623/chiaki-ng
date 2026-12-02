#include "streammetrics.h"
#include "videocontentmetrics.h"
#include <cstring>
#include <random>

#include <cmath>
#include <cstdio>
#include <cstdlib>

static void check(bool condition, const char *message)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
    std::printf("PASS: %s\n", message);
}

static bool near(double a, double b)
{
    return std::abs(a - b) < 0.000001;
}

int main()
{
    StreamMetricWindow<double> loss;
    StreamMetricWindow<std::uint64_t> dropped;
    StreamMetricWindow<std::uint64_t> lost;
    check(near(loss.average(0), 0) && dropped.sum(0) == 0,
          "empty loss windows display zero");
    loss.record(1000000, 0.2);
    loss.record(30000000, 0.0);
    dropped.recordTotal(1000000, 7);
    lost.recordTotal(1000000, 3);
    dropped.recordTotal(30000000, 9);
    lost.recordTotal(30000000, 4);
    check(near(loss.average(30000000), 0.1) && dropped.sum(30000000) == 9
          && lost.sum(30000000) == 4, "startup uses available samples and counter increments");
    check(dropped.sum(60999999) == 9 && lost.sum(60999999) == 4,
          "events just inside the 60 second window remain visible");
    check(near(loss.average(61000000), 0) && dropped.sum(61000000) == 2
          && lost.sum(61000000) == 1, "samples expire at exactly 60 seconds despite irregular sampling");
    dropped.recordTotal(62000000, 9);
    lost.recordTotal(62000000, 4);
    check(dropped.sum(90000000) == 0 && lost.sum(90000000) == 0,
          "unchanged cumulative counters do not retain old losses");
    check(near(loss.average(90000000), 0), "all packet loss samples expire during idle time");
    dropped.recordTotal(91000000, 11);
    check(dropped.sum(91000000) == 2, "new losses count after an idle window");
    dropped.reset();
    loss.reset();
    lost.reset();
    dropped.recordTotal(92000000, 1);
    check(dropped.sum(92000000) == 1 && lost.sum(92000000) == 0
          && near(loss.average(92000000), 0), "new sessions discard both history and counter baseline");
    dropped.recordTotal(93000000, 0);
    check(dropped.sum(93000000) == 0, "producer counter reset cannot underflow");

    StreamFrameMetrics metrics;
    auto result = metrics.snapshot(1000000);
    check(!result.recent_frames && result.arrival_fps < 0 && result.mean_wait_ms < 0,
          "unsampled values are unavailable, not zero");

    metrics.recordArrival(1000000);
    result = metrics.snapshot(1000000);
    check(result.recent_frames && result.arrival_fps < 0 && result.mean_wait_ms < 0,
          "one ready frame cannot establish a delivery rate or consumption wait");

    metrics.recordConsumption(1000000, 1007500);
    metrics.recordArrival(1020000);
    metrics.recordConsumption(1020000, 1022500);
    result = metrics.snapshot(1022500);
    check(near(result.arrival_fps, 50.0), "delivery rate uses elapsed ready-frame intervals");
    check(near(result.mean_wait_ms, 5.0), "local wait measures ready to render consumption in milliseconds");

    metrics.recordArrival(1020000);
    metrics.recordArrival(1010000);
    metrics.recordConsumption(0, 1025000);
    metrics.recordConsumption(1030000, 1025000);
    result = metrics.snapshot(1025000);
    check(near(result.arrival_fps, 50.0) && near(result.mean_wait_ms, 5.0),
          "duplicate, backward and unstamped warmup measurements do not fabricate samples");

    result = metrics.snapshot(1022500 + StreamFrameMetrics::window_us);
    check(!result.recent_frames && result.arrival_fps < 0 && result.mean_wait_ms < 0,
          "stalled streams expire instead of retaining a healthy value forever");

    metrics.recordArrival(4000000);
    metrics.recordConsumption(4000000, 4000000);
    result = metrics.snapshot(4000000);
    check(result.recent_frames && result.arrival_fps < 0 && near(result.mean_wait_ms, 0.0),
          "a genuine measured zero wait remains valid after old samples expire");
    metrics.recordArrival(4016667);
    metrics.recordConsumption(4016667, 4017667);
    result = metrics.snapshot(4017667);
    check(std::abs(result.arrival_fps - 60.0) < 0.01 && near(result.mean_wait_ms, 0.5),
          "new stream activity uses only the rolling measurement window");

    metrics.reset();
    result = metrics.snapshot(4017667);
    check(!result.recent_frames && result.arrival_fps < 0 && result.mean_wait_ms < 0,
          "session reset discards measurements from the prior session");
    StreamPresentationMetrics display;
    check(display.fps(1000000) < 0, "presentation FPS unavailable before the first swap");
    // Decoder cadence is independent: only 60 successful presentations per second.
    for (int i = 0; i <= 120; ++i)
        display.record(1000000 + i * 1000000LL / 60);
    check(near(display.fps(3000000), 60.0), "successful presentation cadence measures 60 FPS");
    check(near(display.fps(3500000), 30.0), "half-second stall reduces displayed FPS");
    check(near(display.fps(4000000), 0.0), "one second without presentation displays zero FPS");
    display.record(4000000);
    display.record(4000000);
    display.record(3900000);
    check(near(display.fps(4000000), 1.0), "duplicate/backward completion times are ignored");
    check(display.fps(3999999) < 0, "backward sample clock cannot fabricate FPS");
    display.reset();
    check(display.fps(5000000) < 0, "presentation history resets between sessions");
    display.record(5000000);
    display.record(5020000);
    check(display.fps(5020000) < 0, "startup waits for a complete measurement window");
    VideoContentMetrics content;
    auto make_frame = [](AVPixelFormat format, int width = 5, int height = 3, int alignment = 32) {
        VideoContentMetrics::Frame f(av_frame_alloc(), [](AVFrame *p) { av_frame_free(&p); });
        f->format = format;
        f->width = width;
        f->height = height;
        check(av_frame_get_buffer(f.get(), alignment) == 0, "allocate test frame");
        // Initialize visible pixels and padding alike, then perturb separately.
        for (int i = 0; i < AV_NUM_DATA_POINTERS; ++i)
            if (f->buf[i])
                std::memset(f->buf[i]->data, 0, f->buf[i]->size);
        return f;
    };
    auto sample = [&](const VideoContentMetrics::Frame &f, long long time) {
        content.record({VideoContentMetrics::retain(f.get()), content.generation()}, time);
    };
    auto a = make_frame(AV_PIX_FMT_YUV420P);
    auto b = make_frame(AV_PIX_FMT_YUV420P);
    a->pts = 10;
    b->pts = 20;
    sample(a, 1000000);
    sample(b, 1500000);
    check(content.fps(1999999) < 0, "content FPS unavailable before complete window");
    check(near(content.fps(2000000), 0), "different PTS with identical pixels yields zero");
    auto padded = make_frame(AV_PIX_FMT_YUV420P);
    padded->data[0][padded->width] = 7;
    padded->data[1][3] = 7;
    sample(padded, 2100000);
    check(near(content.fps(2100000), 0), "luma and chroma stride padding does not count");
    // Use fresh storage because retained FFmpeg buffers are immutable until unref.
    auto c = make_frame(AV_PIX_FMT_YUV420P);
    c->data[2][c->linesize[2] + 2] = 1;
    sample(c, 2200000);
    check(near(content.fps(2200000), 1), "last pixel of odd-size final chroma plane counts");
    check(near(content.fps(3200000), 0), "full idle window includes stalls and yields zero");
    sample(c, 3300000);
    check(near(content.fps(3300000), 0), "repeated old frame does not count");
    auto failed = make_frame(AV_PIX_FMT_YUV420P);
    // Failure never invokes record, and candidate destruction releases its ref.
    { auto cancelled = VideoContentMetrics::retain(failed.get()); }
    sample(c, 3400000);
    check(near(content.fps(3400000), 0), "cancelled presentation does not advance baseline");
    const VideoContentMetrics::Presentation old{VideoContentMetrics::retain(c.get()), content.generation()};
    content.reset();
    content.record(old, 4000000);
    check(content.fps(5000000) < 0, "old deferred completion cannot seed new session");
    sample(a, 5100000);
    sample(c, 5200000);
    check(content.fps(6099999) < 0, "new session requires its own complete window");
    check(near(content.fps(6100000), 1), "new session counts only its own changes");
    content.record({{}, content.generation()}, 6200000);
    check(content.fps(7200000) < 0, "unsupported successful output marks FPS unavailable");
    sample(c, 7300000);
    check(content.fps(8299999) < 0, "readable output needs complete window after unsupported output");
    check(near(content.fps(8300000), 0), "readable static output recovers to valid zero");

    auto nv12 = make_frame(AV_PIX_FMT_NV12);
    auto nv12_other_stride = make_frame(AV_PIX_FMT_NV12, 5, 3, 64);
    content.reset();
    sample(nv12, 1000000);
    sample(nv12_other_stride, 1200000);
    check(near(content.fps(2000000), 0), "different strides compare only visible semiplanar rows");
    auto nv12_changed = make_frame(AV_PIX_FMT_NV12);
    nv12_changed->data[1][nv12_changed->linesize[1] + 5] = 1;
    sample(nv12_changed, 2100000);
    check(near(content.fps(2100000), 1), "NV12 odd-width final UV byte counts");
    auto p010 = make_frame(AV_PIX_FMT_P010LE);
    auto p010_unused = make_frame(AV_PIX_FMT_P010LE);
    p010_unused->data[0][0] = 1;
    content.reset();
    sample(p010, 1000000);
    sample(p010_unused, 1200000);
    check(near(content.fps(2000000), 0), "P010 unused low bits do not count");
    auto p010_changed = make_frame(AV_PIX_FMT_P010LE);
    p010_changed->data[1][p010_changed->linesize[1] + 11] = 1;
    sample(p010_changed, 2100000);
    check(near(content.fps(2100000), 1), "P010 visible chroma sample counts");
    auto rgb = make_frame(AV_PIX_FMT_RGB24);
    sample(rgb, 2200000);
    check(near(content.fps(2200000), 2), "pixel format transition counts as content change");
    auto larger = make_frame(AV_PIX_FMT_RGB24, 6);
    sample(larger, 2300000);
    check(near(content.fps(2300000), 3), "dimension transition counts as content change");
    // Negative strides are legal and must follow the displayed row order.
    auto flipped = make_frame(AV_PIX_FMT_RGB24);
    flipped->data[0] += (flipped->height - 1) * flipped->linesize[0];
    flipped->linesize[0] = -flipped->linesize[0];
    content.reset();
    sample(rgb, 1000000);
    sample(flipped, 1200000);
    check(near(content.fps(2000000), 0), "negative stride reads visible rows safely");
    auto cropped = make_frame(AV_PIX_FMT_RGB24, 7, 5);
    cropped->crop_top = cropped->crop_bottom = 1;
    cropped->crop_left = cropped->crop_right = 1;
    cropped->data[0][0] = 1;
    sample(cropped, 2100000);
    check(near(content.fps(2100000), 0), "pixels outside AVFrame visible crop are excluded");
    auto cow_source = make_frame(AV_PIX_FMT_RGB24);
    const auto retained = VideoContentMetrics::retain(cow_source.get());
    check(av_frame_make_writable(cow_source.get()) == 0, "producer respects refcounted frame ownership");
    cow_source->data[0][0] = 1;
    check(retained->data[0][0] == 0, "retained baseline survives producer buffer reuse");
    cow_source.reset();
    check(retained->data[0][0] == 0, "candidate owns its buffer after source destruction");
    AVFrame unsupported{};
    unsupported.format = AV_PIX_FMT_VIDEOTOOLBOX;
    unsupported.width = unsupported.height = 4;
    check(!VideoContentMetrics::retain(&unsupported), "hardware-only source is unavailable without guessing");
    auto malformed = make_frame(AV_PIX_FMT_NV12);
    malformed->linesize[1] = 1;
    check(!VideoContentMetrics::retain(malformed.get()), "undersized chroma stride is rejected");
    // Probe diagnostics characterize noise and coherent motion, without choosing
    // a threshold or changing the exact content counter.
    auto probe_pair = [&](const VideoContentMetrics::Frame &first,
                          const VideoContentMetrics::Frame &second, bool enabled = true) {
        VideoContentMetrics measured;
        measured.record({VideoContentMetrics::retain(first.get()), measured.generation()}, 1000000, enabled);
        return measured.record({VideoContentMetrics::retain(second.get()), measured.generation()}, 1016667, enabled);
    };
    auto uniform = make_frame(AV_PIX_FMT_NV12, 64, 64);
    for (int y = 0; y < 64; ++y)
        std::memset(uniform->data[0] + y * uniform->linesize[0], 128, 64);
    auto probe = probe_pair(uniform, uniform);
    check(probe.available && probe.exact_equal && near(probe.y_mad8, 0) && probe.dt_us == 16667,
          "identical source probe reports zero with successful presentation interval");
    probe = probe_pair(uniform, uniform, false);
    check(!probe.available, "probe is disabled by default or without diagnostic lease");
    for (int amplitude : {1, 2}) {
        auto noisy = make_frame(AV_PIX_FMT_NV12, 64, 64);
        std::mt19937 generator(42);
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x)
                noisy->data[0][y * noisy->linesize[0] + x] = 128 + (generator() & 1 ? amplitude : -amplitude);
        probe = probe_pair(uniform, noisy);
        check(probe.available && !probe.exact_equal && near(probe.y_mad8, amplitude),
              "synthetic random +/-1 or +/-2 noise has known full-image MAD");
        check(near(probe.ratio_gt[0], amplitude == 1 ? 0 : 1) && near(probe.ratio_gt[1], 0)
              && near(probe.ratio_gt[2], 0) && near(probe.ratio_gt[3], 0),
              "pixel threshold ratios use strict greater-than semantics");
        check(probe.block_quantiles[1] < 0.5 && probe.block_mean < 0.25,
              "16x16 lowpass exposes cancellation of independent random pixel noise");
    }
    auto stripes = make_frame(AV_PIX_FMT_NV12, 64, 64);
    auto shifted = make_frame(AV_PIX_FMT_NV12, 64, 64);
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x) {
            stripes->data[0][y * stripes->linesize[0] + x] = x % 32 < 16 ? 32 : 224;
            shifted->data[0][y * shifted->linesize[0] + x] = (x + 8) % 32 < 16 ? 32 : 224;
        }
    probe = probe_pair(stripes, shifted);
    check(probe.available && near(probe.y_mad8, 96) && near(probe.ratio_gt[3], 0.5),
          "known eight-pixel translation yields expected full-image motion MAD");
    check(near(probe.block_quantiles[0], 96) && near(probe.block_quantiles[3], 96)
          && near(probe.block_mean, 96) && near(probe.block_gt1_fraction, 1),
          "coherent translation survives tile lowpass unlike random noise");
    auto edge_before = make_frame(AV_PIX_FMT_NV12, 17, 17);
    auto edge_after = make_frame(AV_PIX_FMT_NV12, 17, 17);
    edge_after->data[0][16 * edge_after->linesize[0] + 16] = 255;
    probe = probe_pair(edge_before, edge_after);
    check(near(probe.y_mad8, 255.0 / 289) && near(probe.block_quantiles[3], 255)
          && near(probe.block_mean, 63.75) && near(probe.block_gt1_fraction, 0.25),
          "partial edge tiles include every visible luma pixel with their actual sample count");
    auto high_depth_a = make_frame(AV_PIX_FMT_P010LE, 17, 17);
    auto high_depth_b = make_frame(AV_PIX_FMT_P010LE, 17, 17);
    for (int y = 0; y < 17; ++y)
        for (int x = 0; x < 17; ++x) {
            auto *pixel = high_depth_b->data[0] + y * high_depth_b->linesize[0] + 2 * x;
            pixel[0] = 0xc0;
            pixel[1] = 0xff; // 1023 << 6.
        }
    probe = probe_pair(high_depth_a, high_depth_b);
    check(probe.available && near(probe.y_mad8, 255) && near(probe.block_mean, 255)
          && near(probe.ratio_gt[3], 1), "P010 probe normalizes meaningful ten-bit samples to eight-bit deltas");
    auto cropped_probe = make_frame(AV_PIX_FMT_NV12, 66, 66);
    cropped_probe->crop_left = cropped_probe->crop_right = 1;
    cropped_probe->crop_top = cropped_probe->crop_bottom = 1;
    for (int y = 1; y < 65; ++y)
        std::memset(cropped_probe->data[0] + y * cropped_probe->linesize[0] + 1, 128, 64);
    cropped_probe->data[0][0] = 255;
    probe = probe_pair(uniform, cropped_probe);
    check(probe.available && near(probe.y_mad8, 0), "luma probe excludes stride padding and cropped-away border");
    probe = probe_pair(rgb, rgb);
    check(!probe.available, "RGB has no luma probe instead of guessing a color conversion");
    VideoContentMetrics reset_probe;
    auto stale_probe = VideoContentMetrics::Presentation{VideoContentMetrics::retain(uniform.get()), reset_probe.generation()};
    reset_probe.prepare(stale_probe);
    reset_probe.reset();
    check(!reset_probe.record(stale_probe, 1000000, true).available,
          "old-generation completion cannot emit a probe after reset");

    VideoContentMetrics serial, overlap;
    const auto dark = VideoContentMetrics::retain(a.get());
    const auto light = VideoContentMetrics::retain(uniform.get());
    for (int i = 0; i < 121; ++i) {
        const auto frame = (i / 2 % 2 == 0) ? dark : light;
        const auto now = 1000000 + i * 16667;
        const VideoContentMetrics::Presentation sample{frame, overlap.generation()};
        overlap.prepare(sample);
        if (i == 60) {
            // An intervening completion invalidates the prepared equality.
            const VideoContentMetrics::Presentation intervening{dark, overlap.generation()};
            overlap.record(intervening, now - 1);
            serial.record(intervening, now - 1);
        }
        const auto expected = serial.record(sample, now, true);
        const auto actual = overlap.record(sample, now, true);
        if (expected.available != actual.available || expected.exact_equal != actual.exact_equal
            || !near(serial.fps(now), overlap.fps(now))
            || !near(serial.estimate(now).fps, overlap.estimate(now).fps)) {
            check(false, "prepared and serial measurements agree");
        }
    }
    check(true, "prepared and serial measurements agree");
    return 0;
}
