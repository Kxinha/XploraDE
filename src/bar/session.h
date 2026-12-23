#ifndef XDE_SESSION_H
#define XDE_SESSION_H
/* Session duties that talk D-Bus (session.c): lock before suspend, password
 * window for admin tasks (polkit agent), "keep the screen on" requests from
 * apps, media keys, laptop backlight, apps that start at login. */
#include <stdbool.h>
#include <stdio.h>
struct pollfd;
struct wl_registry;
struct wl_surface;
#define SESSION_FDS 2
void session_init(void);
void session_pollfds(struct pollfd *p);
void session_dispatch(struct pollfd *p);
void session_bind_inhibit(struct wl_registry *r, uint32_t name);
/* bar surfaces come and go; the inhibitor needs a live one */
void session_surface(struct wl_surface *s, bool gone);
bool session_command(const char *cmd); /* "media X", "bright up|down", "files" */
void session_dump(FILE *f);
#endif
