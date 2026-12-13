/* Bluetooth for quick settings: adapter power, device list (paired first,
 * then what discovery finds while the flyout is open), connect/disconnect,
 * pair, and a pairing agent that asks in the flyout. Everything is async
 * except the GetManagedObjects refresh after a BlueZ signal. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>
#include "bt.h"

#define BZ "org.bluez"
#define AGENT_PATH "/org/xde/btagent"
#define MAXDEV 24
#define PAIR_TMO (90ULL * 1000000) /* us, the user may take a while on the phone */

bool bt_agent_enabled = true;

static struct {
	sd_bus *bus;
	bool ok, dirty, powered, discovering, agent, scan_wanted;
	char adapter[128];
	struct bt_dev devs[MAXDEV];
	int ndev;
	/* agent request waiting for the user */
	sd_bus_message *req_msg;
	int req;
	char req_path[128];
	uint32_t req_key;
	/* device paths with a call in flight / that failed last time */
	char busy[4][128], failed[128];
} t;

/* ---------- state ---------- */

static int dev_cmp(const void *a, const void *b) {
	const struct bt_dev *x = a, *y = b;
	if (x->connected != y->connected) return y->connected - x->connected;
	if (x->paired != y->paired) return y->paired - x->paired;
	return strcasecmp(x->name, y->name);
}

static bool is_busy(const char *p) {
	for (int i = 0; i < 4; i++) if (!strcmp(t.busy[i], p)) return true;
	return false;
}
static void set_busy(const char *p, bool on) {
	for (int i = 0; i < 4; i++) {
		if (on && !t.busy[i][0]) { snprintf(t.busy[i], 128, "%s", p); return; }
		if (!on && !strcmp(t.busy[i], p)) t.busy[i][0] = 0;
	}
}

static void read_bool(sd_bus_message *r, bool *out) {
	int v = 0;
	if (sd_bus_message_enter_container(r, 'v', "b") > 0) {
		sd_bus_message_read(r, "b", &v);
		sd_bus_message_exit_container(r);
		*out = v;
	} else sd_bus_message_skip(r, "v");
}
static void read_str(sd_bus_message *r, char *out, size_t sz) {
	const char *s;
	if (sd_bus_message_enter_container(r, 'v', "s") > 0) {
		if (sd_bus_message_read(r, "s", &s) > 0) snprintf(out, sz, "%s", s);
		sd_bus_message_exit_container(r);
	} else sd_bus_message_skip(r, "v");
}

static void agent_register(void);

static void refresh(void) {
	t.dirty = false;
	sd_bus_message *r = NULL;
	bool was = t.ok;
	t.ok = false;
	t.ndev = 0;
	if (sd_bus_call_method(t.bus, BZ, "/", "org.freedesktop.DBus.ObjectManager",
			"GetManagedObjects", NULL, &r, "") < 0) {
		sd_bus_message_unref(r);
		t.agent = false;
		if (was) bt_changed();
		return;
	}
	t.adapter[0] = 0;
	struct bt_dev all[MAXDEV * 2];
	char dadapter[MAXDEV * 2][128];
	int nall = 0;
	sd_bus_message_enter_container(r, 'a', "{oa{sa{sv}}}");
	while (sd_bus_message_enter_container(r, 'e', "oa{sa{sv}}") > 0) {
		const char *path;
		sd_bus_message_read(r, "o", &path);
		sd_bus_message_enter_container(r, 'a', "{sa{sv}}");
		while (sd_bus_message_enter_container(r, 'e', "sa{sv}") > 0) {
			const char *iface;
			sd_bus_message_read(r, "s", &iface);
			bool adp = !strcmp(iface, BZ ".Adapter1"), dev = !strcmp(iface, BZ ".Device1");
			struct bt_dev d = {0};
			char alias[64] = "", name[64] = "", dad[128] = "";
			bool powered = false, disc = false, has_name = false;
			sd_bus_message_enter_container(r, 'a', "{sv}");
			while (sd_bus_message_enter_container(r, 'e', "sv") > 0) {
				const char *k;
				sd_bus_message_read(r, "s", &k);
				if (adp && !strcmp(k, "Powered")) read_bool(r, &powered);
				else if (adp && !strcmp(k, "Discovering")) read_bool(r, &disc);
				else if (dev && !strcmp(k, "Alias")) read_str(r, alias, sizeof(alias));
				else if (dev && !strcmp(k, "Name")) { read_str(r, name, sizeof(name)); has_name = true; }
				else if (dev && !strcmp(k, "Icon")) read_str(r, d.icon, sizeof(d.icon));
				else if (dev && !strcmp(k, "Paired")) read_bool(r, &d.paired);
				else if (dev && !strcmp(k, "Connected")) read_bool(r, &d.connected);
				else if (dev && !strcmp(k, "Adapter") &&
						sd_bus_message_enter_container(r, 'v', "o") > 0) {
					const char *o;
					if (sd_bus_message_read(r, "o", &o) > 0) snprintf(dad, sizeof(dad), "%s", o);
					sd_bus_message_exit_container(r);
				} else sd_bus_message_skip(r, "v");
				sd_bus_message_exit_container(r);
			}
			sd_bus_message_exit_container(r);
			sd_bus_message_exit_container(r);
			if (adp && !t.adapter[0]) {
				snprintf(t.adapter, sizeof(t.adapter), "%s", path);
				t.powered = powered;
				t.discovering = disc;
			}
			/* nameless unpaired devices are just addresses: Win11 hides them too */
			if (dev && nall < MAXDEV * 2 && (has_name || d.paired)) {
				snprintf(d.path, sizeof(d.path), "%s", path);
				snprintf(d.name, sizeof(d.name), "%s", alias[0] ? alias : name);
				snprintf(dadapter[nall], 128, "%s", dad);
				all[nall++] = d;
			}
		}
		sd_bus_message_exit_container(r);
		sd_bus_message_exit_container(r);
	}
	sd_bus_message_unref(r);
	t.ok = t.adapter[0] != 0;
	if (t.ok && t.powered)
		for (int i = 0; i < nall && t.ndev < MAXDEV; i++) {
			if (dadapter[i][0] && strcmp(dadapter[i], t.adapter)) continue;
			all[i].busy = is_busy(all[i].path);
			all[i].failed = !strcmp(t.failed, all[i].path);
			t.devs[t.ndev++] = all[i];
		}
	qsort(t.devs, t.ndev, sizeof(*t.devs), dev_cmp);
	if (t.ok && !t.agent && bt_agent_enabled) agent_register();
	if (t.ok && t.powered && t.scan_wanted && !t.discovering)
		sd_bus_call_method_async(t.bus, NULL, BZ, t.adapter, BZ ".Adapter1", "StartDiscovery",
			NULL, NULL, "");
	bt_changed();
}

static int on_signal(sd_bus_message *m, void *ud, sd_bus_error *e) {
	const char *i = sd_bus_message_get_interface(m);
	const char *mb = sd_bus_message_get_member(m);
	if (!i) return 0;
	if (!strcmp(i, "org.freedesktop.DBus.Properties")) {
		/* RSSI and ManufacturerData tick constantly during discovery: only
		 * Adapter1/Device1 properties we show make us re-read */
		const char *pi = NULL;
		if (sd_bus_message_read(m, "s", &pi) > 0 && pi &&
				(!strcmp(pi, BZ ".Adapter1") || !strcmp(pi, BZ ".Device1"))) {
			if (!strcmp(pi, BZ ".Adapter1")) { t.dirty = true; return 0; }
			/* Connected/Paired come with the value: patch the cached row
			 * instead of re-reading every object */
			struct bt_dev *d = NULL;
			const char *op = sd_bus_message_get_path(m);
			for (int k = 0; op && k < t.ndev; k++) if (!strcmp(t.devs[k].path, op)) d = &t.devs[k];
			bool changed = false;
			if (sd_bus_message_enter_container(m, 'a', "{sv}") > 0) {
				while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
					const char *k;
					sd_bus_message_read(m, "s", &k);
					if (d && !strcmp(k, "Connected")) { read_bool(m, &d->connected); changed = true; }
					else if (d && !strcmp(k, "Paired")) { read_bool(m, &d->paired); changed = true; }
					else {
						if (!strcmp(k, "Connected") || !strcmp(k, "Paired") || !strcmp(k, "Alias") ||
								!strcmp(k, "Name") || !strcmp(k, "Icon")) t.dirty = true;
						sd_bus_message_skip(m, "v");
					}
					sd_bus_message_exit_container(m);
				}
			}
			if (changed && !t.dirty) {
				qsort(t.devs, t.ndev, sizeof(*t.devs), dev_cmp);
				bt_changed();
			}
		}
	} else if (!strcmp(i, "org.freedesktop.DBus.ObjectManager") ||
			(!strcmp(i, "org.freedesktop.DBus") && mb && !strcmp(mb, "NameOwnerChanged"))) {
		if (!strcmp(i, "org.freedesktop.DBus")) t.agent = false; /* bluetoothd restarted */
		t.dirty = true;
	}
	return 0;
}

/* ---------- agent ---------- */

static void req_clear(void) {
	sd_bus_message_unref(t.req_msg);
	t.req_msg = NULL;
	t.req = BTREQ_NONE;
	t.req_path[0] = 0;
}
static void req_reject(const char *err) {
	if (t.req_msg && t.req != BTREQ_DISPLAY)
		sd_bus_reply_method_errorf(t.req_msg, err, "Rejected by user");
	req_clear();
}

/* keep the call, answer when the user decides (sd-bus allows late replies) */
static int ask(sd_bus_message *m, int kind) {
	const char *dev = "";
	uint32_t key = 0;
	sd_bus_message_read(m, "o", &dev);
	if (kind == BTREQ_CONFIRM || kind == BTREQ_DISPLAY) sd_bus_message_read(m, "u", &key);
	if (t.req_msg) req_reject("org.bluez.Error.Canceled");
	t.req_msg = sd_bus_message_ref(m);
	t.req = kind;
	t.req_key = key;
	snprintf(t.req_path, sizeof(t.req_path), "%s", dev);
	bt_request_ui();
	bt_changed();
	if (kind == BTREQ_DISPLAY) { /* no answer expected: show the code only */
		sd_bus_reply_method_return(m, "");
		sd_bus_message_unref(t.req_msg);
		t.req_msg = NULL;
	}
	return 1;
}
static int m_confirm(sd_bus_message *m, void *u, sd_bus_error *e) { return ask(m, BTREQ_CONFIRM); }
static int m_pin(sd_bus_message *m, void *u, sd_bus_error *e) { return ask(m, BTREQ_PIN); }
static int m_passkey(sd_bus_message *m, void *u, sd_bus_error *e) { return ask(m, BTREQ_PASSKEY); }
static int m_display(sd_bus_message *m, void *u, sd_bus_error *e) { return ask(m, BTREQ_DISPLAY); }
static int m_auth(sd_bus_message *m, void *u, sd_bus_error *e) { return ask(m, BTREQ_AUTH); }
static int m_display_pin(sd_bus_message *m, void *u, sd_bus_error *e) {
	const char *dev, *pin;
	if (sd_bus_message_read(m, "os", &dev, &pin) < 0) return -EINVAL;
	if (t.req_msg) req_reject("org.bluez.Error.Canceled");
	t.req = BTREQ_DISPLAY;
	t.req_key = (uint32_t)strtoul(pin, NULL, 10);
	snprintf(t.req_path, sizeof(t.req_path), "%s", dev);
	bt_request_ui();
	bt_changed();
	return sd_bus_reply_method_return(m, "");
}
static int m_service(sd_bus_message *m, void *u, sd_bus_error *e) {
	/* services of a device the user already paired are fine (like Win11) */
	const char *dev, *uuid;
	if (sd_bus_message_read(m, "os", &dev, &uuid) < 0) return -EINVAL;
	for (int i = 0; i < t.ndev; i++)
		if (!strcmp(t.devs[i].path, dev) && t.devs[i].paired) return sd_bus_reply_method_return(m, "");
	if (!strcmp(dev, t.req_path) || is_busy(dev)) return sd_bus_reply_method_return(m, "");
	return sd_bus_reply_method_errorf(m, "org.bluez.Error.Rejected", "Not paired");
}
static int m_cancel(sd_bus_message *m, void *u, sd_bus_error *e) {
	req_clear();
	bt_changed();
	return sd_bus_reply_method_return(m, "");
}
static int m_release(sd_bus_message *m, void *u, sd_bus_error *e) {
	t.agent = false;
	return sd_bus_reply_method_return(m, "");
}

static const sd_bus_vtable agent_vtable[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("Release", "", "", m_release, 0),
	SD_BUS_METHOD("RequestPinCode", "o", "s", m_pin, 0),
	SD_BUS_METHOD("DisplayPinCode", "os", "", m_display_pin, 0),
	SD_BUS_METHOD("RequestPasskey", "o", "u", m_passkey, 0),
	SD_BUS_METHOD("DisplayPasskey", "ouq", "", m_display, 0),
	SD_BUS_METHOD("RequestConfirmation", "ou", "", m_confirm, 0),
	SD_BUS_METHOD("RequestAuthorization", "o", "", m_auth, 0),
	SD_BUS_METHOD("AuthorizeService", "os", "", m_service, 0),
	SD_BUS_METHOD("Cancel", "", "", m_cancel, 0),
	SD_BUS_VTABLE_END
};

static int on_registered(sd_bus_message *m, void *u, sd_bus_error *e) {
	if (sd_bus_message_is_method_error(m, NULL)) {
		const sd_bus_error *er = sd_bus_message_get_error(m);
		/* AlreadyExists = still registered from before: fine */
		if (!er || !er->name || strcmp(er->name, "org.bluez.Error.AlreadyExists")) {
			fprintf(stderr, "xde-bar: bluetooth agent: %s\n", er && er->message ? er->message : "?");
			return 0;
		}
	}
	t.agent = true;
	sd_bus_call_method_async(t.bus, NULL, BZ, "/org/bluez", BZ ".AgentManager1",
		"RequestDefaultAgent", NULL, NULL, "o", AGENT_PATH);
	return 0;
}
static void agent_register(void) {
	t.agent = true; /* in flight; on_signal resets it if bluetoothd goes away */
	sd_bus_call_method_async(t.bus, NULL, BZ, "/org/bluez", BZ ".AgentManager1",
		"RegisterAgent", on_registered, NULL, "os", AGENT_PATH, "KeyboardDisplay");
}

/* ---------- actions ---------- */

static int on_done(sd_bus_message *m, void *u, sd_bus_error *e) {
	char *path = u;
	set_busy(path, false);
	if (sd_bus_message_is_method_error(m, NULL)) {
		const sd_bus_error *er = sd_bus_message_get_error(m);
		fprintf(stderr, "xde-bar: bluetooth %s: %s\n", path, er && er->name ? er->name : "?");
		snprintf(t.failed, sizeof(t.failed), "%s", path);
	}
	free(path);
	/* success: the PropertiesChanged that came with it already updated the row */
	for (int i = 0; i < t.ndev; i++) {
		t.devs[i].busy = is_busy(t.devs[i].path);
		t.devs[i].failed = !strcmp(t.failed, t.devs[i].path);
	}
	bt_changed();
	return 0;
}
static int on_paired(sd_bus_message *m, void *u, sd_bus_error *e) {
	char *path = u;
	if (sd_bus_message_is_method_error(m, NULL)) return on_done(m, u, e);
	/* trust it (reconnects without asking) and connect, like Win11 does */
	sd_bus_call_method_async(t.bus, NULL, BZ, path, "org.freedesktop.DBus.Properties", "Set",
		NULL, NULL, "ssv", BZ ".Device1", "Trusted", "b", 1);
	sd_bus_call_method_async(t.bus, NULL, BZ, path, BZ ".Device1", "Connect", on_done, path, "");
	return 0;
}

void bt_activate(int i) {
	const struct bt_dev *d = bt_dev(i);
	if (!d || d->busy) return;
	char *path = strdup(d->path);
	t.failed[0] = 0;
	set_busy(path, true);
	if (d->connected)
		sd_bus_call_method_async(t.bus, NULL, BZ, path, BZ ".Device1", "Disconnect", on_done, path, "");
	else if (d->paired)
		sd_bus_call_method_async(t.bus, NULL, BZ, path, BZ ".Device1", "Connect", on_done, path, "");
	else {
		sd_bus_message *m = NULL;
		if (sd_bus_message_new_method_call(t.bus, &m, BZ, path, BZ ".Device1", "Pair") >= 0) {
			sd_bus_call_async(t.bus, NULL, m, on_paired, path, PAIR_TMO);
			sd_bus_message_unref(m);
		}
	}
	for (int k = 0; k < t.ndev; k++) t.devs[k].failed = false;
	t.devs[i].busy = true;
	bt_changed();
}

void bt_req_answer(bool yes, const char *entry) {
	if (t.req == BTREQ_NONE) return;
	if (!t.req_msg) { req_clear(); bt_changed(); return; } /* display only */
	if (!yes) req_reject("org.bluez.Error.Rejected");
	else {
		if (t.req == BTREQ_PIN) sd_bus_reply_method_return(t.req_msg, "s", entry ? entry : "");
		else if (t.req == BTREQ_PASSKEY)
			sd_bus_reply_method_return(t.req_msg, "u", (uint32_t)strtoul(entry ? entry : "0", NULL, 10));
		else sd_bus_reply_method_return(t.req_msg, "");
		req_clear();
	}
	bt_changed();
}

void bt_set_powered(bool on) {
	if (!t.ok) return;
	sd_bus_set_property(t.bus, BZ, t.adapter, BZ ".Adapter1", "Powered", NULL, "b", (int)on);
	t.dirty = true;
}

void bt_scan(bool on) {
	t.scan_wanted = on;
	if (!t.ok || !t.powered || on == t.discovering) return;
	sd_bus_call_method_async(t.bus, NULL, BZ, t.adapter, BZ ".Adapter1",
		on ? "StartDiscovery" : "StopDiscovery", NULL, NULL, "");
}

void bt_init(sd_bus *bus) {
	if (!bus) return;
	t.bus = bus;
	if (bt_agent_enabled) sd_bus_add_object_vtable(bus, NULL, AGENT_PATH, BZ ".Agent1", agent_vtable, NULL);
	sd_bus_add_match(bus, NULL, "type='signal',sender='" BZ "'", on_signal, NULL);
	sd_bus_add_match(bus, NULL, "type='signal',sender='org.freedesktop.DBus',"
		"member='NameOwnerChanged',arg0='" BZ "'", on_signal, NULL);
	refresh();
}

void bt_after_dispatch(void) {
	if (t.bus && t.dirty) refresh();
}

bool bt_ok(void) { return t.ok; }
bool bt_powered(void) { return t.powered; }
bool bt_discovering(void) { return t.discovering; }
int bt_ndev(void) { return t.ndev; }
const struct bt_dev *bt_dev(int i) { return i >= 0 && i < t.ndev ? &t.devs[i] : NULL; }
int bt_req(void) { return t.req; }
uint32_t bt_req_passkey(void) { return t.req_key; }
int bt_req_dev(void) {
	for (int i = 0; i < t.ndev; i++) if (!strcmp(t.devs[i].path, t.req_path)) return i;
	return -1;
}
