#pragma once

#include "frame_image.hpp"

#include <cstddef>

namespace frame {

/**
 * Two full-screen photo layers blended by hardware instead of by LVGL.
 *
 * On the Pi these are KMS planes, mixed by the display controller during
 * scanout; on the Mac they are GPU textures. Either way a photo is copied once,
 * and each step of a cross-fade changes only one opacity value.
 *
 * LVGL's own output (the pairing and message screens) is a third picture. It is
 * what the panel shows until the first load(), and again after show_ui().
 */
class PhotoCompositor {
public:
    enum class Result {
        shown,  // accepted; will be on screen at the next refresh
        busy,   // the previous step has not reached the screen yet; try again
        failed, // the hardware refused; the caller should cut instead of fading
    };

    virtual ~PhotoCompositor() = default;

    /**
     * Copy a photo into the hidden incoming layer and stop showing LVGL output.
     * The image may be released as soon as this returns.
     */
    virtual void load(const FrameImage& image) = 0;

    /** Show the incoming layer over the current picture. Never waits on the Pi. */
    virtual Result blend(float opacity) = 0;

    /** Make the incoming layer the current picture, ending the fade. */
    virtual void promote() = 0;

    /** Show LVGL output again, starting with LVGL's next flush. */
    virtual void show_ui() = 0;
};

/**
 * Copy a photo to the middle of a width x height RGB565 surface, painting any
 * border black. Writes every pixel in order and never reads the destination,
 * which matters because DRM buffers are uncached.
 */
void copy_centred(const FrameImage& image, void* dst, std::size_t dst_pitch, int width, int height);

} // namespace frame
