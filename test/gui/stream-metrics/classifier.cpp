#include "videocontentmetrics.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

static void check(bool condition, const char *message)
{
    if (!condition) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
    std::printf("PASS: %s\n", message);
}

static void replay()
{
    std::ifstream file(CONTENT_FIXTURE);
    check(bool(file), "open sanitized real-source feature fixture");
    VideoContentCadence cadence;
    std::string line, phase;
    std::int64_t now, rotation_begin = -1;
    int exact, good = 0, total = 0;
    double mean, q99, maximum;
    std::int64_t last_report = -2000000;
    while (std::getline(file, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream row(line);
        row >> now >> phase >> mean >> q99 >> maximum >> exact;
        cadence.record(now, {mean, q99, maximum}, exact);
        const auto result = cadence.snapshot(now);
        if (phase == "fast-rotation" && rotation_begin < 0) rotation_begin = now;
        if (phase == "fast-rotation" && now - rotation_begin >= 4000000 && now - rotation_begin <= 14000000) {
            ++total;
            good += result.fps >= 28 && result.fps <= 32;
        }
        if (now - last_report >= 2000000) {
            std::printf("REPLAY %.2fs %s fps=%.0f calibrated=%d uncertain=%d noise=%.5f/%.5f/%.5f\n",
                        now / 1e6, phase.c_str(), result.fps, result.calibrated, result.unknown,
                        result.boundary.mean, result.boundary.q99, result.boundary.maximum);
            last_report = now;
        }
    }
    std::printf("REPLAY stable rotation: %d/%d windows in 28..32\n", good, total);
    check(total > 500 && good >= total * 0.95, "real stable rotation counts observed changes near 30 without a rate constant");
}

int main()
{
    for (int fps : {24, 30, 45, 60}) {
        VideoContentCadence cadence;
        for (int i = 0; i <= 360; ++i) {
            const bool change = i && i * fps / 60 != (i - 1) * fps / 60;
            cadence.record(i * 1000000LL / 60, change ? VideoContentCadence::Features{2, 10, 20}
                                                     : VideoContentCadence::Features{0.02, 0.2, 0.5}, false);
        }
        const auto result = cadence.snapshot(6000000);
        std::printf("SYNTH %d fps -> %.0f calibrated=%d\n", fps, result.fps, result.calibrated);
        check(result.fps == fps, "synthetic non-integer repeat patterns and single-cluster 60 keep their actual rates");
    }
    VideoContentCadence variable_motion;
    for (int i = 0; i <= 360; ++i)
        variable_motion.record(i * 1000000LL / 60, i % 2 ? VideoContentCadence::Features{1, 3, 8}
                                                                     : VideoContentCadence::Features{10, 30, 80}, false);
    check(variable_motion.snapshot(6000000).fps == 60 && !variable_motion.snapshot(6000000).calibrated,
          "strong/weak genuine 60 Hz motion cannot be learned as a noise/repeat pair");
    VideoContentCadence transition;
    for (int i = 0; i <= 360; ++i) {
        bool change = i > 180 || (i % 2 != 0);
        transition.record(i * 1000000LL / 60, change ? VideoContentCadence::Features{2, 10, 20}
                                                  : VideoContentCadence::Features{0.02, 0.2, 0.5}, false);
    }
    check(transition.snapshot(6000000).fps == 60 && transition.snapshot(6000000).calibrated,
          "30-to-60 transition retains learned noise envelope and counts all new source updates");
    check(transition.snapshot(7000000).fps == 0, "stopped presentation expires to zero after a full wall-clock second");
    transition.reset();
    check(transition.snapshot(7000000).fps < 0, "session reset discards cadence and prior noise calibration");

    VideoContentCadence noise;
    for (int i = 0; i <= 300; ++i)
        noise.record(i * 16667LL, {0.03 + (i % 7) * 0.001, 0.25, 0.75}, false);
    check(noise.snapshot(5000100).fps == 0 && !noise.snapshot(5000100).calibrated,
          "single-cluster static codec noise does not invent content frames");

    VideoContentCadence local;
    for (int i = 0; i <= 180; ++i)
        local.record(i * 16667LL, {0.0001, 0, 5}, false);
    check(local.snapshot(3000060).fps == 60, "sub-one-percent local movement counts through its local feature");
    VideoContentCadence slow;
    double accumulated = 0;
    for (int i = 0; i <= 300; ++i) {
        accumulated += 0.1;
        slow.record(i * 16667LL, {0.00001, 0, 0.1}, false, accumulated);
        if (slow.lastChanged()) accumulated = 0;
    }
    check(slow.snapshot(5000100).fps > 0 && slow.snapshot(5000100).fps < 60,
          "slow local drift accumulates against last counted frame instead of disappearing forever");

    VideoContentCadence high_refresh;
    for (int i = 0; i <= 720; ++i) {
        const bool reused = i % 2 == 0;
        const bool change = i % 4 == 3;
        high_refresh.record(i * 1000000LL / 120, reused ? VideoContentCadence::Features{}
            : change ? VideoContentCadence::Features{2, 10, 20} : VideoContentCadence::Features{0.02, 0.2, 0.5}, reused);
    }
    check(high_refresh.snapshot(6000000).fps == 30 && high_refresh.snapshot(6000000).boundary.maximum > 0,
          "exact high-refresh reuse cannot collapse codec-noise envelope and inflate content FPS");
    // Exercise the image->signature path, including a translation whose 16x16
    // mean is constant but whose horizontal spatial moment changes.
    auto image = []() {
        VideoContentMetrics::Frame f(av_frame_alloc(), [](AVFrame *p) { av_frame_free(&p); });
        f->format = AV_PIX_FMT_NV12; f->width = f->height = 64;
        if (av_frame_get_buffer(f.get(), 32) < 0) std::abort();
        for (auto *buffer : f->buf) if (buffer) std::memset(buffer->data, 128, buffer->size);
        return f;
    };
    auto before = image(), after = image();
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x) {
            before->data[0][y * before->linesize[0] + x] = x % 16 < 8 ? 32 : 224;
            after->data[0][y * after->linesize[0] + x] = x % 16 < 8 ? 224 : 32;
        }
    VideoContentMetrics spatial;
    for (int i = 0; i <= 180; ++i)
        spatial.record({VideoContentMetrics::retain(i % 2 ? before.get() : after.get()), spatial.generation()}, i * 1000000LL / 60);
    check(spatial.estimate(3000000).fps == 60,
          "within-tile mean-preserving real movement survives the spatial signature");
    auto noise_before = image(), noise_after = image();
    unsigned rng = 42;
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x) {
            rng = rng * 1664525u + 1013904223u;
            noise_before->data[0][y * noise_before->linesize[0] + x] = 128 + (rng >> 31 ? 2 : -2);
            rng = rng * 1664525u + 1013904223u;
            noise_after->data[0][y * noise_after->linesize[0] + x] = 128 + (rng >> 31 ? 2 : -2);
        }
    VideoContentMetrics static_noise;
    for (int i = 0; i <= 180; ++i)
        static_noise.record({VideoContentMetrics::retain(i % 2 ? noise_before.get() : noise_after.get()), static_noise.generation()}, i * 1000000LL / 60);
    check(static_noise.estimate(3000000).fps == 0,
          "full image path rejects random +/-2 codec-like static noise");
    // Layout changes can preserve tile count; they still reset calibration.
    auto changed_layout = image();
    changed_layout->width = 63;
    spatial.record({VideoContentMetrics::retain(changed_layout.get()), spatial.generation()}, 3016667);
    check(spatial.estimate(3016667).fps < 0, "equal tile counts cannot preserve calibration across dimensions");
    replay();
}
