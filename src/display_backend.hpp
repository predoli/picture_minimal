#pragma once

#include <lvgl.h>

#include <memory>
#include <stdexcept>
#include <vector>

namespace frame {

class PhotoCompositor;

/**
 * The panel, or the window standing in for it.
 *
 * Every backend gives LVGL a screen to draw on. A backend may also offer a
 * PhotoCompositor, which cross-fades photos in hardware; without one, photos
 * are drawn and blended by LVGL on the CPU.
 *
 * Exactly one implementation is compiled in, chosen by the CMake option
 * FRAME_DISPLAY: display_drm.cpp on the Pi, display_sdl.cpp on the development
 * Mac, display_fbdev.cpp as a plain fallback. Each defines create().
 */
class DisplayBackend {
public:
    /** Open the display. Throws DisplayError. */
    static std::unique_ptr<DisplayBackend> create();

    virtual ~DisplayBackend() = default;

    DisplayBackend(const DisplayBackend&) = delete;
    DisplayBackend& operator=(const DisplayBackend&) = delete;

    lv_coord_t width() const noexcept { return m_width; }
    lv_coord_t height() const noexcept { return m_height; }

    /** Human-readable backend name, for logs. */
    virtual const char* name() const noexcept = 0;

    /** Hardware photo blending, or nullptr if this display cannot do it. */
    virtual PhotoCompositor* compositor() noexcept { return nullptr; }

    /** Handle window events. Returns false once the user asked to quit. */
    virtual bool pump_events() { return true; }

protected:
    DisplayBackend() = default;

    /** Register with LVGL. Call once, when the geometry is known. */
    void attach_lvgl(int width, int height);

    /** Show LVGL's rendered pixels; must end in lv_disp_flush_ready(). */
    virtual void flush(lv_disp_drv_t* drv, const lv_area_t* area, lv_color_t* pixels) = 0;

private:
    static void flush_cb(lv_disp_drv_t* drv, const lv_area_t* area, lv_color_t* pixels);

    lv_coord_t m_width{0};
    lv_coord_t m_height{0};

    // One full-screen buffer, so each refresh is a single flush covering the
    // whole panel. Backends rely on that: they never see a partial area.
    //
    // The driver and draw buffer structs must outlive the display, so they are
    // members rather than locals.
    std::vector<lv_color_t> m_draw_pixels;
    lv_disp_draw_buf_t m_draw_buf{};
    lv_disp_drv_t m_disp_drv{};
};

/** Thrown when the panel cannot be opened or reports no usable geometry. */
class DisplayError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

} // namespace frame
