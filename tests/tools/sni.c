/* Test tray icon that registers itself like Chromium/Electron: the same item
 * twice, once as "unique-name/path" and once as "/path". usage: xde-sni ID */
#include <stdio.h>
#include <systemd/sd-bus.h>

static const char *id;
#define P "/org/ayatana/NotificationItem/test"
static int prop(sd_bus *b, const char *path, const char *i, const char *p, sd_bus_message *r, void *u, sd_bus_error *e) {
	return sd_bus_message_append(r, "s", p[0] == 'S' ? "Active" : p[0] == 'I' && p[1] == 'c' ? "steam" : p[0] == 'C' ? "ApplicationStatus" : id);
}
static const sd_bus_vtable vt[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_PROPERTY("Id", "s", prop, 0, 0),
	SD_BUS_PROPERTY("Title", "s", prop, 0, 0),
	SD_BUS_PROPERTY("Category", "s", prop, 0, 0),
	SD_BUS_PROPERTY("Status", "s", prop, 0, 0),
	SD_BUS_PROPERTY("IconName", "s", prop, 0, 0),
	SD_BUS_VTABLE_END
};
int main(int argc, char **argv) {
	id = argc > 1 ? argv[1] : "test";
	sd_bus *b = NULL;
	const char *name = NULL;
	if (sd_bus_open_user(&b) < 0 || sd_bus_get_unique_name(b, &name) < 0) return 1;
	sd_bus_add_object_vtable(b, NULL, P, "org.kde.StatusNotifierItem", vt, NULL);
	char full[256];
	snprintf(full, sizeof(full), "%s%s", name, P);
	const char *args[2] = { full, P };
	for (int i = 0; i < 2; i++) {
		int r = sd_bus_call_method_async(b, NULL, "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher",
			"org.kde.StatusNotifierWatcher", "RegisterStatusNotifierItem", NULL, NULL, "s", args[i]);
		if (r < 0) return 2;
	}
	for (;;) {
		int r = sd_bus_process(b, NULL);
		if (r < 0) return 3;
		if (r == 0 && sd_bus_wait(b, (uint64_t)-1) < 0) return 4;
	}
}
