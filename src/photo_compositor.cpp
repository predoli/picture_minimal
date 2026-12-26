#include "photo_compositor.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace frame {

void copy_centred(const FrameImage& image, void* dst, std::size_t dst_pitch, int width, int height)
{
    constexpr std::size_t bpp = sizeof(lv_color_t);

    // The backend renders to the panel's exact geometry, so normally the copy
    // covers everything and both offsets are zero.
    const int copy_w = std::min(width, image.width());
    const int copy_h = std::min(height, image.height());
    const int dst_x = (width - copy_w) / 2;
    const int dst_y = (height - copy_h) / 2;
    const int src_x = (image.width() - copy_w) / 2;
    const int src_y = (image.height() - copy_h) / 2;

    const auto* src = static_cast<const std::uint8_t*>(image.pixels());
    auto* out = static_cast<std::uint8_t*>(dst);
    const std::size_t row_bytes = static_cast<std::size_t>(width) * bpp;
    const std::size_t left = static_cast<std::size_t>(dst_x) * bpp;
    const std::size_t middle = static_cast<std::size_t>(copy_w) * bpp;

    for (int y = 0; y < height; ++y, out += dst_pitch) {
        if (y < dst_y || y >= dst_y + copy_h) {
            std::memset(out, 0, row_bytes);
            continue;
        }
        const std::uint8_t* row = src +
                                  static_cast<std::size_t>(y - dst_y + src_y) * image.stride() +
                                  static_cast<std::size_t>(src_x) * bpp;
        std::memset(out, 0, left);
        std::memcpy(out + left, row, middle);
        std::memset(out + left + middle, 0, row_bytes - left - middle);
    }
}

} // namespace frame
