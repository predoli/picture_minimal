#include "display_backend.hpp"

#include <string>

namespace frame {

void DisplayBackend::flush_cb(lv_disp_drv_t* drv, const lv_area_t* area, lv_color_t* pixels)
{
    static_cast<DisplayBackend*>(drv->user_data)->flush(drv, area, pixels);
}

void DisplayBackend::attach_lvgl(int width, int height)
{
    if (width <= 0 || height <= 0) {
        throw DisplayError(std::string("display backend '") + name() +
                           "' reported no usable geometry; is a panel connected?");
    }
    m_width = static_cast<lv_coord_t>(width);
    m_height = static_cast<lv_coord_t>(height);

    m_draw_pixels.resize(static_cast<size_t>(width) * static_cast<size_t>(height));
    lv_disp_draw_buf_init(&m_draw_buf, m_draw_pixels.data(), nullptr, m_draw_pixels.size());

    lv_disp_drv_init(&m_disp_drv);
    m_disp_drv.draw_buf = &m_draw_buf;
    m_disp_drv.flush_cb = flush_cb;
    m_disp_drv.user_data = this;
    m_disp_drv.hor_res = m_width;
    m_disp_drv.ver_res = m_height;
    m_disp_drv.full_refresh = 1; // one flush per refresh, matching the full-screen buffer

    if (lv_disp_drv_register(&m_disp_drv) == nullptr) {
        throw DisplayError("lv_disp_drv_register failed");
    }
}

} // namespace frame
