#include "display_backend.hpp"

#include "display/fbdev.h"

namespace frame {
namespace {

/** Legacy framebuffer. It has no layers, so LVGL does all the blending. */
class FbdevDisplay final : public DisplayBackend {
public:
    FbdevDisplay()
    {
        fbdev_init();
        uint32_t width = 0;
        uint32_t height = 0;
        fbdev_get_sizes(&width, &height, nullptr);
        attach_lvgl(static_cast<int>(width), static_cast<int>(height));
    }

    const char* name() const noexcept override { return "fbdev"; }

private:
    void flush(lv_disp_drv_t* drv, const lv_area_t* area, lv_color_t* pixels) override
    {
        fbdev_flush(drv, area, pixels);
    }
};

} // namespace

std::unique_ptr<DisplayBackend> DisplayBackend::create()
{
    return std::make_unique<FbdevDisplay>();
}

} // namespace frame
