#include "display_backend.hpp"
#include "photo_compositor.hpp"

#include <drm_fourcc.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <map>
#include <optional>
#include <poll.h>
#include <string>
#include <sys/mman.h>
#include <unistd.h>

static_assert(LV_COLOR_DEPTH == 16, "the DRM backend scans out RGB565");

namespace frame {
namespace {

constexpr std::uint32_t kFormat = DRM_FORMAT_RGB565;
constexpr std::uint64_t kOpaque = 0xffff; // the "alpha" plane property is 16-bit
constexpr int kFlipTimeoutMs = 1000;

std::string errno_text(const std::string& what)
{
    return what + ": " + std::strerror(errno);
}

template <typename T, void (*Free)(T*)>
struct DrmDeleter {
    void operator()(T* object) const noexcept { Free(object); }
};
template <typename T, void (*Free)(T*)>
using DrmPtr = std::unique_ptr<T, DrmDeleter<T, Free>>;

using ResourcesPtr = DrmPtr<drmModeRes, drmModeFreeResources>;
using ConnectorPtr = DrmPtr<drmModeConnector, drmModeFreeConnector>;
using EncoderPtr = DrmPtr<drmModeEncoder, drmModeFreeEncoder>;
using PlaneResPtr = DrmPtr<drmModePlaneRes, drmModeFreePlaneResources>;
using PlanePtr = DrmPtr<drmModePlane, drmModeFreePlane>;
using PropertiesPtr = DrmPtr<drmModeObjectProperties, drmModeFreeObjectProperties>;
using PropertyPtr = DrmPtr<drmModePropertyRes, drmModeFreeProperty>;
using RequestPtr = DrmPtr<drmModeAtomicReq, drmModeAtomicFree>;

/** Closing the descriptor also releases every buffer and mode blob on it. */
class Fd {
public:
    Fd() = default;
    ~Fd()
    {
        if (m_fd >= 0) {
            ::close(m_fd);
        }
    }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;

    void open(const std::string& path)
    {
        m_fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
        if (m_fd < 0) {
            throw DisplayError(errno_text("open " + path));
        }
    }
    operator int() const noexcept { return m_fd; }

private:
    int m_fd{-1};
};

struct Property {
    std::uint32_t id{0};
    std::uint64_t value{0};
    std::uint64_t max{0}; // range properties only
    bool immutable{false};
};

/** A CRTC, connector or plane together with its named properties. */
struct Object {
    std::uint32_t id{0};
    std::map<std::string, Property> properties;

    const Property* find(const std::string& name) const
    {
        const auto it = properties.find(name);
        return it == properties.end() ? nullptr : &it->second;
    }
};

Object load_object(int fd, std::uint32_t id, std::uint32_t type)
{
    Object object;
    object.id = id;
    const PropertiesPtr list{drmModeObjectGetProperties(fd, id, type)};
    if (list == nullptr) {
        throw DisplayError(errno_text("drmModeObjectGetProperties"));
    }
    for (std::uint32_t i = 0; i < list->count_props; ++i) {
        const PropertyPtr info{drmModeGetProperty(fd, list->props[i])};
        if (info == nullptr) {
            continue;
        }
        Property property;
        property.id = info->prop_id;
        property.value = list->prop_values[i];
        property.immutable = (info->flags & DRM_MODE_PROP_IMMUTABLE) != 0;
        if ((info->flags & DRM_MODE_PROP_RANGE) != 0 && info->count_values >= 2) {
            property.max = info->values[1];
        }
        object.properties.emplace(info->name, property);
    }
    return object;
}

/** A CPU-writable scanout buffer. The kernel frees it when the fd is closed. */
struct Buffer {
    std::uint32_t fb{0};
    std::uint32_t pitch{0};
    std::size_t size{0};
    std::uint8_t* map{nullptr};

    Buffer() = default;
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;
    ~Buffer()
    {
        if (map != nullptr) {
            ::munmap(map, size);
        }
    }

    bool allocate(int fd, std::uint32_t width, std::uint32_t height)
    {
        drm_mode_create_dumb create{};
        create.width = width;
        create.height = height;
        create.bpp = LV_COLOR_DEPTH;
        if (drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &create) != 0) {
            return false;
        }
        drm_mode_map_dumb request{};
        request.handle = create.handle;
        if (drmIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &request) != 0) {
            return false;
        }
        void* mapped = ::mmap(nullptr, create.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
                              static_cast<off_t>(request.offset));
        if (mapped == MAP_FAILED) {
            return false;
        }
        map = static_cast<std::uint8_t*>(mapped);
        size = create.size;
        pitch = create.pitch;
        std::memset(map, 0, size); // black

        const std::uint32_t handles[4] = {create.handle};
        const std::uint32_t pitches[4] = {pitch};
        const std::uint32_t offsets[4] = {};
        return drmModeAddFB2(fd, width, height, kFormat, handles, pitches, offsets, &fb, 0) == 0;
    }
};

/**
 * The Pi's panel, driven through KMS planes.
 *
 * The bottom plane shows the current picture: a photo, or LVGL's output. During
 * a fade the top plane shows the incoming photo, and the display controller
 * mixes the two while scanning out, so a fade step costs one small ioctl and
 * touches no pixels. When the fade ends, the incoming buffer moves to the bottom
 * plane and the top plane is switched off, in one atomic step.
 *
 * Whether the driver accepts two full-screen planes at this resolution is asked
 * once at startup. If not, compositor() returns nullptr and LVGL does the fades.
 */
class DrmDisplay final : public DisplayBackend, public PhotoCompositor {
public:
    DrmDisplay()
    {
        const char* card = std::getenv("DRM_CARD");
        const std::string path = (card != nullptr && *card != '\0') ? card : "/dev/dri/card0";
        m_fd.open(path);
        if (drmSetClientCap(m_fd, DRM_CLIENT_CAP_ATOMIC, 1) != 0) {
            throw DisplayError(errno_text(path + " has no atomic modesetting"));
        }

        pick_output();
        pick_planes();

        for (Buffer& buffer : m_ui_buffers) {
            if (!buffer.allocate(m_fd, m_mode.hdisplay, m_mode.vdisplay)) {
                throw DisplayError(errno_text("allocating a scanout buffer"));
            }
        }
        m_base = &m_ui_buffers[0];
        m_can_blend = probe_blending();

        std::cout << "[drm] " << path << ": " << m_mode.hdisplay << "x" << m_mode.vdisplay << " at "
                  << m_mode.vrefresh << " Hz, connector " << m_connector.id << ", crtc "
                  << m_crtc.id << ", plane " << m_bottom.id << '\n';
        attach_lvgl(m_mode.hdisplay, m_mode.vdisplay);
    }

    const char* name() const noexcept override { return "drm"; }
    PhotoCompositor* compositor() noexcept override { return m_can_blend ? this : nullptr; }

    void load(const FrameImage& image) override
    {
        m_ui_active = false;
        wait_for_flip();
        if (m_top != nullptr) {
            // A fade was abandoned halfway; free its buffer before reusing it.
            show(m_base, nullptr, 0);
            wait_for_flip();
        }
        m_incoming = &free_buffer(m_photo_buffers);
        copy_centred(image, m_incoming->map, m_incoming->pitch, width(), height());
    }

    Result blend(float opacity) override
    {
        if (flip_pending()) {
            return Result::busy;
        }
        const auto alpha = static_cast<std::uint64_t>(
            std::lround(std::clamp(opacity, 0.0F, 1.0F) * static_cast<float>(kOpaque)));
        return show(m_base, m_incoming, alpha) ? Result::shown : Result::failed;
    }

    void promote() override
    {
        wait_for_flip();
        show(m_incoming, nullptr, 0);
    }

    void show_ui() override { m_ui_active = true; }

private:
    using BufferPair = std::array<Buffer, 2>;

    void pick_output()
    {
        const ResourcesPtr resources{drmModeGetResources(m_fd)};
        if (resources == nullptr) {
            throw DisplayError(errno_text("drmModeGetResources"));
        }

        ConnectorPtr connector;
        for (int i = 0; i < resources->count_connectors && connector == nullptr; ++i) {
            ConnectorPtr candidate{drmModeGetConnector(m_fd, resources->connectors[i])};
            if (candidate != nullptr && candidate->connection == DRM_MODE_CONNECTED &&
                candidate->count_modes > 0) {
                connector = std::move(candidate);
            }
        }
        if (connector == nullptr) {
            throw DisplayError("no connected display found; is a panel connected?");
        }
        m_mode = connector->modes[0]; // the kernel lists the preferred mode first

        const std::optional<int> index = pick_crtc(*resources, *connector);
        if (!index) {
            throw DisplayError("no CRTC can drive the connected display");
        }
        m_crtc_index = *index;
        m_crtc = load_object(m_fd, resources->crtcs[*index], DRM_MODE_OBJECT_CRTC);
        m_connector = load_object(m_fd, connector->connector_id, DRM_MODE_OBJECT_CONNECTOR);

        if (drmModeCreatePropertyBlob(m_fd, &m_mode, sizeof(m_mode), &m_mode_blob) != 0) {
            throw DisplayError(errno_text("drmModeCreatePropertyBlob"));
        }
    }

    /** The CRTC already driving this connector, else the first that could. */
    std::optional<int> pick_crtc(const drmModeRes& resources, const drmModeConnector& connector) const
    {
        const EncoderPtr active{drmModeGetEncoder(m_fd, connector.encoder_id)};
        if (active != nullptr) {
            for (int i = 0; i < resources.count_crtcs; ++i) {
                if (resources.crtcs[i] == active->crtc_id) {
                    return i;
                }
            }
        }
        for (int e = 0; e < connector.count_encoders; ++e) {
            const EncoderPtr encoder{drmModeGetEncoder(m_fd, connector.encoders[e])};
            for (int i = 0; encoder != nullptr && i < resources.count_crtcs; ++i) {
                if ((encoder->possible_crtcs & (1U << i)) != 0) {
                    return i;
                }
            }
        }
        return std::nullopt;
    }

    void pick_planes()
    {
        const PlaneResPtr planes{drmModeGetPlaneResources(m_fd)};
        if (planes == nullptr) {
            throw DisplayError(errno_text("drmModeGetPlaneResources"));
        }
        for (std::uint32_t i = 0; i < planes->count_planes; ++i) {
            const PlanePtr plane{drmModeGetPlane(m_fd, planes->planes[i])};
            if (plane == nullptr || (plane->possible_crtcs & (1U << m_crtc_index)) == 0 ||
                std::find(plane->formats, plane->formats + plane->count_formats, kFormat) ==
                    plane->formats + plane->count_formats) {
                continue;
            }
            Object object = load_object(m_fd, plane->plane_id, DRM_MODE_OBJECT_PLANE);
            const Property* type = object.find("type");
            if (type == nullptr) {
                continue;
            }
            if (type->value == DRM_PLANE_TYPE_PRIMARY && m_bottom.id == 0) {
                m_bottom = std::move(object);
            } else if (type->value == DRM_PLANE_TYPE_OVERLAY && m_top_plane.id == 0 &&
                       object.find("alpha") != nullptr) {
                m_top_plane = std::move(object);
            }
        }
        if (m_bottom.id == 0) {
            throw DisplayError("no primary plane supports RGB565");
        }
    }

    /** Ask the driver, without touching the screen, whether it can do a fade. */
    bool probe_blending()
    {
        const auto unavailable = [](const std::string& why) {
            std::cout << "[drm] hardware cross-fades unavailable: " << why << '\n';
            return false;
        };
        if (m_top_plane.id == 0) {
            return unavailable("no RGB565 overlay plane with an alpha property");
        }
        if (!order_planes()) {
            return unavailable("the overlay plane cannot be placed above the primary plane");
        }
        for (Buffer& buffer : m_photo_buffers) {
            if (!buffer.allocate(m_fd, m_mode.hdisplay, m_mode.vdisplay)) {
                return unavailable(errno_text("allocating photo buffers"));
            }
        }
        if (commit(&m_photo_buffers[0], &m_photo_buffers[1], kOpaque / 2,
                   DRM_MODE_ATOMIC_TEST_ONLY | DRM_MODE_ATOMIC_ALLOW_MODESET) != 0) {
            return unavailable(errno_text("the driver rejected two full-screen planes"));
        }
        std::cout << "[drm] hardware cross-fades available, using overlay plane " << m_top_plane.id
                  << '\n';
        return true;
    }

    /** Work out the zpos values that put the top plane above the bottom one. */
    bool order_planes()
    {
        const Property* bottom = m_bottom.find("zpos");
        const Property* top = m_top_plane.find("zpos");
        if (bottom == nullptr || top == nullptr) {
            return true; // without zpos, overlays sit above the primary plane
        }
        if (top->value > bottom->value) {
            return true;
        }
        if (top->immutable || top->max <= bottom->value) {
            return false;
        }
        m_top_zpos = bottom->value + 1;
        return true;
    }

    static void add(drmModeAtomicReq* request, const Object& object, const char* name,
                    std::uint64_t value, bool& ok)
    {
        const Property* property = object.find(name);
        if (property == nullptr ||
            drmModeAtomicAddProperty(request, object.id, property->id, value) < 0) {
            std::cerr << "[drm] cannot set " << name << " on object " << object.id << '\n';
            ok = false;
        }
    }

    void add_plane(drmModeAtomicReq* request, const Object& plane, const Buffer* buffer,
                   std::uint64_t alpha, bool& ok) const
    {
        const bool on = buffer != nullptr;
        add(request, plane, "FB_ID", on ? buffer->fb : 0, ok);
        add(request, plane, "CRTC_ID", on ? m_crtc.id : 0, ok);
        if (!on) {
            return;
        }
        const std::uint64_t w = m_mode.hdisplay;
        const std::uint64_t h = m_mode.vdisplay;
        add(request, plane, "SRC_X", 0, ok);
        add(request, plane, "SRC_Y", 0, ok);
        add(request, plane, "SRC_W", w << 16, ok); // 16.16 fixed point
        add(request, plane, "SRC_H", h << 16, ok);
        add(request, plane, "CRTC_X", 0, ok);
        add(request, plane, "CRTC_Y", 0, ok);
        add(request, plane, "CRTC_W", w, ok);
        add(request, plane, "CRTC_H", h, ok);
        if (plane.find("alpha") != nullptr) {
            add(request, plane, "alpha", alpha, ok);
        }
    }

    /** Submit the complete display state. Returns 0, or -1 with errno set. */
    int commit(const Buffer* base, const Buffer* top, std::uint64_t alpha, std::uint32_t flags)
    {
        const RequestPtr request{drmModeAtomicAlloc()};
        if (request == nullptr) {
            errno = ENOMEM;
            return -1;
        }
        bool ok = true;
        if ((flags & DRM_MODE_ATOMIC_ALLOW_MODESET) != 0) {
            add(request.get(), m_connector, "CRTC_ID", m_crtc.id, ok);
            add(request.get(), m_crtc, "MODE_ID", m_mode_blob, ok);
            add(request.get(), m_crtc, "ACTIVE", 1, ok);
        }
        add_plane(request.get(), m_bottom, base, kOpaque, ok);
        if (m_top_plane.id != 0) {
            add_plane(request.get(), m_top_plane, top, alpha, ok);
            if (top != nullptr && m_top_zpos) {
                add(request.get(), m_top_plane, "zpos", *m_top_zpos, ok);
            }
        }
        if (!ok) {
            errno = EINVAL;
            return -1;
        }
        return drmModeAtomicCommit(m_fd, request.get(), flags, this) == 0 ? 0 : -1;
    }

    /** Queue a picture for the next refresh. No flip may be pending. */
    bool show(const Buffer* base, const Buffer* top, std::uint64_t alpha)
    {
        // The first commit sets the video mode and may block; later ones only
        // take effect at the next refresh and return at once.
        const std::uint32_t flags =
            DRM_MODE_PAGE_FLIP_EVENT |
            (m_mode_set ? DRM_MODE_ATOMIC_NONBLOCK : DRM_MODE_ATOMIC_ALLOW_MODESET);
        if (commit(base, top, alpha, flags) != 0) {
            if (!m_commit_failing) {
                std::cerr << "[drm] " << errno_text("updating the display failed") << '\n';
                m_commit_failing = true;
            }
            return false;
        }
        if (m_commit_failing) {
            std::cout << "[drm] display updates are working again\n";
            m_commit_failing = false;
        }
        m_mode_set = true;
        m_flip_pending = true;
        m_base = base;
        m_top = top;
        return true;
    }

    static void on_flip(int, unsigned, unsigned, unsigned, void* self)
    {
        static_cast<DrmDisplay*>(self)->m_flip_pending = false;
    }

    /** Handle completion events, waiting up to timeout_ms for one to arrive. */
    void read_events(int timeout_ms)
    {
        pollfd descriptor{m_fd, POLLIN, 0};
        if (::poll(&descriptor, 1, timeout_ms) > 0 && (descriptor.revents & POLLIN) != 0) {
            drmEventContext context{};
            context.version = 2;
            context.page_flip_handler = on_flip;
            drmHandleEvent(m_fd, &context);
        }
    }

    bool flip_pending()
    {
        if (m_flip_pending) {
            read_events(0);
        }
        return m_flip_pending;
    }

    /** After this, only m_base and m_top are being scanned out. */
    void wait_for_flip()
    {
        if (!m_flip_pending) {
            return;
        }
        read_events(kFlipTimeoutMs);
        if (m_flip_pending) {
            std::cerr << "[drm] no refresh from the display within " << kFlipTimeoutMs
                      << " ms; carrying on\n";
            m_flip_pending = false;
        }
    }

    Buffer& free_buffer(BufferPair& pair) const { return m_base == &pair[0] ? pair[1] : pair[0]; }

    void flush(lv_disp_drv_t* drv, const lv_area_t*, lv_color_t* pixels) override
    {
        // LVGL keeps redrawing its hidden screen while photos are up; ignore it.
        if (m_ui_active) {
            wait_for_flip();
            Buffer& buffer = free_buffer(m_ui_buffers);
            const std::size_t row = static_cast<std::size_t>(width()) * sizeof(lv_color_t);
            const auto* src = reinterpret_cast<const std::uint8_t*>(pixels);
            for (int y = 0; y < height(); ++y) {
                std::memcpy(buffer.map + static_cast<std::size_t>(y) * buffer.pitch, src, row);
                src += row;
            }
            show(&buffer, nullptr, 0);
        }
        lv_disp_flush_ready(drv);
    }

    Fd m_fd;
    drmModeModeInfo m_mode{};
    std::uint32_t m_mode_blob{0};
    int m_crtc_index{0};
    Object m_connector;
    Object m_crtc;
    Object m_bottom;
    Object m_top_plane;
    std::optional<std::uint64_t> m_top_zpos;

    BufferPair m_ui_buffers;
    BufferPair m_photo_buffers;
    const Buffer* m_base{nullptr}; // on the bottom plane
    const Buffer* m_top{nullptr};  // on the top plane, or nullptr if it is off
    Buffer* m_incoming{nullptr};   // the photo passed to the last load()

    bool m_can_blend{false};
    bool m_ui_active{true};
    bool m_mode_set{false};
    bool m_flip_pending{false};
    bool m_commit_failing{false};
};

} // namespace

std::unique_ptr<DisplayBackend> DisplayBackend::create()
{
    return std::make_unique<DrmDisplay>();
}

} // namespace frame
