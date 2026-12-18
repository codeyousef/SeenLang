// A compositor with no screen, for tests/wayland_contract.seen: it accepts one
// xdg toplevel, sends it input in reply to what the client does, and reports
// every request it sees on stdout. Usage: wayland_compositor <socket name>
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-server.h>
#include "xdg-shell-server.h"

static struct wl_display *display;
static struct wl_resource *surface, *xdg_surface, *toplevel, *pointer, *keyboard, *pending;
static int configured, mapped;

static void say(const char *text) { puts(text); fflush(stdout); }
static void gone(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }

static void configure(int w, int h, uint32_t state) {
    struct wl_array states;
    wl_array_init(&states);
    if (state) *(uint32_t *)wl_array_add(&states, 4) = state;
    xdg_toplevel_send_configure(toplevel, w, h, &states);
    wl_array_release(&states);
    xdg_surface_send_configure(xdg_surface, wl_display_next_serial(display));
}

static void send_input(void) {
    wl_pointer_send_enter(pointer, 1, surface, wl_fixed_from_double(10.5), wl_fixed_from_double(-2.25));
    wl_pointer_send_motion(pointer, 100, wl_fixed_from_int(64), wl_fixed_from_int(48));
    wl_pointer_send_button(pointer, 2, 101, 0x110, WL_POINTER_BUTTON_STATE_PRESSED);
    wl_pointer_send_button(pointer, 3, 102, 0x110, WL_POINTER_BUTTON_STATE_RELEASED);
    wl_pointer_send_axis(pointer, 103, WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_int(-15));
    wl_pointer_send_frame(pointer);
    struct wl_array keys;
    wl_array_init(&keys);
    wl_keyboard_send_enter(keyboard, 4, surface, &keys);
    wl_keyboard_send_key(keyboard, 5, 104, 30, WL_KEYBOARD_KEY_STATE_PRESSED);
    wl_keyboard_send_modifiers(keyboard, 6, 1, 0, 4, 0);
    wl_keyboard_send_leave(keyboard, 7, surface);
    wl_pointer_send_leave(pointer, 8, surface);
}

// wl_surface
static void surface_gone(struct wl_resource *r) { (void)r; surface = NULL; }
static void attach(struct wl_client *c, struct wl_resource *r, struct wl_resource *b, int32_t x, int32_t y) {
    (void)c; (void)r; (void)x; (void)y; pending = b;
}
static void rect(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)c; (void)r; (void)x; (void)y; (void)w; (void)h;
}
static void commit(struct wl_client *c, struct wl_resource *r) {
    (void)c; (void)r;
    if (!pending) {
        // The first, empty commit: let the client choose its size.
        if (toplevel && !configured++) configure(0, 0, 0);
        return;
    }
    struct wl_shm_buffer *shm = wl_shm_buffer_get(pending);
    wl_shm_buffer_begin_access(shm);
    uint32_t *pixels = wl_shm_buffer_get_data(shm);
    int count = wl_shm_buffer_get_width(shm) * wl_shm_buffer_get_height(shm), same = 1;
    for (int i = 1; i < count; i++) same &= pixels[i] == pixels[0];
    printf("content %dx%d %08x %s\n", wl_shm_buffer_get_width(shm), wl_shm_buffer_get_height(shm),
        pixels[0], same ? "solid" : "mixed");
    fflush(stdout);
    wl_shm_buffer_end_access(shm);
    wl_buffer_send_release(pending);
    pending = NULL;
    if (!mapped++) {
        xdg_wm_base_send_ping(wl_resource_get_user_data(xdg_surface), 77);
        configure(500, 400, XDG_TOPLEVEL_STATE_ACTIVATED);
        send_input();
    } else {
        xdg_toplevel_send_close(toplevel);
    }
}
static const struct wl_surface_interface surface_impl = {
    .destroy = gone, .attach = attach, .damage = rect, .commit = commit, .damage_buffer = rect };
static void create_surface(struct wl_client *c, struct wl_resource *r, uint32_t id) {
    surface = wl_resource_create(c, &wl_surface_interface, wl_resource_get_version(r), id);
    wl_resource_set_implementation(surface, &surface_impl, NULL, surface_gone);
}
static const struct wl_compositor_interface compositor_impl = { .create_surface = create_surface };

// xdg_toplevel, xdg_surface, xdg_wm_base
static void set_title(struct wl_client *c, struct wl_resource *r, const char *t) {
    (void)c; (void)r; printf("title %s\n", t); fflush(stdout);
}
static void min_size(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h) {
    (void)c; (void)r; printf("min %dx%d\n", w, h); fflush(stdout);
}
static void max_size(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h) {
    (void)c; (void)r; printf("max %dx%d\n", w, h); fflush(stdout);
}
static void maximize(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; say("maximize"); }
static void unmaximize(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; say("unmaximize"); }
static void fullscreen(struct wl_client *c, struct wl_resource *r, struct wl_resource *o) {
    (void)c; (void)r; say(o ? "fullscreen output" : "fullscreen");
}
static void unfullscreen(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; say("unfullscreen"); }
static void minimize(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; say("minimize"); }
static const struct xdg_toplevel_interface toplevel_impl = {
    .destroy = gone, .set_title = set_title, .set_min_size = min_size, .set_max_size = max_size,
    .set_maximized = maximize, .unset_maximized = unmaximize, .set_fullscreen = fullscreen,
    .unset_fullscreen = unfullscreen, .set_minimized = minimize };
static void get_toplevel(struct wl_client *c, struct wl_resource *r, uint32_t id) {
    toplevel = wl_resource_create(c, &xdg_toplevel_interface, wl_resource_get_version(r), id);
    wl_resource_set_implementation(toplevel, &toplevel_impl, NULL, NULL);
}
static void geometry(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)c; (void)r; printf("geometry %d %d %d %d\n", x, y, w, h); fflush(stdout);
}
static void ack(struct wl_client *c, struct wl_resource *r, uint32_t serial) {
    (void)c; (void)r; (void)serial; say("ack");
}
static const struct xdg_surface_interface xdg_surface_impl = {
    .destroy = gone, .get_toplevel = get_toplevel, .set_window_geometry = geometry, .ack_configure = ack };
static void get_xdg_surface(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *s) {
    if (s != surface) abort();
    xdg_surface = wl_resource_create(c, &xdg_surface_interface, wl_resource_get_version(r), id);
    wl_resource_set_implementation(xdg_surface, &xdg_surface_impl, r, NULL);
}
static void pong(struct wl_client *c, struct wl_resource *r, uint32_t serial) {
    (void)c; (void)r; printf("pong %u\n", serial); fflush(stdout);
}
static const struct xdg_wm_base_interface wm_base_impl = {
    .destroy = gone, .get_xdg_surface = get_xdg_surface, .pong = pong };

// wl_seat
static const struct wl_pointer_interface pointer_impl = { .release = gone };
static const struct wl_keyboard_interface keyboard_impl = { .release = gone };
static void get_pointer(struct wl_client *c, struct wl_resource *r, uint32_t id) {
    pointer = wl_resource_create(c, &wl_pointer_interface, wl_resource_get_version(r), id);
    wl_resource_set_implementation(pointer, &pointer_impl, NULL, NULL);
}
static void get_keyboard(struct wl_client *c, struct wl_resource *r, uint32_t id) {
    keyboard = wl_resource_create(c, &wl_keyboard_interface, wl_resource_get_version(r), id);
    wl_resource_set_implementation(keyboard, &keyboard_impl, NULL, NULL);
    int fd = memfd_create("keymap", MFD_CLOEXEC);
    wl_keyboard_send_keymap(keyboard, WL_KEYBOARD_KEYMAP_FORMAT_NO_KEYMAP, fd, 0);
    close(fd);
}
static const struct wl_seat_interface seat_impl = {
    .get_pointer = get_pointer, .get_keyboard = get_keyboard, .release = gone };

static void bind_global(struct wl_client *c, void *data, uint32_t version, uint32_t id) {
    const struct wl_interface *interface = data;
    struct wl_resource *r = wl_resource_create(c, interface, version, id);
    printf("bind %s\n", interface->name);
    if (interface == &wl_compositor_interface) wl_resource_set_implementation(r, &compositor_impl, NULL, NULL);
    else if (interface == &xdg_wm_base_interface) wl_resource_set_implementation(r, &wm_base_impl, NULL, NULL);
    else {
        wl_resource_set_implementation(r, &seat_impl, NULL, NULL);
        wl_seat_send_capabilities(r, WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);
    }
}

static void client_gone(struct wl_listener *l, void *data) {
    (void)l; (void)data; say("client left"); wl_display_terminate(display);
}
static struct wl_listener client_listener = { .notify = client_gone };
static void client_came(struct wl_listener *l, void *data) {
    (void)l; wl_client_add_destroy_listener(data, &client_listener);
}
static struct wl_listener came_listener = { .notify = client_came };

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    display = wl_display_create();
    wl_display_init_shm(display);
    wl_global_create(display, &wl_compositor_interface, 6, (void *)&wl_compositor_interface, bind_global);
    wl_global_create(display, &wl_seat_interface, 7, (void *)&wl_seat_interface, bind_global);
    wl_global_create(display, &xdg_wm_base_interface, 5, (void *)&xdg_wm_base_interface, bind_global);
    wl_display_add_client_created_listener(display, &came_listener);
    if (wl_display_add_socket(display, argv[1])) { perror("socket"); return 1; }
    wl_display_run(display);
    wl_display_destroy_clients(display);
    wl_display_destroy(display);
    return 0;
}
