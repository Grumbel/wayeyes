/*
 * wayeyes - a minimal xeyes clone for native Wayland
 *
 * Draws a pair of eyes that track the pointer using Cairo for rendering
 * and raw wl_shm buffers for presentation. No toolkit dependencies beyond
 * libwayland-client and Cairo.
 *
 * NOTE ON BEHAVIOR: unlike the original X11 xeyes, Wayland does not allow
 * clients to query the global pointer position or receive pointer events
 * while the cursor is outside their own surface. So the eyes only track
 * the pointer while it is hovering over the wayeyes window; otherwise they
 * look straight ahead. This is a Wayland security/design property, not a
 * bug in this program. (With --fullscreen, the "window" IS the whole
 * screen, so this stops being a practical limitation -- see below.)
 *
 * USAGE:
 *   wayeyes [-f | --fullscreen]
 *
 *   -f, --fullscreen   Request a fullscreen xdg_toplevel (via the
 *                       standard xdg_toplevel.set_fullscreen request --
 *                       no layer-shell, works on GNOME too). The drawn
 *                       eyes stay their normal small size and are
 *                       centered on the screen; everything else in the
 *                       surface is transparent. Because the surface now
 *                       covers the whole output, ordinary wl_pointer
 *                       motion events cover the whole screen too, so the
 *                       eyes effectively track the cursor everywhere --
 *                       the same trade-off as any other fullscreen app
 *                       (it owns input while active). Press Escape or
 *                       right-click to exit.
 *
 * CONTROLS: this window has no titlebar/decorations, so:
 *   - left-click + drag  : move the window (interactive xdg_toplevel move;
 *                          a no-op while fullscreen, same as any app)
 *   - right-click        : close the window
 *   - Escape key          : close the window
 */

#define _GNU_SOURCE /* memfd_create() in <sys/mman.h>, M_PI in <math.h> */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#include <wayland-client.h>
#include <cairo/cairo.h>
#include <linux/input-event-codes.h> /* BTN_LEFT, BTN_RIGHT, KEY_ESC */

#include "xdg-shell-client-protocol.h"

#define DEFAULT_WIDTH 220
#define DEFAULT_HEIGHT 160
#define NUM_BUFFERS 2

struct buffer {
    struct wl_buffer *wl_buffer;
    void *data;
    size_t size;
    int width, height, stride;
    bool busy;
};

struct wayeyes {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct xdg_wm_base *wm_base;
    struct wl_seat *seat;
    struct wl_pointer *pointer;
    struct wl_keyboard *keyboard;
    struct wl_touch *touch;
    int32_t active_touch_id; /* -1 when no touch point is currently tracked */

    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *xdg_toplevel;

    struct buffer buffers[NUM_BUFFERS];

    int width, height;
    int32_t pending_width, pending_height;
    bool configured;
    bool running;

    bool fullscreen_requested; /* from the command line */
    bool is_fullscreen;        /* confirmed by the compositor's configure */

    bool pointer_in_surface;
    double pointer_x, pointer_y;
};

static struct wayeyes app;

/* ----------------------------------------------------------------------
 * Shared memory helpers
 * ------------------------------------------------------------------- */

static int create_shm_file(size_t size) {
    int fd = -1;

#if defined(__linux__)
    fd = memfd_create("wayeyes-shm", MFD_CLOEXEC);
    if (fd < 0 && errno != ENOSYS && errno != EPERM) {
        /* some unexpected error; fall through to the mkstemp fallback */
    }
#endif

    if (fd < 0) {
        char path[] = "/tmp/wayeyes-shm-XXXXXX";
        fd = mkstemp(path);
        if (fd < 0) {
            perror("mkstemp");
            return -1;
        }
        unlink(path);
    }

    if (ftruncate(fd, (off_t)size) < 0) {
        perror("ftruncate");
        close(fd);
        return -1;
    }

    return fd;
}

/* ----------------------------------------------------------------------
 * Buffer management (simple double buffering over wl_shm)
 * ------------------------------------------------------------------- */

static void destroy_buffer(struct buffer *buf) {
    if (buf->wl_buffer) {
        wl_buffer_destroy(buf->wl_buffer);
        buf->wl_buffer = NULL;
    }
    if (buf->data && buf->data != MAP_FAILED) {
        munmap(buf->data, buf->size);
        buf->data = NULL;
    }
    buf->size = 0;
    buf->width = buf->height = buf->stride = 0;
}

static void buffer_release(void *data, struct wl_buffer *wl_buffer) {
    (void)wl_buffer;
    struct buffer *buf = data;
    buf->busy = false;
}

static const struct wl_buffer_listener buffer_listener = {
    .release = buffer_release,
};

static struct buffer *get_free_buffer(struct wayeyes *e, int width, int height) {
    struct buffer *buf = NULL;

    for (int i = 0; i < NUM_BUFFERS; i++) {
        if (!e->buffers[i].busy) {
            buf = &e->buffers[i];
            break;
        }
    }
    if (!buf) {
        return NULL; /* both buffers still owned by the compositor */
    }

    if (buf->wl_buffer && (buf->width != width || buf->height != height)) {
        destroy_buffer(buf);
    }

    if (!buf->wl_buffer) {
        int stride = width * 4;
        size_t size = (size_t)stride * (size_t)height;

        int fd = create_shm_file(size);
        if (fd < 0) {
            return NULL;
        }

        void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (data == MAP_FAILED) {
            perror("mmap");
            close(fd);
            return NULL;
        }

        struct wl_shm_pool *pool = wl_shm_create_pool(e->shm, fd, (int32_t)size);
        buf->wl_buffer = wl_shm_pool_create_buffer(
            pool, 0, width, height, stride, WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        close(fd);

        wl_buffer_add_listener(buf->wl_buffer, &buffer_listener, buf);

        buf->data = data;
        buf->size = size;
        buf->width = width;
        buf->height = height;
        buf->stride = stride;
    }

    return buf;
}

/* ----------------------------------------------------------------------
 * Drawing
 * ------------------------------------------------------------------- */

static void draw_eye(cairo_t *cr, double cx, double cy, double rx, double ry,
                      bool have_pointer, double px, double py) {
    /* eyeball (white fill, black outline) */
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_scale(cr, rx, ry);
    cairo_arc(cr, 0, 0, 1, 0, 2 * M_PI);
    cairo_restore(cr);

    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_fill_preserve(cr);
    cairo_set_source_rgb(cr, 0, 0, 0);
    cairo_set_line_width(cr, 2.0);
    cairo_stroke(cr);

    /* pupil: follows the pointer but stays clamped inside the eyeball */
    double dx = 0, dy = 0;
    if (have_pointer) {
        dx = px - cx;
        dy = py - cy;
    }

    double pupil_r = (rx < ry ? rx : ry) * 0.28;
    double max_dx = rx - pupil_r * 1.3;
    double max_dy = ry - pupil_r * 1.3;
    if (max_dx < 0) max_dx = 0;
    if (max_dy < 0) max_dy = 0;

    double nx = (max_dx > 0) ? dx / max_dx : 0;
    double ny = (max_dy > 0) ? dy / max_dy : 0;
    double len = sqrt(nx * nx + ny * ny);
    if (len > 1.0) {
        nx /= len;
        ny /= len;
    }

    double pup_x = cx + nx * max_dx;
    double pup_y = cy + ny * max_dy;

    cairo_set_source_rgb(cr, 0.05, 0.05, 0.05);
    cairo_arc(cr, pup_x, pup_y, pupil_r, 0, 2 * M_PI);
    cairo_fill(cr);
}

static void render_frame(struct wayeyes *e) {
    if (!e->configured) {
        return;
    }

    int width = e->width;
    int height = e->height;
    if (width <= 0 || height <= 0) {
        return;
    }

    struct buffer *buf = get_free_buffer(e, width, height);
    if (!buf) {
        return; /* both buffers busy; drop this frame, next event will retry */
    }

    cairo_surface_t *surface = cairo_image_surface_create_for_data(
        buf->data, CAIRO_FORMAT_ARGB32, width, height, buf->stride);
    cairo_t *cr = cairo_create(surface);

    /* Clear to fully transparent. Painting alpha=0 under the default OVER
     * operator would be a no-op (dst stays unchanged), so we need SOURCE
     * to actually overwrite the buffer -- it's reused across frames and
     * still holds whatever was drawn into it last time. */
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr); /* back to the default OVER operator for the eyes */

    /* In windowed mode the eyes scale to fill the window, same as always.
     * In fullscreen mode we deliberately keep them at their normal small
     * size and just center that block on the (much bigger) screen, with
     * everything else staying transparent. Computing cx1/cx2/cy directly
     * in absolute surface coordinates (rather than via cairo_translate)
     * keeps this math in the same coordinate space as pointer_x/pointer_y,
     * which already arrive as surface-local coordinates from wl_pointer. */
    double area_w, area_h, ox, oy;
    if (e->is_fullscreen) {
        area_w = DEFAULT_WIDTH;
        area_h = DEFAULT_HEIGHT;
        ox = (width - area_w) / 2.0;
        oy = (height - area_h) / 2.0;
        if (ox < 0) ox = 0;
        if (oy < 0) oy = 0;
    } else {
        area_w = width;
        area_h = height;
        ox = 0;
        oy = 0;
    }

    double margin = area_w * 0.08;
    double eye_w = (area_w - margin * 3) / 2.0;
    double eye_h = area_h * 0.7;
    if (eye_h > eye_w * 1.3) {
        eye_h = eye_w * 1.3;
    }

    double rx = eye_w / 2.0;
    double ry = eye_h / 2.0;
    double cy = oy + area_h / 2.0;
    double cx1 = ox + margin + rx;
    double cx2 = ox + margin * 2 + eye_w + rx;

    draw_eye(cr, cx1, cy, rx, ry, e->pointer_in_surface, e->pointer_x, e->pointer_y);
    draw_eye(cr, cx2, cy, rx, ry, e->pointer_in_surface, e->pointer_x, e->pointer_y);

    cairo_destroy(cr);
    cairo_surface_destroy(surface);

    buf->busy = true;
    wl_surface_attach(e->surface, buf->wl_buffer, 0, 0);
    wl_surface_damage_buffer(e->surface, 0, 0, width, height);
    wl_surface_commit(e->surface);
}

/* ----------------------------------------------------------------------
 * wl_pointer
 * ------------------------------------------------------------------- */

static void pointer_enter(void *data, struct wl_pointer *pointer, uint32_t serial,
                           struct wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy) {
    (void)pointer; (void)serial; (void)surface;
    struct wayeyes *e = data;
    e->pointer_in_surface = true;
    e->pointer_x = wl_fixed_to_double(sx);
    e->pointer_y = wl_fixed_to_double(sy);
    render_frame(e);
}

static void pointer_leave(void *data, struct wl_pointer *pointer, uint32_t serial,
                           struct wl_surface *surface) {
    (void)pointer; (void)serial; (void)surface;
    struct wayeyes *e = data;
    e->pointer_in_surface = false;
    render_frame(e);
}

static void pointer_motion(void *data, struct wl_pointer *pointer, uint32_t time,
                            wl_fixed_t sx, wl_fixed_t sy) {
    (void)pointer; (void)time;
    struct wayeyes *e = data;
    e->pointer_x = wl_fixed_to_double(sx);
    e->pointer_y = wl_fixed_to_double(sy);
    render_frame(e);
}

static void pointer_button(void *data, struct wl_pointer *pointer, uint32_t serial,
                            uint32_t time, uint32_t button, uint32_t state) {
    (void)pointer; (void)time;
    struct wayeyes *e = data;

    if (state != WL_POINTER_BUTTON_STATE_PRESSED) {
        return;
    }

    if (button == BTN_LEFT) {
        /* Borderless window: let the compositor drive an interactive
         * move grab, exactly like dragging a titlebar would. */
        xdg_toplevel_move(e->xdg_toplevel, e->seat, serial);
    } else if (button == BTN_RIGHT) {
        e->running = false;
    }
}

static void pointer_axis(void *data, struct wl_pointer *pointer, uint32_t time,
                          uint32_t axis, wl_fixed_t value) {
    (void)data; (void)pointer; (void)time; (void)axis; (void)value;
}

static void pointer_frame(void *data, struct wl_pointer *pointer) {
    (void)data; (void)pointer;
}

static void pointer_axis_source(void *data, struct wl_pointer *pointer, uint32_t axis_source) {
    (void)data; (void)pointer; (void)axis_source;
}

static void pointer_axis_stop(void *data, struct wl_pointer *pointer, uint32_t time, uint32_t axis) {
    (void)data; (void)pointer; (void)time; (void)axis;
}

static void pointer_axis_discrete(void *data, struct wl_pointer *pointer, uint32_t axis, int32_t discrete) {
    (void)data; (void)pointer; (void)axis; (void)discrete;
}

/* Designated initializers: any event added by newer wayland-client headers
 * (axis_value120, axis_relative_direction, ...) defaults to NULL, which is
 * valid and simply means "not handled". */
static const struct wl_pointer_listener pointer_listener = {
    .enter = pointer_enter,
    .leave = pointer_leave,
    .motion = pointer_motion,
    .button = pointer_button,
    .axis = pointer_axis,
    .frame = pointer_frame,
    .axis_source = pointer_axis_source,
    .axis_stop = pointer_axis_stop,
    .axis_discrete = pointer_axis_discrete,
};

/* ----------------------------------------------------------------------
 * wl_keyboard (Escape-to-close only; no xkb keymap processing)
 * ------------------------------------------------------------------- */

static void keyboard_keymap(void *data, struct wl_keyboard *keyboard,
                             uint32_t format, int32_t fd, uint32_t size) {
    (void)data; (void)keyboard; (void)format; (void)size;
    /* We only ever match the raw evdev keycode for Escape, which is the
     * same physical key regardless of layout, so the actual keymap isn't
     * needed. Just close the fd we were handed. */
    close(fd);
}

static void keyboard_enter(void *data, struct wl_keyboard *keyboard, uint32_t serial,
                            struct wl_surface *surface, struct wl_array *keys) {
    (void)data; (void)keyboard; (void)serial; (void)surface; (void)keys;
}

static void keyboard_leave(void *data, struct wl_keyboard *keyboard, uint32_t serial,
                            struct wl_surface *surface) {
    (void)data; (void)keyboard; (void)serial; (void)surface;
}

static void keyboard_key(void *data, struct wl_keyboard *keyboard, uint32_t serial,
                          uint32_t time, uint32_t key, uint32_t state) {
    (void)keyboard; (void)serial; (void)time;
    struct wayeyes *e = data;
    if (key == KEY_ESC && state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        e->running = false;
    }
}

static void keyboard_modifiers(void *data, struct wl_keyboard *keyboard, uint32_t serial,
                                uint32_t mods_depressed, uint32_t mods_latched,
                                uint32_t mods_locked, uint32_t group) {
    (void)data; (void)keyboard; (void)serial;
    (void)mods_depressed; (void)mods_latched; (void)mods_locked; (void)group;
}

static void keyboard_repeat_info(void *data, struct wl_keyboard *keyboard,
                                  int32_t rate, int32_t delay) {
    (void)data; (void)keyboard; (void)rate; (void)delay;
}

static const struct wl_keyboard_listener keyboard_listener = {
    .keymap = keyboard_keymap,
    .enter = keyboard_enter,
    .leave = keyboard_leave,
    .key = keyboard_key,
    .modifiers = keyboard_modifiers,
    .repeat_info = keyboard_repeat_info,
};

/* ----------------------------------------------------------------------
 * wl_touch
 *
 * Touchscreens are a separate Wayland device class from wl_pointer --
 * a tablet/touch monitor with no mouse attached never sends any
 * wl_pointer events at all, only wl_touch ones. We feed touch
 * coordinates into the same pointer_x/pointer_y/pointer_in_surface
 * state the eyes already render from, so a single finger on the
 * screen acts just like hovering the mouse over the window.
 *
 * Only the first touch point to land is tracked (its `id`, which is
 * only valid until the matching `up`/`cancel`, is remembered in
 * active_touch_id); additional simultaneous touches are ignored so
 * the eyes don't jump between fingers.
 * ------------------------------------------------------------------- */

static void touch_down(void *data, struct wl_touch *touch, uint32_t serial, uint32_t time,
                        struct wl_surface *surface, int32_t id, wl_fixed_t x, wl_fixed_t y) {
    (void)touch; (void)serial; (void)time; (void)surface;
    struct wayeyes *e = data;

    if (e->active_touch_id != -1) {
        return; /* already tracking a different finger */
    }

    e->active_touch_id = id;
    e->pointer_in_surface = true;
    e->pointer_x = wl_fixed_to_double(x);
    e->pointer_y = wl_fixed_to_double(y);
    render_frame(e);
}

static void touch_up(void *data, struct wl_touch *touch, uint32_t serial, uint32_t time,
                      int32_t id) {
    (void)touch; (void)serial; (void)time;
    struct wayeyes *e = data;

    if (id != e->active_touch_id) {
        return;
    }

    e->active_touch_id = -1;
    e->pointer_in_surface = false;
    render_frame(e);
}

static void touch_motion(void *data, struct wl_touch *touch, uint32_t time,
                          int32_t id, wl_fixed_t x, wl_fixed_t y) {
    (void)touch; (void)time;
    struct wayeyes *e = data;

    if (id != e->active_touch_id) {
        return;
    }

    e->pointer_x = wl_fixed_to_double(x);
    e->pointer_y = wl_fixed_to_double(y);
    render_frame(e);
}

static void touch_frame(void *data, struct wl_touch *touch) {
    (void)data; (void)touch;
    /* Groups down/up/motion events that happened in the same input frame;
     * we redraw eagerly per-event above instead, so nothing to do here. */
}

static void touch_cancel(void *data, struct wl_touch *touch) {
    (void)touch;
    struct wayeyes *e = data;
    /* Compositor took the touch sequence over for its own gesture
     * (e.g. an edge swipe); drop it the same as a touch-up. */
    e->active_touch_id = -1;
    e->pointer_in_surface = false;
    render_frame(e);
}

static void touch_shape(void *data, struct wl_touch *touch, int32_t id,
                         wl_fixed_t major, wl_fixed_t minor) {
    (void)data; (void)touch; (void)id; (void)major; (void)minor;
}

static void touch_orientation(void *data, struct wl_touch *touch, int32_t id,
                               wl_fixed_t orientation) {
    (void)data; (void)touch; (void)id; (void)orientation;
}

static const struct wl_touch_listener touch_listener = {
    .down = touch_down,
    .up = touch_up,
    .motion = touch_motion,
    .frame = touch_frame,
    .cancel = touch_cancel,
    .shape = touch_shape,
    .orientation = touch_orientation,
};

/* ----------------------------------------------------------------------
 * wl_seat
 * ------------------------------------------------------------------- */

static void seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps) {
    struct wayeyes *e = data;
    bool has_pointer = caps & WL_SEAT_CAPABILITY_POINTER;
    bool has_keyboard = caps & WL_SEAT_CAPABILITY_KEYBOARD;
    bool has_touch = caps & WL_SEAT_CAPABILITY_TOUCH;

    if (has_pointer && !e->pointer) {
        e->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(e->pointer, &pointer_listener, e);
    } else if (!has_pointer && e->pointer) {
        wl_pointer_destroy(e->pointer);
        e->pointer = NULL;
    }

    if (has_keyboard && !e->keyboard) {
        e->keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(e->keyboard, &keyboard_listener, e);
    } else if (!has_keyboard && e->keyboard) {
        wl_keyboard_destroy(e->keyboard);
        e->keyboard = NULL;
    }

    if (has_touch && !e->touch) {
        e->touch = wl_seat_get_touch(seat);
        wl_touch_add_listener(e->touch, &touch_listener, e);
    } else if (!has_touch && e->touch) {
        wl_touch_destroy(e->touch);
        e->touch = NULL;
        e->active_touch_id = -1;
    }
}

static void seat_name(void *data, struct wl_seat *seat, const char *name) {
    (void)data; (void)seat; (void)name;
}

static const struct wl_seat_listener seat_listener = {
    .capabilities = seat_capabilities,
    .name = seat_name,
};

/* ----------------------------------------------------------------------
 * xdg_wm_base
 * ------------------------------------------------------------------- */

static void wm_base_ping(void *data, struct xdg_wm_base *wm_base, uint32_t serial) {
    (void)data;
    xdg_wm_base_pong(wm_base, serial);
}

static const struct xdg_wm_base_listener wm_base_listener = {
    .ping = wm_base_ping,
};

/* ----------------------------------------------------------------------
 * xdg_surface / xdg_toplevel
 * ------------------------------------------------------------------- */

static void xdg_surface_configure(void *data, struct xdg_surface *xdg_surface, uint32_t serial) {
    struct wayeyes *e = data;
    xdg_surface_ack_configure(xdg_surface, serial);

    if (e->pending_width > 0 && e->pending_height > 0) {
        e->width = e->pending_width;
        e->height = e->pending_height;
    } else if (e->width == 0 || e->height == 0) {
        e->width = DEFAULT_WIDTH;
        e->height = DEFAULT_HEIGHT;
    }

    e->configured = true;
    render_frame(e);
}

static const struct xdg_surface_listener xdg_surface_listener_impl = {
    .configure = xdg_surface_configure,
};

static void toplevel_configure(void *data, struct xdg_toplevel *toplevel,
                                int32_t width, int32_t height, struct wl_array *states) {
    (void)toplevel;
    struct wayeyes *e = data;
    e->pending_width = width;
    e->pending_height = height;

    /* Trust the compositor's confirmed state, not just what we asked for:
     * it may reject/ignore the request, or unfullscreen us later. */
    bool fullscreen = false;
    uint32_t *state;
    wl_array_for_each(state, states) {
        if (*state == XDG_TOPLEVEL_STATE_FULLSCREEN) {
            fullscreen = true;
            break;
        }
    }
    e->is_fullscreen = fullscreen;
}

static void toplevel_close(void *data, struct xdg_toplevel *toplevel) {
    (void)toplevel;
    struct wayeyes *e = data;
    e->running = false;
}

static const struct xdg_toplevel_listener xdg_toplevel_listener_impl = {
    .configure = toplevel_configure,
    .close = toplevel_close,
};

/* ----------------------------------------------------------------------
 * wl_registry
 * ------------------------------------------------------------------- */

static void registry_global(void *data, struct wl_registry *registry, uint32_t name,
                             const char *interface, uint32_t version) {
    (void)version;
    struct wayeyes *e = data;

    if (strcmp(interface, wl_compositor_interface.name) == 0) {
        e->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4);
    } else if (strcmp(interface, wl_shm_interface.name) == 0) {
        e->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    } else if (strcmp(interface, xdg_wm_base_interface.name) == 0) {
        e->wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(e->wm_base, &wm_base_listener, e);
    } else if (strcmp(interface, wl_seat_interface.name) == 0) {
        e->seat = wl_registry_bind(registry, name, &wl_seat_interface, 5);
        wl_seat_add_listener(e->seat, &seat_listener, e);
    }
}

static void registry_global_remove(void *data, struct wl_registry *registry, uint32_t name) {
    (void)data; (void)registry; (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_global_remove,
};

/* ----------------------------------------------------------------------
 * command line
 * ------------------------------------------------------------------- */

static void print_usage(const char *argv0) {
    fprintf(stderr,
        "Usage: %s [-f | --fullscreen]\n"
        "\n"
        "  -f, --fullscreen   Fill the whole screen (eyes stay small, centered;\n"
        "                      everything else stays transparent). Escape or\n"
        "                      right-click to exit.\n"
        "  -h, --help          Show this message.\n",
        argv0);
}

/* ----------------------------------------------------------------------
 * main
 * ------------------------------------------------------------------- */

int main(int argc, char **argv) {
    memset(&app, 0, sizeof(app));
    app.running = true;
    app.active_touch_id = -1; /* 0 is a valid touch id; -1 means "none active" */

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-f") == 0 || strcmp(argv[i], "--fullscreen") == 0) {
            app.fullscreen_requested = true;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "wayeyes: unrecognized option '%s'\n", argv[i]);
            print_usage(argv[0]);
            return 1;
        }
    }

    app.display = wl_display_connect(NULL);
    if (!app.display) {
        fprintf(stderr, "wayeyes: failed to connect to a Wayland display "
                         "(is WAYLAND_DISPLAY set / is a compositor running?)\n");
        return 1;
    }

    app.registry = wl_display_get_registry(app.display);
    wl_registry_add_listener(app.registry, &registry_listener, &app);
    wl_display_roundtrip(app.display); /* receive globals */
    wl_display_roundtrip(app.display); /* let bound globals settle (shm formats, seat caps) */

    if (!app.compositor || !app.shm || !app.wm_base) {
        fprintf(stderr, "wayeyes: compositor is missing required globals "
                         "(wl_compositor, wl_shm, xdg_wm_base)\n");
        return 1;
    }

    app.surface = wl_compositor_create_surface(app.compositor);

    app.xdg_surface = xdg_wm_base_get_xdg_surface(app.wm_base, app.surface);
    xdg_surface_add_listener(app.xdg_surface, &xdg_surface_listener_impl, &app);

    app.xdg_toplevel = xdg_surface_get_toplevel(app.xdg_surface);
    xdg_toplevel_add_listener(app.xdg_toplevel, &xdg_toplevel_listener_impl, &app);
    xdg_toplevel_set_title(app.xdg_toplevel, "wayeyes");
    xdg_toplevel_set_app_id(app.xdg_toplevel, "wayeyes");

    if (app.fullscreen_requested) {
        /* NULL = let the compositor pick the output (usually the one the
         * surface would otherwise appear on). The actual confirmation
         * comes back asynchronously in toplevel_configure's states. */
        xdg_toplevel_set_fullscreen(app.xdg_toplevel, NULL);
    }

    app.width = DEFAULT_WIDTH;
    app.height = DEFAULT_HEIGHT;

    wl_surface_commit(app.surface); /* triggers the initial xdg_surface.configure */

    while (app.running && wl_display_dispatch(app.display) != -1) {
        /* purely event-driven: redraw happens from pointer/configure events */
    }

    for (int i = 0; i < NUM_BUFFERS; i++) {
        destroy_buffer(&app.buffers[i]);
    }
    if (app.pointer) wl_pointer_destroy(app.pointer);
    if (app.keyboard) wl_keyboard_destroy(app.keyboard);
    if (app.touch) wl_touch_destroy(app.touch);
    if (app.seat) wl_seat_destroy(app.seat);
    if (app.xdg_toplevel) xdg_toplevel_destroy(app.xdg_toplevel);
    if (app.xdg_surface) xdg_surface_destroy(app.xdg_surface);
    if (app.surface) wl_surface_destroy(app.surface);
    if (app.wm_base) xdg_wm_base_destroy(app.wm_base);
    if (app.shm) wl_shm_destroy(app.shm);
    if (app.compositor) wl_compositor_destroy(app.compositor);
    if (app.registry) wl_registry_destroy(app.registry);
    wl_display_disconnect(app.display);

    return 0;
}
