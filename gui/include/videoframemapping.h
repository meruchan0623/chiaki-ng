#pragma once

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
}

// Expose VideoToolbox's CPU-readable planes without the extra pixel copy in
// av_hwframe_transfer_data(). FFmpeg retains and locks the source surface until
// the last mapped-frame reference is released, including asynchronous uploads.
// This still requires a GPU upload; it is not native Metal zero-copy rendering.
inline bool mapVideoToolboxFrameReadOnly(AVFrame *destination, const AVFrame *source)
{
    if (!destination || !source || source->format != AV_PIX_FMT_VIDEOTOOLBOX
        || !source->hw_frames_ctx)
        return false;

    if (av_hwframe_map(destination, source, AV_HWFRAME_MAP_READ) < 0) {
        av_frame_unref(destination);
        return false;
    }

    const bool supported = destination->format == AV_PIX_FMT_NV12
        || destination->format == AV_PIX_FMT_P010LE;
    const int bytes_per_pixel = destination->format == AV_PIX_FMT_P010LE ? 2 : 1;
    if (!supported || !destination->data[0] || !destination->data[1]
        || destination->linesize[0] < source->width * bytes_per_pixel
        || destination->linesize[1] < ((source->width + 1) / 2) * 2 * bytes_per_pixel
        || destination->width != source->width
        || destination->height != source->height) {
        av_frame_unref(destination);
        return false;
    }
    return true;
}
