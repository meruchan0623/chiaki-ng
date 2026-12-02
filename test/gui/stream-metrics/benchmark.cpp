#include "videocontentmetrics.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>

static VideoContentMetrics::Frame frame(AVPixelFormat format, int width, int height)
{
    VideoContentMetrics::Frame f(av_frame_alloc(), [](AVFrame *p) { av_frame_free(&p); });
    if (!f)
        std::abort();
    f->format = format;
    f->width = width;
    f->height = height;
    if (av_frame_get_buffer(f.get(), 64) < 0)
        std::abort();
    for (auto *buffer : f->buf)
        if (buffer)
            std::memset(buffer->data, 0, buffer->size);
    return f;
}

int main()
{
    constexpr int repeats = 240;
    for (int width : {1920, 3840}) {
        const int height = width * 9 / 16;
        for (auto format : {AV_PIX_FMT_NV12, AV_PIX_FMT_P010LE}) {
            auto a = frame(format, width, height);
            auto b = frame(format, width, height);
            for (int scenario : {0, 1, 2}) {
                if (scenario == 2) {
                    // Different visible luma forces the diagnostic full scan;
                    // exact comparison alone exits on the first changed row.
                    for (int y = 0; y < height; ++y)
                        for (int x = 0; x < width; ++x) {
                            if (format == AV_PIX_FMT_NV12) {
                                a->data[0][y * a->linesize[0] + x] = 128;
                                b->data[0][y * b->linesize[0] + x] = 128 + ((x + y) % 2 ? 1 : -1);
                            } else {
                                const unsigned avalue = 512 << 6;
                                const unsigned bvalue = (512 + ((x + y) % 2 ? 4 : -4)) << 6;
                                auto *apixel = a->data[0] + y * a->linesize[0] + 2 * x;
                                auto *bpixel = b->data[0] + y * b->linesize[0] + 2 * x;
                                apixel[0] = static_cast<std::uint8_t>(avalue); apixel[1] = avalue >> 8;
                                bpixel[0] = static_cast<std::uint8_t>(bvalue); bpixel[1] = bvalue >> 8;
                            }
                        }
                }
                for (bool diagnostics : {false, true}) {
                    VideoContentMetrics metrics;
                    auto start = std::chrono::steady_clock::now();
                    metrics.record({VideoContentMetrics::retain(a.get()), metrics.generation()}, 0, diagnostics);
                    double total_mad = 0;
                    for (int i = 1; i <= repeats; ++i) {
                        const auto probe = metrics.record({VideoContentMetrics::retain((scenario == 1 || i % 2 == 0) ? a.get() : b.get()),
                                                          metrics.generation()}, i * 16667LL, diagnostics);
                        if (diagnostics && !probe.available)
                            std::abort();
                        total_mad += probe.y_mad8;
                    }
                    const auto elapsed = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - start).count();
                    if ((scenario != 2 && metrics.fps(repeats * 16667LL) != 0.0)
                        || (scenario == 2 && diagnostics && total_mad <= 0))
                        std::abort();
                    std::printf("%dx%d %s %s probe=%s: %.4f ms/comparison (%d samples, MAD %.4f)\n", width, height,
                                av_get_pix_fmt_name(format), scenario == 0 ? "identical separate buffers" : scenario == 1 ? "same source" : "pixel noise",
                                diagnostics ? "on" : "off", elapsed / repeats, repeats, total_mad / repeats);
                }
            }
        }
    }
}
