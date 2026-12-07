/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>
#include "ext-data-control-v1-client-protocol.h"

static struct wl_seat *seat;
static struct ext_data_control_manager_v1 *manager;
static int result = 1;
static const char *text;
static const char *mime = "text/plain;charset=utf-8";

static void global(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t version)
{
    if (!strcmp(iface, wl_seat_interface.name)) seat = wl_registry_bind(reg, name, &wl_seat_interface, 1);
    if (!strcmp(iface, ext_data_control_manager_v1_interface.name))
        manager = wl_registry_bind(reg, name, &ext_data_control_manager_v1_interface, 1);
}
static void remove_global(void *data, struct wl_registry *registry, uint32_t name) {}
static const struct wl_registry_listener registry_events = {global, remove_global};

static void offer_mime(void *data, struct ext_data_control_offer_v1 *offer, const char *name)
{
    if (!strcmp(name, mime)) ext_data_control_offer_v1_set_user_data(offer, (void *)mime);
}
static const struct ext_data_control_offer_v1_listener offer_events = {offer_mime};

static void new_offer(void *data, struct ext_data_control_device_v1 *device, struct ext_data_control_offer_v1 *offer)
{
    ext_data_control_offer_v1_add_listener(offer, &offer_events, NULL);
}
static void selection(void *data, struct ext_data_control_device_v1 *device, struct ext_data_control_offer_v1 *offer)
{
    struct wl_display *display = data;
    int fds[2], count;
    char buf[256];
    if (text || !offer || !ext_data_control_offer_v1_get_user_data(offer)) return;
    if (pipe(fds)) return;
    ext_data_control_offer_v1_receive(offer, mime, fds[1]);
    close(fds[1]);
    wl_display_flush(display);
    while ((count = read(fds[0], buf, sizeof(buf))) > 0)
        if (write(STDOUT_FILENO, buf, count) == count) result = 0;
    close(fds[0]);
}
static void finished(void *data, struct ext_data_control_device_v1 *device) {}
static void primary(void *data, struct ext_data_control_device_v1 *device, struct ext_data_control_offer_v1 *offer)
{
    if (offer) ext_data_control_offer_v1_destroy(offer);
}
static const struct ext_data_control_device_v1_listener device_events = {new_offer, selection, finished, primary};
static void send(void *data, struct ext_data_control_source_v1 *source, const char *name, int fd)
{
    if (!strcmp(name, mime)) write(fd, text, strlen(text));
    close(fd);
}
static void cancelled(void *data, struct ext_data_control_source_v1 *source)
{
    ext_data_control_source_v1_destroy(source);
}
static const struct ext_data_control_source_v1_listener source_events = {send, cancelled};

int main(int argc, char **argv)
{
    struct wl_display *display;
    struct wl_registry *registry;
    struct ext_data_control_device_v1 *device;
    if (!(display = wl_display_connect(NULL))) return 2;
    registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &registry_events, NULL);
    if (wl_display_roundtrip(display) < 0 || !seat || !manager) return 3;
    device = ext_data_control_manager_v1_get_data_device(manager, seat);
    ext_data_control_device_v1_add_listener(device, &device_events, display);
    if (argc == 2)
    {
        struct ext_data_control_source_v1 *source = ext_data_control_manager_v1_create_data_source(manager);
        text = argv[1];
        ext_data_control_source_v1_add_listener(source, &source_events, NULL);
        ext_data_control_source_v1_offer(source, mime);
        ext_data_control_device_v1_set_selection(device, source);
        wl_display_roundtrip(display);
        fprintf(stderr, "native clipboard ready\n");
        while (wl_display_dispatch(display) >= 0) {}
    }
    wl_display_roundtrip(display);
    wl_display_disconnect(display);
    return result;
}
