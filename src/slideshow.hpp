#pragma once

#include "frame_image.hpp"

#include <cstdint>
#include <memory>

namespace frame {

class PhotoCompositor;

/**
 * Cross-fades between photos.
 *
 * Everything here runs on the main thread, the one calling lv_timer_handler().
 * Network and disk work lives on IpcClient's worker thread and never touches
 * LVGL or the display, so no locking is needed.
 */
class Slideshow {
public:
    /** Fades in hardware if given a compositor, otherwise through LVGL. */
    static std::unique_ptr<Slideshow> create(PhotoCompositor* compositor);

    virtual ~Slideshow() = default;

    Slideshow(const Slideshow&) = delete;
    Slideshow& operator=(const Slideshow&) = delete;

    /** Fade to a new image, taking ownership of its mapping. */
    virtual void show(std::unique_ptr<FrameImage> image, uint32_t fade_ms) = 0;

    /** Hide the photos, e.g. while the pairing screen is up. */
    virtual void set_visible(bool visible) = 0;

    /** Advance a running fade. Call on every pass of the main loop. */
    virtual void tick() = 0;

    virtual bool fading() const noexcept = 0;

protected:
    Slideshow() = default;
};

} // namespace frame
