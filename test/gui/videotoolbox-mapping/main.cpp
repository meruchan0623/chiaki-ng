#include "videoframemapping.h"

extern "C" {
#include <libavutil/avutil.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixdesc.h>
#include <libavutil/pixfmt.h>
#include <libavutil/time.h>
#include <libplacebo/log.h>
#include <libplacebo/gpu.h>
#include <libplacebo/utils/libav.h>
#include <libplacebo/vulkan.h>
}

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {
constexpr int kWidth = 1920;
constexpr int kHeight = 1080;
constexpr int kIterations = 300;
bool gGpuReadbackFailure = false;

void check(int error, const char *where)
{
    if (error >= 0)
        return;
    char text[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(error, text, sizeof(text));
    std::fprintf(stderr, "FAIL: %s: %s (%d)\n", where, text, error);
    std::exit(2);
}

const char *pixname(AVPixelFormat fmt)
{
    const char *name = av_get_pix_fmt_name(fmt);
    return name ? name : "unknown";
}

void setProps(AVFrame *frame, AVPixelFormat format)
{
    const bool hdr = format == AV_PIX_FMT_P010LE;
    frame->colorspace = hdr ? AVCOL_SPC_BT2020_NCL : AVCOL_SPC_BT709;
    frame->color_primaries = hdr ? AVCOL_PRI_BT2020 : AVCOL_PRI_BT709;
    frame->color_trc = hdr ? AVCOL_TRC_SMPTE2084 : AVCOL_TRC_BT709;
    frame->color_range = AVCOL_RANGE_MPEG;
    frame->chroma_location = AVCHROMA_LOC_LEFT;
    frame->pts = 123456;
    if (hdr) {
        auto *md = av_mastering_display_metadata_create_side_data(frame);
        if (!md) { std::fprintf(stderr, "FAIL: mastering metadata allocation\n"); std::exit(2); }
        md->has_primaries = 1;
        md->has_luminance = 1;
        md->display_primaries[0][0] = av_make_q(708, 1000); md->display_primaries[0][1] = av_make_q(292, 1000);
        md->display_primaries[1][0] = av_make_q(170, 1000); md->display_primaries[1][1] = av_make_q(797, 1000);
        md->display_primaries[2][0] = av_make_q(131, 1000); md->display_primaries[2][1] = av_make_q(46, 1000);
        md->white_point[0] = av_make_q(3127, 10000); md->white_point[1] = av_make_q(3290, 10000);
        md->min_luminance = av_make_q(1, 10000); md->max_luminance = av_make_q(1000, 1);

        auto *cll = av_content_light_metadata_create_side_data(frame);
        if (!cll) { std::fprintf(stderr, "FAIL: content light metadata allocation\n"); std::exit(2); }
        cll->MaxCLL = 1000;
        cll->MaxFALL = 400;
    }
}

AVFrame *makeSoftwareFrame(AVPixelFormat format)
{
    AVFrame *frame = av_frame_alloc();
    if (!frame) {
        std::fprintf(stderr, "FAIL: av_frame_alloc\n");
        std::exit(2);
    }
    frame->format = format;
    frame->width = kWidth;
    frame->height = kHeight;
    check(av_frame_get_buffer(frame, 64), "software frame allocation");
    check(av_frame_make_writable(frame), "software frame writable");
    for (int y = 0; y < kHeight; ++y) {
        if (format == AV_PIX_FMT_NV12) {
            for (int x = 0; x < kWidth; ++x)
                frame->data[0][y * frame->linesize[0] + x] = (x * 13 + y * 7 + 31) & 255;
        } else {
            auto *row = reinterpret_cast<uint16_t *>(frame->data[0] + y * frame->linesize[0]);
            for (int x = 0; x < kWidth; ++x)
                row[x] = ((x * 13 + y * 7 + 31) & 1023) << 6;
        }
    }
    for (int y = 0; y < kHeight / 2; ++y) {
        if (format == AV_PIX_FMT_NV12) {
            for (int x = 0; x < kWidth; ++x)
                frame->data[1][y * frame->linesize[1] + x] = (x * 5 + y * 11 + 83) & 255;
        } else {
            auto *row = reinterpret_cast<uint16_t *>(frame->data[1] + y * frame->linesize[1]);
            for (int x = 0; x < kWidth; ++x)
                row[x] = ((x * 5 + y * 11 + 83) & 1023) << 6;
        }
    }
    setProps(frame, format);
    return frame;
}

bool equalPixels(const AVFrame *a, const AVFrame *b)
{
    if (a->format != b->format || a->width != b->width || a->height != b->height)
        return false;
    const int bytes = a->format == AV_PIX_FMT_P010LE ? 2 : 1;
    const int rowBytes = kWidth * bytes;
    for (int plane = 0; plane < 2; ++plane) {
        const int rows = plane == 0 ? kHeight : kHeight / 2;
        for (int y = 0; y < rows; ++y) {
            if (std::memcmp(a->data[plane] + y * a->linesize[plane],
                            b->data[plane] + y * b->linesize[plane], rowBytes))
                return false;
        }
    }
    return true;
}

bool equalMetadata(const AVFrame *a, const AVFrame *b)
{
    if (!(a->colorspace == b->colorspace && a->color_primaries == b->color_primaries
        && a->color_trc == b->color_trc && a->color_range == b->color_range
        && a->chroma_location == b->chroma_location && a->pts == b->pts))
        return false;
    const auto *amd = av_frame_get_side_data(a, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA);
    const auto *bmd = av_frame_get_side_data(b, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA);
    const auto *acll = av_frame_get_side_data(a, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL);
    const auto *bcll = av_frame_get_side_data(b, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL);
    if (!!amd != !!bmd || !!acll != !!bcll)
        return false;
    if (amd && (amd->size != bmd->size || std::memcmp(amd->data, bmd->data, amd->size)))
        return false;
    if (acll && (acll->size != bcll->size || std::memcmp(acll->data, bcll->data, acll->size)))
        return false;
    return true;
}

void printFrame(const char *label, const AVFrame *frame)
{
    const bool hasMastering = av_frame_get_side_data(frame, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA) != nullptr;
    const bool hasContentLight = av_frame_get_side_data(frame, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL) != nullptr;
    std::printf("  %s: fmt=%s %dx%d linesize=%d/%d colorspace=%d primaries=%d trc=%d range=%d chroma=%d pts=%lld\n",
        label, pixname(static_cast<AVPixelFormat>(frame->format)), frame->width, frame->height,
        frame->linesize[0], frame->linesize[1], frame->colorspace, frame->color_primaries,
        frame->color_trc, frame->color_range, frame->chroma_location, (long long)frame->pts);
    std::printf("    HDR side data: mastering-display=%s content-light=%s\n",
        hasMastering ? "present" : "absent", hasContentLight ? "present" : "absent");
}

void reportStats(const char *name, std::vector<double> values)
{
    std::sort(values.begin(), values.end());
    double total = 0;
    for (double value : values)
        total += value;
    const size_t p95 = (values.size() * 95 + 99) / 100 - 1;
    std::printf("  %-20s mean %.3f us, p95 %.3f us (n=%zu)\n", name,
                total / values.size(), values[p95], values.size());
}

bool testNegativeInputs()
{
    AVFrame *destination = av_frame_alloc();
    AVFrame *source = av_frame_alloc();
    if (!destination || !source)
        return false;
    source->format = AV_PIX_FMT_NV12;
    const bool noHw = !mapVideoToolboxFrameReadOnly(destination, source);
    source->format = AV_PIX_FMT_VIDEOTOOLBOX;
    const bool noCtx = !mapVideoToolboxFrameReadOnly(destination, source);
    const bool nullOut = !mapVideoToolboxFrameReadOnly(nullptr, source);
    const bool nullIn = !mapVideoToolboxFrameReadOnly(destination, nullptr);
    av_frame_free(&destination);
    av_frame_free(&source);
    std::printf("Negative helper cases: no hw context=%s, non-VT=%s, null destination=%s, null source=%s\n",
        noCtx ? "PASS" : "FAIL", noHw ? "PASS" : "FAIL", nullOut ? "PASS" : "FAIL", nullIn ? "PASS" : "FAIL");
    return noHw && noCtx && nullOut && nullIn;
}

bool testPlacebo(pl_vulkan vk, AVFrame *mapped, AVFrame *expected)
{
    if (!vk) {
        std::printf("  libplacebo upload/readback: SKIP (Vulkan device unavailable)\n");
        return true;
    }
    pl_frame textureFrame{};
    pl_avframe_params params{};
    AVFrame *uploadFrame = av_frame_clone(mapped);
    if (!uploadFrame) {
        std::fprintf(stderr, "FAIL: libplacebo input clone\n");
        return false;
    }
    params.frame = uploadFrame;
    pl_tex importedTextures[4]{};
    params.tex = importedTextures;
    const auto destroyTextures = [&]() {
        for (pl_tex &texture : importedTextures)
            pl_tex_destroy(vk->gpu, &texture);
    };
    if (!pl_map_avframe_ex(vk->gpu, &textureFrame, &params)) {
        std::printf("  libplacebo upload/readback: FAIL (pl_map_avframe_ex rejected mapped frame)\n");
        av_frame_free(&uploadFrame);
        destroyTextures();
        return false;
    }
    av_frame_unref(mapped);
    av_frame_free(&uploadFrame);
    // Borrowed from textureFrame; only pl_unmap_avframe may release it.
    const AVFrame *placeboRetained = pl_get_mapped_avframe(&textureFrame);
    const bool retainedPixels = placeboRetained && equalPixels(placeboRetained, expected);
    std::printf("  libplacebo-retained AVFrame after caller refs released: %s\n",
        retainedPixels ? "SURVIVES (pixels match)" : "FAIL");
    if (!retainedPixels) {
        pl_unmap_avframe(vk->gpu, &textureFrame);
        destroyTextures();
        return false;
    }
    std::printf("  libplacebo mapped frame: planes=%d", textureFrame.num_planes);
    for (int i = 0; i < textureFrame.num_planes; ++i) {
        pl_tex texture = textureFrame.planes[i].texture;
        std::printf(" plane%d=%dx%d host_readable=%d blit_src=%d fmt=%s", i,
            texture ? texture->params.w : 0, texture ? texture->params.h : 0,
            texture ? texture->params.host_readable : 0, texture ? texture->params.blit_src : 0,
            texture && texture->params.format ? texture->params.format->name : "null");
    }
    std::printf("\n");
    // The AVFrame mapping path creates sampleable/blit-source upload textures,
    // not host-readable textures. Blit each exact-format plane to a host-readable
    // destination, then download raw plane bytes for a pixel-exact comparison.
    bool allPlanesMatch = textureFrame.num_planes == 2;
    for (int plane = 0; plane < textureFrame.num_planes; ++plane) {
        pl_tex source = textureFrame.planes[plane].texture;
        if (!source || !source->params.blit_src || !source->params.format) {
            std::printf("  plane%d cannot be blitted for readback\n", plane);
            allPlanesMatch = false;
            break;
        }
        pl_tex_params dstParams{};
        dstParams.w = source->params.w;
        dstParams.h = source->params.h;
        dstParams.format = source->params.format;
        dstParams.blit_dst = true;
        dstParams.host_readable = true;
        pl_tex destination = pl_tex_create(vk->gpu, &dstParams);
        if (!destination) {
            std::printf("  plane%d host-readable destination texture allocation failed\n", plane);
            allPlanesMatch = false;
            break;
        }
        pl_tex_blit_params blit{};
        blit.src = source;
        blit.dst = destination;
        pl_tex_blit(vk->gpu, &blit);
        const size_t rowBytes = static_cast<size_t>(destination->params.w) * destination->params.format->texel_size;
        const int expectedWidth = plane == 0 ? expected->width : (expected->width + 1) / 2;
        const size_t expectedBytes = static_cast<size_t>(expectedWidth) * (plane == 0 ? 1 : 2)
            * (expected->format == AV_PIX_FMT_P010LE ? 2 : 1);
        if (destination->params.w != expectedWidth || rowBytes != expectedBytes) {
            allPlanesMatch = false;
            pl_tex_destroy(vk->gpu, &destination);
            break;
        }
        std::vector<uint8_t> bytes(rowBytes * destination->params.h);
        pl_tex_transfer_params transfer{};
        transfer.tex = destination;
        transfer.ptr = bytes.data();
        transfer.row_pitch = rowBytes;
        transfer.depth_pitch = bytes.size();
        const bool downloaded = pl_tex_download(vk->gpu, &transfer);
        if (!downloaded) {
            std::printf("  plane%d pl_tex_download failed\n", plane);
            allPlanesMatch = false;
        } else {
            const int expectedRows = plane == 0 ? expected->height : (expected->height + 1) / 2;
            const size_t expectedRowBytes = rowBytes;
            bool equal = destination->params.h == expectedRows;
            for (int y = 0; equal && y < expectedRows; ++y) {
                equal = std::memcmp(bytes.data() + y * rowBytes,
                    expected->data[plane] + y * expected->linesize[plane], expectedRowBytes) == 0;
            }
            std::printf("  plane%d texture readback %dx%d (%s): %s\n", plane,
                destination->params.w, destination->params.h,
                destination->params.format->name, equal ? "MATCH" : "MISMATCH");
            allPlanesMatch = allPlanesMatch && equal;
        }
        pl_tex_destroy(vk->gpu, &destination);
    }
    pl_unmap_avframe(vk->gpu, &textureFrame);
    destroyTextures();
    std::printf("  libplacebo CPU plane upload + per-plane GPU texture readback: %s\n", allPlanesMatch ? "MATCH" : "MISMATCH/FAILED");
    return allPlanesMatch;
}

bool runFormat(AVBufferRef *device, pl_vulkan vk, AVPixelFormat swFormat)
{
    std::printf("\nFormat %s (%dx%d)\n", pixname(swFormat), kWidth, kHeight);
    AVBufferRef *framesRef = av_hwframe_ctx_alloc(device);
    if (!framesRef) {
        std::printf("  SKIP: av_hwframe_ctx_alloc failed\n");
        return false;
    }
    auto *frames = reinterpret_cast<AVHWFramesContext *>(framesRef->data);
    frames->format = AV_PIX_FMT_VIDEOTOOLBOX;
    frames->sw_format = swFormat;
    frames->width = kWidth;
    frames->height = kHeight;
    frames->initial_pool_size = 4;
    int err = av_hwframe_ctx_init(framesRef);
    if (err < 0) {
        char text[AV_ERROR_MAX_STRING_SIZE]{}; av_strerror(err, text, sizeof(text));
        std::printf("  SKIP: VideoToolbox frame context: %s (%d)\n", text, err);
        av_buffer_unref(&framesRef);
        return false;
    }

    AVFrame *input = makeSoftwareFrame(swFormat);
    AVFrame *hardware = av_frame_alloc();
    if (!hardware) { std::fprintf(stderr, "FAIL: hardware AVFrame alloc\n"); std::exit(2); }
    hardware->format = AV_PIX_FMT_VIDEOTOOLBOX;
    hardware->width = kWidth;
    hardware->height = kHeight;
    err = av_hwframe_get_buffer(framesRef, hardware, 0);
    if (err < 0) {
        char text[AV_ERROR_MAX_STRING_SIZE]{}; av_strerror(err, text, sizeof(text));
        std::printf("  SKIP: VideoToolbox hardware buffer: %s (%d)\n", text, err);
        av_frame_free(&hardware); av_frame_free(&input); av_buffer_unref(&framesRef); return false;
    }
    setProps(hardware, swFormat);
    err = av_hwframe_transfer_data(hardware, input, 0);
    if (err < 0) {
        char text[AV_ERROR_MAX_STRING_SIZE]{}; av_strerror(err, text, sizeof(text));
        std::printf("  SKIP: software-to-VideoToolbox upload unavailable: %s (%d)\n", text, err);
        av_frame_free(&hardware); av_frame_free(&input); av_buffer_unref(&framesRef); return false;
    }

    AVFrame *mapped = av_frame_alloc();
    AVFrame *transferred = av_frame_alloc();
    if (!mapped || !transferred) { std::fprintf(stderr, "FAIL: result AVFrame alloc\n"); std::exit(2); }
    if (!mapVideoToolboxFrameReadOnly(mapped, hardware)) {
        std::fprintf(stderr, "FAIL: production mapVideoToolboxFrameReadOnly() rejected a valid allocated VideoToolbox frame\n");
        std::exit(3);
    }
    err = av_hwframe_transfer_data(transferred, hardware, 0);
    check(err, "VideoToolbox-to-software transfer");
    check(av_frame_copy_props(transferred, hardware), "copy frame props to transfer output");
    printFrame("production helper map", mapped);
    printFrame("av_hwframe_transfer_data", transferred);
    const bool pixelsMatch = equalPixels(mapped, transferred);
    const bool metadataMatch = equalMetadata(mapped, transferred);
    if (swFormat == AV_PIX_FMT_P010LE) {
        const auto *cll = av_frame_get_side_data(mapped, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL);
        const auto *md = av_frame_get_side_data(mapped, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA);
        if (!cll || !md || reinterpret_cast<const AVContentLightMetadata *>(cll->data)->MaxCLL != 1000
            || reinterpret_cast<const AVContentLightMetadata *>(cll->data)->MaxFALL != 400) {
            std::fprintf(stderr, "FAIL: missing or invalid HDR metadata\n"); std::exit(3);
        }
    }
    std::printf("  map vs transfer: pixels=%s metadata=%s\n", pixelsMatch ? "MATCH" : "MISMATCH", metadataMatch ? "MATCH" : "MISMATCH");
    if (!pixelsMatch || !metadataMatch) { std::fprintf(stderr, "FAIL: map/transfer mismatch\n"); std::exit(3); }

    AVFrame *mappedClone = av_frame_clone(mapped);
    if (!mappedClone) { std::fprintf(stderr, "FAIL: map clone\n"); std::exit(2); }
    av_frame_free(&hardware);
    av_frame_free(&mapped);
    av_frame_free(&input);
    const bool survives = equalPixels(mappedClone, transferred);
    std::printf("  mapped clone after hardware source + original map freed: %s\n", survives ? "SURVIVES (pixels match)" : "FAIL");
    if (!survives) { std::fprintf(stderr, "FAIL: mapped clone pixels changed\n"); std::exit(3); }

    // Exercise libplacebo's retained source reference after the caller's last
    // mapped-frame references are released inside testPlacebo().
    const bool placeboOk = testPlacebo(vk, mappedClone, transferred);
    if (!placeboOk) {
        std::fprintf(stderr, "FAIL: libplacebo software upload / texture readback verification\n");
        gGpuReadbackFailure = true;
    }
    av_frame_free(&mappedClone);

    // Recreate one valid hardware frame; time only the map/transfer call.
    input = makeSoftwareFrame(swFormat);
    hardware = av_frame_alloc();
    hardware->format = AV_PIX_FMT_VIDEOTOOLBOX; hardware->width = kWidth; hardware->height = kHeight;
    check(av_hwframe_get_buffer(framesRef, hardware, 0), "benchmark hardware buffer");
    setProps(hardware, swFormat);
    check(av_hwframe_transfer_data(hardware, input, 0), "benchmark software-to-hardware upload");
    av_frame_free(&input);
    std::vector<double> mapTimes, transferTimes;
    mapTimes.reserve(kIterations); transferTimes.reserve(kIterations);
    for (int i = 0; i < kIterations; ++i) {
        AVFrame *out = av_frame_alloc();
        if (!out) { std::fprintf(stderr, "FAIL: map timing frame alloc\n"); std::exit(2); }
        const int64_t start = av_gettime_relative();
        const bool ok = mapVideoToolboxFrameReadOnly(out, hardware);
        if (!ok) { std::fprintf(stderr, "FAIL: production map failed during timing\n"); std::exit(3); }
        const int64_t elapsed = av_gettime_relative() - start;
        mapTimes.push_back(static_cast<double>(elapsed));
        av_frame_free(&out);
    }
    for (int i = 0; i < kIterations; ++i) {
        AVFrame *out = av_frame_alloc();
        if (!out) { std::fprintf(stderr, "FAIL: transfer timing frame alloc\n"); std::exit(2); }
        const int64_t start = av_gettime_relative();
        check(av_hwframe_transfer_data(out, hardware, 0), "benchmark hardware-to-software transfer");
        const int64_t elapsed = av_gettime_relative() - start;
        transferTimes.push_back(static_cast<double>(elapsed));
        av_frame_free(&out);
    }
    std::printf("  operation timing (CPU wall clock; excludes AVFrame alloc/free, GPU presentation, and end-to-end latency; transfer's internal pixel-buffer allocation is included):\n");
    reportStats("map call", mapTimes);
    reportStats("transfer call", transferTimes);
    av_frame_free(&hardware); av_frame_free(&transferred);
    av_buffer_unref(&framesRef);
    return true;
}
} // namespace

int main()
{
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    const unsigned version = avutil_version();
    std::printf("libavutil %u.%u.%u; production helper test; %d map/transfer iterations per format\n",
        AV_VERSION_MAJOR(version), AV_VERSION_MINOR(version), AV_VERSION_MICRO(version), kIterations);
    if (!testNegativeInputs())
        return 3;

    AVBufferRef *device = nullptr;
    int err = av_hwdevice_ctx_create(&device, AV_HWDEVICE_TYPE_VIDEOTOOLBOX, nullptr, nullptr, 0);
    if (err < 0) {
        char text[AV_ERROR_MAX_STRING_SIZE]{}; av_strerror(err, text, sizeof(text));
        std::printf("VideoToolbox device unavailable: %s (%d); no hardware results produced\n", text, err);
        return 77;
    }

    pl_log log = pl_log_create(PL_API_VER, &pl_log_default_params);
    pl_vulkan vk = pl_vulkan_create(log, &pl_vulkan_default_params);
    if (vk)
        std::printf("libplacebo Vulkan backend available; GPU upload + texture readback attempted\n");
    else
        std::printf("libplacebo Vulkan backend unavailable; optional GPU upload/readback skipped\n");

    const bool nv12Complete = runFormat(device, vk, AV_PIX_FMT_NV12);
    const bool p010Complete = runFormat(device, vk, AV_PIX_FMT_P010LE);
    const bool gpuUnavailable = !vk;
    if (vk) pl_vulkan_destroy(&vk);
    if (log) pl_log_destroy(&log);
    av_buffer_unref(&device);
    if (gpuUnavailable || !nv12Complete || !p010Complete) return 77;
    return gGpuReadbackFailure ? 3 : 0;
}
