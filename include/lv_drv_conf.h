/**
 * @file lv_drv_conf.h
 * Configuration for lv_drivers (libs/lv_drivers).
 *
 * Only the fbdev backend still uses lv_drivers. The DRM and SDL backends are our
 * own (src/display_drm.cpp, src/display_sdl.cpp), because lv_drivers offers no
 * access to hardware layers.
 */

#ifndef LV_DRV_CONF_H
#define LV_DRV_CONF_H

#include "lv_conf.h"

#define USE_FBDEV 1
#define FBDEV_PATH "/dev/fb0"

/*====================
   UNUSED DRIVERS
 *====================*/

/* The frame has no input device: no touch, no mouse, no keypad. Everything the
 * user controls happens in Nextcloud, not on the frame. */
#define USE_MONITOR 0
#define USE_DRM 0
#define USE_SDL 0
#define USE_SDL_GPU 0
#define USE_WAYLAND 0
#define USE_XKB 0
#define USE_EVDEV 0
#define USE_LIBINPUT 0

#endif /*LV_DRV_CONF_H*/
