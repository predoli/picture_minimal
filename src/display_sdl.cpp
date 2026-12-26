#include "display_backend.hpp"
#include "photo_compositor.hpp"

#include <SDL.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <string>

namespace frame {
namespace {

[[noreturn]] void fail(const char* what)
{
    throw DisplayError(std::string{what} + ": " + SDL_GetError());
}

template <typename T, void (*Destroy)(T*)>
struct SdlDeleter {
    void operator()(T* object) const noexcept { Destroy(object); }
};
using WindowPtr = std::unique_ptr<SDL_Window, SdlDeleter<SDL_Window, SDL_DestroyWindow>>;
using RendererPtr = std::unique_ptr<SDL_Renderer, SdlDeleter<SDL_Renderer, SDL_DestroyRenderer>>;
using TexturePtr = std::unique_ptr<SDL_Texture, SdlDeleter<SDL_Texture, SDL_DestroyTexture>>;

/** Declared first in SdlDisplay so that SDL_Quit() runs after everything else. */
struct SdlSession {
    SdlSession()
    {
        if (SDL_Init(SDL_INIT_VIDEO) != 0) {
            fail("SDL_Init");
        }
    }
    ~SdlSession() { SDL_Quit(); }
    SdlSession(const SdlSession&) = delete;
    SdlSession& operator=(const SdlSession&) = delete;
};

/**
 * A window that behaves like the frame's panel.
 *
 * Textures play the part the KMS planes play on the Pi, layer for layer, so the
 * slideshow code exercised here is the code that runs on the frame.
 */
class SdlDisplay final : public DisplayBackend, public PhotoCompositor {
public:
    SdlDisplay()
    {
        m_window.reset(SDL_CreateWindow("Picture frame", SDL_WINDOWPOS_CENTERED,
                                        SDL_WINDOWPOS_CENTERED, kWidth, kHeight, 0));
        if (m_window == nullptr) {
            fail("SDL_CreateWindow");
        }
        m_renderer.reset(SDL_CreateRenderer(m_window.get(), -1, SDL_RENDERER_PRESENTVSYNC));
        if (m_renderer == nullptr) {
            fail("SDL_CreateRenderer");
        }
        SDL_RendererInfo info{};
        if (SDL_GetRendererInfo(m_renderer.get(), &info) == 0) {
            std::cout << "[sdl] using the '" << info.name << "' renderer\n";
        }

        m_ui = create_texture();
        m_current = create_texture();
        m_incoming = create_texture();
        attach_lvgl(kWidth, kHeight);
    }

    const char* name() const noexcept override { return "sdl"; }
    PhotoCompositor* compositor() noexcept override { return this; }

    bool pump_events() override
    {
        SDL_Event event;
        while (SDL_PollEvent(&event) != 0) {
            if (event.type == SDL_QUIT) {
                return false;
            }
            if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_EXPOSED) {
                present();
            }
        }
        return true;
    }

    void load(const FrameImage& image) override
    {
        void* pixels = nullptr;
        int pitch = 0;
        if (SDL_LockTexture(m_incoming.get(), nullptr, &pixels, &pitch) != 0) {
            std::cerr << "[sdl] cannot upload a photo: " << SDL_GetError() << '\n';
            return;
        }
        copy_centred(image, pixels, static_cast<std::size_t>(pitch), kWidth, kHeight);
        SDL_UnlockTexture(m_incoming.get());
        m_ui_active = false;
        m_opacity = 0.0F;
    }

    Result blend(float opacity) override
    {
        m_opacity = std::clamp(opacity, 0.0F, 1.0F);
        return present() ? Result::shown : Result::failed;
    }

    void promote() override
    {
        std::swap(m_current, m_incoming);
        m_base_is_ui = false;
        m_opacity = 0.0F;
        present();
    }

    void show_ui() override { m_ui_active = true; }

private:
    static constexpr int kWidth = FRAME_SDL_WIDTH;
    static constexpr int kHeight = FRAME_SDL_HEIGHT;

    TexturePtr create_texture()
    {
        TexturePtr texture{SDL_CreateTexture(m_renderer.get(), SDL_PIXELFORMAT_RGB565,
                                             SDL_TEXTUREACCESS_STREAMING, kWidth, kHeight)};
        if (texture == nullptr) {
            fail("SDL_CreateTexture");
        }
        return texture;
    }

    void flush(lv_disp_drv_t* drv, const lv_area_t* area, lv_color_t* pixels) override
    {
        if (m_ui_active) {
            const SDL_Rect rect{area->x1, area->y1, lv_area_get_width(area),
                                lv_area_get_height(area)};
            SDL_UpdateTexture(m_ui.get(), &rect, pixels,
                              rect.w * static_cast<int>(sizeof(lv_color_t)));
            m_ui_drawn = true;
            m_base_is_ui = true;
            m_opacity = 0.0F;
            present();
        }
        lv_disp_flush_ready(drv);
    }

    bool present()
    {
        SDL_Renderer* renderer = m_renderer.get();
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, SDL_ALPHA_OPAQUE);
        bool ok = SDL_RenderClear(renderer) == 0;
        if (!m_base_is_ui || m_ui_drawn) {
            SDL_Texture* base = m_base_is_ui ? m_ui.get() : m_current.get();
            ok = SDL_SetTextureBlendMode(base, SDL_BLENDMODE_NONE) == 0 && ok;
            ok = SDL_RenderCopy(renderer, base, nullptr, nullptr) == 0 && ok;
        }
        if (m_opacity > 0.0F) {
            const auto alpha = static_cast<Uint8>(std::lround(m_opacity * 255.0F));
            ok = SDL_SetTextureBlendMode(m_incoming.get(), SDL_BLENDMODE_BLEND) == 0 && ok;
            ok = SDL_SetTextureAlphaMod(m_incoming.get(), alpha) == 0 && ok;
            ok = SDL_RenderCopy(renderer, m_incoming.get(), nullptr, nullptr) == 0 && ok;
        }
        SDL_RenderPresent(renderer);
        if (!ok) {
            std::cerr << "[sdl] rendering failed: " << SDL_GetError() << '\n';
        }
        return ok;
    }

    SdlSession m_session;
    WindowPtr m_window;
    RendererPtr m_renderer;
    TexturePtr m_ui;
    TexturePtr m_current;
    TexturePtr m_incoming;

    bool m_ui_active{true};  // LVGL flushes go to the window
    bool m_ui_drawn{false};  // m_ui holds something worth showing
    bool m_base_is_ui{true}; // the bottom layer is m_ui rather than m_current
    float m_opacity{0.0F};   // of m_incoming, on top
};

} // namespace

std::unique_ptr<DisplayBackend> DisplayBackend::create()
{
    return std::make_unique<SdlDisplay>();
}

} // namespace frame
