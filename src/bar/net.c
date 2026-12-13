/* Network state for the taskbar and quick settings, read from NetworkManager
 * over the system bus. Re-read on any NM signal (debounced to one refresh per
 * poll round); NM is local so the few sync calls take well under a ms. */
#define _GNU_SOURCE
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <arpa/inet.h>
#include <systemd/sd-bus.h>
#include "net.h"

#define NM "org.freedesktop.NetworkManager"
#define NMP "/org/freedesktop/NetworkManager"
#define MAXAP 32
#define MAXVPN 8
#define MAXSAVED 64
#define TMO 500000 /* us */

static struct {
	sd_bus *bus;
	bool ok, dirty, wifi_on;
	int kind, strength;
	char wdev[128], cname[64];
	unsigned speed;
	struct net_ap aps[MAXAP];
	int naps;
	struct net_vpn vpns[MAXVPN];
	int nvpn;
	struct { char ssid[64], path[128]; } saved[MAXSAVED];
	int nsaved;
	struct net_eth eths[MAXVPN];
	int neth;
	char edev[128]; /* first ethernet device */
} n;

static int get_prop(const char *path, const char *iface, const char *prop, const char *sig,
		sd_bus_message **reply) {
	return sd_bus_call_method(n.bus, NM, path, "org.freedesktop.DBus.Properties", "Get", NULL,
		reply, "ss", iface, prop) < 0 ? -1 : sd_bus_message_enter_container(*reply, 'v', sig);
}

static bool prop_str(const char *path, const char *iface, const char *prop, char *out, size_t sz) {
	sd_bus_message *r = NULL;
	const char *s = NULL;
	bool ok = get_prop(path, iface, prop, "s", &r) > 0 && sd_bus_message_read(r, "s", &s) > 0;
	if (ok) snprintf(out, sz, "%s", s);
	sd_bus_message_unref(r);
	return ok;
}
static bool prop_obj(const char *path, const char *iface, const char *prop, char *out, size_t sz) {
	sd_bus_message *r = NULL;
	const char *s = NULL;
	bool ok = get_prop(path, iface, prop, "o", &r) > 0 && sd_bus_message_read(r, "o", &s) > 0;
	if (ok) snprintf(out, sz, "%s", s);
	sd_bus_message_unref(r);
	return ok;
}
static uint32_t prop_u(const char *path, const char *iface, const char *prop, const char *sig) {
	sd_bus_message *r = NULL;
	uint32_t v = 0;
	if (get_prop(path, iface, prop, sig, &r) > 0) {
		if (*sig == 'y') { uint8_t y = 0; sd_bus_message_read(r, "y", &y); v = y; }
		else if (*sig == 'b') { int bv = 0; sd_bus_message_read(r, "b", &bv); v = bv; }
		else sd_bus_message_read(r, "u", &v);
	}
	sd_bus_message_unref(r);
	return v;
}
/* "ao" property or method result -> up to max paths */
static int read_paths(sd_bus_message *r, char (*out)[128], int max) {
	int k = 0;
	const char *p;
	if (sd_bus_message_enter_container(r, 'a', "o") <= 0) return 0;
	while (sd_bus_message_read(r, "o", &p) > 0)
		if (k < max) snprintf(out[k++], 128, "%s", p);
	sd_bus_message_exit_container(r);
	return k;
}
static int prop_paths(const char *path, const char *iface, const char *prop, char (*out)[128], int max) {
	sd_bus_message *r = NULL;
	int k = get_prop(path, iface, prop, "ao", &r) > 0 ? read_paths(r, out, max) : 0;
	sd_bus_message_unref(r);
	return k;
}

static void ssid_of(const void *d, size_t len, char *out) {
	if (len > 63) len = 63;
	memcpy(out, d, len);
	out[len] = 0;
}

/* Settings.Connection.GetSettings: a{sa{sv}}, we want connection.type/id and
 * 802-11-wireless.ssid */
static void read_settings(const char *path, char *type, char *id, char *ssid) {
	type[0] = id[0] = ssid[0] = 0;
	sd_bus_message *r = NULL;
	if (sd_bus_call_method(n.bus, NM, path, NM ".Settings.Connection", "GetSettings", NULL, &r, "") < 0)
		return;
	if (sd_bus_message_enter_container(r, 'a', "{sa{sv}}") > 0) {
		while (sd_bus_message_enter_container(r, 'e', "sa{sv}") > 0) {
			const char *grp;
			sd_bus_message_read(r, "s", &grp);
			sd_bus_message_enter_container(r, 'a', "{sv}");
			while (sd_bus_message_enter_container(r, 'e', "sv") > 0) {
				const char *k, *s;
				sd_bus_message_read(r, "s", &k);
				bool con = !strcmp(grp, "connection");
				if (con && (!strcmp(k, "type") || !strcmp(k, "id")) &&
						sd_bus_message_enter_container(r, 'v', "s") > 0) {
					sd_bus_message_read(r, "s", &s);
					snprintf(!strcmp(k, "type") ? type : id, 64, "%s", s);
					sd_bus_message_exit_container(r);
				} else if (!strcmp(grp, "802-11-wireless") && !strcmp(k, "ssid") &&
						sd_bus_message_enter_container(r, 'v', "ay") > 0) {
					const void *d;
					size_t len;
					if (sd_bus_message_read_array(r, 'y', &d, &len) >= 0) ssid_of(d, len, ssid);
					sd_bus_message_exit_container(r);
				} else sd_bus_message_skip(r, "v");
				sd_bus_message_exit_container(r);
			}
			sd_bus_message_exit_container(r);
			sd_bus_message_exit_container(r);
		}
	}
	sd_bus_message_unref(r);
}

static int ap_cmp(const void *a, const void *b) {
	const struct net_ap *x = a, *y = b;
	if (x->active != y->active) return y->active - x->active;
	return y->strength - x->strength;
}

static void refresh(void) {
	n.dirty = false;
	char paths[MAXSAVED][128];
	/* NM gone (stopped or not installed) */
	sd_bus_message *r = NULL;
	if (sd_bus_call_method(n.bus, NM, NMP, NM, "GetDevices", NULL, &r, "") < 0) {
		sd_bus_message_unref(r);
		bool was = n.ok;
		n.ok = false;
		n.naps = n.nvpn = 0;
		n.kind = NET_NONE;
		if (was) net_changed();
		return;
	}
	n.ok = true;
	char devs[16][128];
	int ndev = read_paths(r, devs, 16);
	sd_bus_message_unref(r);
	n.wifi_on = prop_u(NMP, NM, "WirelessEnabled", "b");
	/* saved connections: wifi ssids and vpns */
	n.nsaved = n.nvpn = n.neth = 0;
	r = NULL;
	if (sd_bus_call_method(n.bus, NM, NMP "/Settings", NM ".Settings", "ListConnections", NULL, &r, "") >= 0) {
		int k = read_paths(r, paths, MAXSAVED);
		for (int i = 0; i < k; i++) {
			char type[64], id[64], ssid[64];
			read_settings(paths[i], type, id, ssid);
			if (!strcmp(type, "802-11-wireless") && ssid[0] && n.nsaved < MAXSAVED) {
				snprintf(n.saved[n.nsaved].ssid, 64, "%s", ssid);
				snprintf(n.saved[n.nsaved++].path, 128, "%s", paths[i]);
			} else if (!strcmp(type, "802-3-ethernet") && n.neth < MAXVPN) {
				struct net_eth *e = &n.eths[n.neth++];
				snprintf(e->id, sizeof(e->id), "%s", id[0] ? id : "Wired connection");
				snprintf(e->path, sizeof(e->path), "%s", paths[i]);
				e->active[0] = 0;
			} else if ((!strcmp(type, "vpn") || !strcmp(type, "wireguard")) && n.nvpn < MAXVPN) {
				struct net_vpn *v = &n.vpns[n.nvpn++];
				snprintf(v->id, sizeof(v->id), "%s", id[0] ? id : type);
				snprintf(v->path, sizeof(v->path), "%s", paths[i]);
				v->active[0] = 0;
			}
		}
	}
	sd_bus_message_unref(r);
	/* active connections: which vpn is on, what kind the primary is */
	int nact = prop_paths(NMP, NM, "ActiveConnections", paths, MAXSAVED);
	char fallback[64] = "", wspec[128] = "";
	for (int i = 0; i < nact; i++) {
		char conn[128], ty[64] = "";
		if (!prop_obj(paths[i], NM ".Connection.Active", "Connection", conn, sizeof(conn))) continue;
		/* PrimaryConnection can be "/" for a moment (and on minimal setups):
		 * then the first activated wifi/ethernet connection decides */
		if (!fallback[0] && prop_u(paths[i], NM ".Connection.Active", "State", "u") == 2 &&
				prop_str(paths[i], NM ".Connection.Active", "Type", ty, sizeof(ty)) &&
				(!strcmp(ty, "802-11-wireless") || !strcmp(ty, "802-3-ethernet")))
			snprintf(fallback, sizeof(fallback), "%s", ty);
		/* the AP an activated wifi connection uses, for when ActiveAccessPoint lags */
		if (!wspec[0] && ty[0] && !strcmp(ty, "802-11-wireless"))
			prop_obj(paths[i], NM ".Connection.Active", "SpecificObject", wspec, sizeof(wspec));
		for (int v = 0; v < n.neth; v++)
			if (!strcmp(n.eths[v].path, conn)) snprintf(n.eths[v].active, 128, "%s", paths[i]);
		for (int v = 0; v < n.nvpn; v++)
			if (!strcmp(n.vpns[v].path, conn)) snprintf(n.vpns[v].active, 128, "%s", paths[i]);
	}
	char prim[128] = "", ptype[64] = "";
	if (prop_obj(NMP, NM, "PrimaryConnection", prim, sizeof(prim)) && strcmp(prim, "/"))
		prop_str(prim, NM ".Connection.Active", "Type", ptype, sizeof(ptype));
	if (!ptype[0]) snprintf(ptype, sizeof(ptype), "%s", fallback);
	n.kind = !strcmp(ptype, "802-11-wireless") ? NET_WIFI :
		!strcmp(ptype, "802-3-ethernet") ? NET_WIRED : NET_NONE;
	/* name + link speed of the primary connection, for the flyout row */
	n.cname[0] = 0;
	n.speed = 0;
	if (prim[0] && strcmp(prim, "/")) {
		prop_str(prim, NM ".Connection.Active", "Id", n.cname, sizeof(n.cname));
		char pdev[1][128];
		if (n.kind == NET_WIRED && prop_paths(prim, NM ".Connection.Active", "Devices", pdev, 1) > 0)
			n.speed = prop_u(pdev[0], NM ".Device.Wired", "Speed", "u");
	}
	/* wifi device + access points (one entry per ssid, strongest wins) */
	n.wdev[0] = n.edev[0] = 0;
	n.naps = 0;
	n.strength = 0;
	for (int d = 0; d < ndev; d++) {
		uint32_t ty = prop_u(devs[d], NM ".Device", "DeviceType", "u");
		if (ty == 2 && !n.wdev[0]) snprintf(n.wdev, sizeof(n.wdev), "%s", devs[d]);
		if (ty == 1 && !n.edev[0]) snprintf(n.edev, sizeof(n.edev), "%s", devs[d]);
	}
	if (n.wdev[0] && n.wifi_on) {
		char act[128] = "";
		if (!prop_obj(n.wdev, NM ".Device.Wireless", "ActiveAccessPoint", act, sizeof(act)) ||
				!strcmp(act, "/") || !act[0])
			snprintf(act, sizeof(act), "%s", n.kind == NET_WIFI ? wspec : "");
		int k = prop_paths(n.wdev, NM ".Device.Wireless", "AccessPoints", paths, MAXAP);
		for (int i = 0; i < k; i++) {
			sd_bus_message *m = NULL;
			const void *d;
			size_t len;
			char ssid[64] = "";
			if (get_prop(paths[i], NM ".AccessPoint", "Ssid", "ay", &m) > 0 &&
					sd_bus_message_read_array(m, 'y', &d, &len) >= 0) ssid_of(d, len, ssid);
			sd_bus_message_unref(m);
			if (!ssid[0]) continue; /* hidden network */
			int st = prop_u(paths[i], NM ".AccessPoint", "Strength", "y");
			bool active = !strcmp(paths[i], act);
			struct net_ap *a = NULL;
			for (int j = 0; j < n.naps; j++) if (!strcmp(n.aps[j].ssid, ssid)) a = &n.aps[j];
			if (a && !active && st <= a->strength) continue;
			if (!a) { if (n.naps == MAXAP) continue; a = &n.aps[n.naps++]; memset(a, 0, sizeof(*a)); }
			snprintf(a->ssid, sizeof(a->ssid), "%s", ssid);
			snprintf(a->path, sizeof(a->path), "%s", paths[i]);
			a->strength = st;
			a->active = active || a->active;
			a->secure = prop_u(paths[i], NM ".AccessPoint", "Flags", "u") & 1 ||
				prop_u(paths[i], NM ".AccessPoint", "WpaFlags", "u") ||
				prop_u(paths[i], NM ".AccessPoint", "RsnFlags", "u");
			a->saved = false;
			for (int s = 0; s < n.nsaved; s++) if (!strcmp(n.saved[s].ssid, ssid)) a->saved = true;
			if (active) n.strength = st;
		}
		qsort(n.aps, n.naps, sizeof(*n.aps), ap_cmp);
	}
	net_changed();
}

static int on_signal(sd_bus_message *m, void *ud, sd_bus_error *e) {
	/* only state changes count: NM's own interfaces and property changes
	 * (a test double may also signal every call it gets, that must not loop) */
	const char *i = sd_bus_message_get_interface(m);
	if (i && (!strncmp(i, NM, strlen(NM)) || !strcmp(i, "org.freedesktop.DBus.Properties") ||
			!strcmp(i, "org.freedesktop.DBus.ObjectManager") || !strcmp(i, "org.freedesktop.DBus")))
		n.dirty = true;
	return 0;
}

bool net_init(void) {
	if (sd_bus_open_system(&n.bus) < 0) {
		fprintf(stderr, "xde-bar: no system bus, network off\n");
		n.bus = NULL;
		return false;
	}
	/* every signal NM sends (PropertiesChanged on any object, AccessPointAdded,
	 * StateChanged...) plus NM appearing/disappearing */
	sd_bus_add_match(n.bus, NULL, "type='signal',sender='" NM "'", on_signal, NULL);
	sd_bus_add_match(n.bus, NULL, "type='signal',sender='org.freedesktop.DBus',"
		"member='NameOwnerChanged',arg0='" NM "'", on_signal, NULL);
	refresh();
	return n.ok;
}

void net_pollfd(struct pollfd *p) {
	if (!n.bus) { *p = (struct pollfd){ .fd = -1 }; return; }
	*p = (struct pollfd){ .fd = sd_bus_get_fd(n.bus), .events = sd_bus_get_events(n.bus) };
}

void net_dispatch(struct pollfd *p) {
	if (!n.bus) return;
	while (sd_bus_process(n.bus, NULL) > 0) {}
	if (n.dirty) refresh();
}

struct sd_bus *net_bus(void) { return n.bus; }
const char *net_name(void) { return n.cname; }
unsigned net_speed(void) { return n.speed; }
bool net_ok(void) { return n.ok; }
int net_kind(void) { return n.kind; }
int net_strength(void) { return n.strength; }
bool net_has_wifi(void) { return n.wdev[0] != 0; }
bool net_wifi_enabled(void) { return n.wifi_on; }
int net_naps(void) { return n.naps; }
const struct net_ap *net_ap(int i) { return i >= 0 && i < n.naps ? &n.aps[i] : NULL; }
int net_nvpn(void) { return n.nvpn; }
const struct net_vpn *net_vpn(int i) { return i >= 0 && i < n.nvpn ? &n.vpns[i] : NULL; }

void net_set_wifi(bool on) {
	sd_bus_set_property(n.bus, NM, NMP, NM, "WirelessEnabled", NULL, "b", (int)on);
	n.dirty = true;
}

bool net_connect(int i, const char *psk) {
	const struct net_ap *a = net_ap(i);
	if (!a) return true;
	for (int s = 0; s < n.nsaved; s++)
		if (!strcmp(n.saved[s].ssid, a->ssid)) {
			sd_bus_call_method_async(n.bus, NULL, NM, NMP, NM, "ActivateConnection", NULL, NULL,
				"ooo", n.saved[s].path, n.wdev, a->path);
			return true;
		}
	if (a->secure && (!psk || !*psk)) return false;
	/* new network: let NM fill in the rest from the AP (like nmcli/GNOME) */
	sd_bus_message *m = NULL;
	if (sd_bus_message_new_method_call(n.bus, &m, NM, NMP, NM, "AddAndActivateConnection") < 0)
		return true;
	/* the ssid is an ay inside a variant: built by hand */
	sd_bus_message_open_container(m, 'a', "{sa{sv}}");
	sd_bus_message_open_container(m, 'e', "sa{sv}");
	sd_bus_message_append(m, "s", "802-11-wireless");
	sd_bus_message_open_container(m, 'a', "{sv}");
	sd_bus_message_open_container(m, 'e', "sv");
	sd_bus_message_append(m, "s", "ssid");
	sd_bus_message_open_container(m, 'v', "ay");
	sd_bus_message_append_array(m, 'y', a->ssid, strlen(a->ssid));
	sd_bus_message_close_container(m);
	sd_bus_message_close_container(m);
	sd_bus_message_close_container(m);
	sd_bus_message_close_container(m);
	if (a->secure)
		sd_bus_message_append(m, "{sa{sv}}", "802-11-wireless-security", 2,
			"key-mgmt", "s", "wpa-psk", "psk", "s", psk);
	sd_bus_message_close_container(m);
	sd_bus_message_append(m, "oo", n.wdev, a->path);
	sd_bus_call_async(n.bus, NULL, m, NULL, NULL, 0);
	sd_bus_message_unref(m);
	return true;
}

static void deactivate_conn(const char *settings_path) {
	char act[MAXSAVED][128];
	int k = prop_paths(NMP, NM, "ActiveConnections", act, MAXSAVED);
	for (int i = 0; i < k; i++) {
		char conn[128];
		if (prop_obj(act[i], NM ".Connection.Active", "Connection", conn, sizeof(conn)) &&
				!strcmp(conn, settings_path))
			sd_bus_call_method_async(n.bus, NULL, NM, NMP, NM, "DeactivateConnection", NULL, NULL,
				"o", act[i]);
	}
}

void net_disconnect(int i) {
	const struct net_ap *a = net_ap(i);
	if (!a) return;
	for (int s = 0; s < n.nsaved; s++)
		if (!strcmp(n.saved[s].ssid, a->ssid)) deactivate_conn(n.saved[s].path);
}

void net_vpn_toggle(int i) {
	const struct net_vpn *v = net_vpn(i);
	if (!v) return;
	if (v->active[0])
		sd_bus_call_method_async(n.bus, NULL, NM, NMP, NM, "DeactivateConnection", NULL, NULL,
			"o", v->active);
	else
		sd_bus_call_method_async(n.bus, NULL, NM, NMP, NM, "ActivateConnection", NULL, NULL,
			"ooo", v->path, "/", "/");
}

/* ---------- Ethernet ---------- */

int net_neth(void) { return n.neth; }
const struct net_eth *net_eth(int i) { return i >= 0 && i < n.neth ? &n.eths[i] : NULL; }

void net_eth_toggle(int i) {
	const struct net_eth *e = net_eth(i);
	if (!e) return;
	if (e->active[0])
		sd_bus_call_method_async(n.bus, NULL, NM, NMP, NM, "DeactivateConnection", NULL, NULL, "o", e->active);
	else
		sd_bus_call_method_async(n.bus, NULL, NM, NMP, NM, "ActivateConnection", NULL, NULL,
			"ooo", e->path, n.edev[0] ? n.edev : "/", "/");
}

/* aa{sv} with an "address" string (+ "prefix" u) -> "a/p, b" */
static void addr_list(const char *path, const char *iface, const char *prop, char *out, size_t sz,
		bool skip_ll) {
	out[0] = 0;
	sd_bus_message *r = NULL;
	if (get_prop(path, iface, prop, "aa{sv}", &r) <= 0) { sd_bus_message_unref(r); return; }
	size_t used = 0;
	if (sd_bus_message_enter_container(r, 'a', "a{sv}") > 0) {
		while (sd_bus_message_enter_container(r, 'a', "{sv}") > 0) {
			const char *a = NULL;
			uint32_t pfx = 0;
			while (sd_bus_message_enter_container(r, 'e', "sv") > 0) {
				const char *k;
				sd_bus_message_read(r, "s", &k);
				if (!strcmp(k, "address") && sd_bus_message_enter_container(r, 'v', "s") > 0) {
					sd_bus_message_read(r, "s", &a);
					sd_bus_message_exit_container(r);
				} else if (!strcmp(k, "prefix") && sd_bus_message_enter_container(r, 'v', "u") > 0) {
					sd_bus_message_read(r, "u", &pfx);
					sd_bus_message_exit_container(r);
				} else sd_bus_message_skip(r, "v");
				sd_bus_message_exit_container(r);
			}
			sd_bus_message_exit_container(r);
			if (!a || (skip_ll && !strncasecmp(a, "fe80", 4)) || used + 4 >= sz) continue;
			used += snprintf(out + used, sz - used, pfx ? "%s%s/%u" : "%s%s", used ? ", " : "", a, pfx);
			if (used >= sz) used = sz - 1;
		}
	}
	sd_bus_message_unref(r);
}

void net_wired_details(struct net_wired_info *o) {
	memset(o, 0, sizeof(*o));
	if (!n.ok || !n.edev[0]) return;
	prop_str(n.edev, NM ".Device", "Interface", o->iface, sizeof(o->iface));
	if (!prop_str(n.edev, NM ".Device", "HwAddress", o->mac, sizeof(o->mac)))
		prop_str(n.edev, NM ".Device.Wired", "HwAddress", o->mac, sizeof(o->mac));
	o->speed = prop_u(n.edev, NM ".Device.Wired", "Speed", "u");
	o->up = prop_u(n.edev, NM ".Device", "State", "u") == 100;
	char cfg[128];
	if (prop_obj(n.edev, NM ".Device", "Ip4Config", cfg, sizeof(cfg)) && strcmp(cfg, "/")) {
		addr_list(cfg, NM ".IP4Config", "AddressData", o->ip4, sizeof(o->ip4), false);
		prop_str(cfg, NM ".IP4Config", "Gateway", o->gw4, sizeof(o->gw4));
		addr_list(cfg, NM ".IP4Config", "NameserverData", o->dns, sizeof(o->dns), false);
	}
	if (prop_obj(n.edev, NM ".Device", "Ip6Config", cfg, sizeof(cfg)) && strcmp(cfg, "/"))
		addr_list(cfg, NM ".IP6Config", "AddressData", o->ip6, sizeof(o->ip6), true);
}

bool net_eth_get_ipv4(int i, struct net_ipv4 *o) {
	memset(o, 0, sizeof(*o));
	o->prefix = 24;
	const struct net_eth *e = net_eth(i);
	sd_bus_message *r = NULL;
	if (!e || sd_bus_call_method(n.bus, NM, e->path, NM ".Settings.Connection", "GetSettings", NULL, &r, "") < 0) {
		sd_bus_message_unref(r);
		return false;
	}
	if (sd_bus_message_enter_container(r, 'a', "{sa{sv}}") > 0)
		while (sd_bus_message_enter_container(r, 'e', "sa{sv}") > 0) {
			const char *grp;
			sd_bus_message_read(r, "s", &grp);
			if (strcmp(grp, "ipv4")) { sd_bus_message_skip(r, "a{sv}"); sd_bus_message_exit_container(r); continue; }
			sd_bus_message_enter_container(r, 'a', "{sv}");
			while (sd_bus_message_enter_container(r, 'e', "sv") > 0) {
				const char *k, *s;
				sd_bus_message_read(r, "s", &k);
				if (!strcmp(k, "method") && sd_bus_message_enter_container(r, 'v', "s") > 0) {
					sd_bus_message_read(r, "s", &s);
					o->manual = !strcmp(s, "manual");
					sd_bus_message_exit_container(r);
				} else if (!strcmp(k, "gateway") && sd_bus_message_enter_container(r, 'v', "s") > 0) {
					sd_bus_message_read(r, "s", &s);
					snprintf(o->gw, sizeof(o->gw), "%s", s);
					sd_bus_message_exit_container(r);
				} else if (!strcmp(k, "address-data") && sd_bus_message_enter_container(r, 'v', "aa{sv}") > 0) {
					sd_bus_message_enter_container(r, 'a', "a{sv}");
					while (sd_bus_message_enter_container(r, 'a', "{sv}") > 0) {
						while (sd_bus_message_enter_container(r, 'e', "sv") > 0) {
							const char *kk;
							sd_bus_message_read(r, "s", &kk);
							uint32_t p;
							if (!strcmp(kk, "address") && sd_bus_message_enter_container(r, 'v', "s") > 0) {
								sd_bus_message_read(r, "s", &s);
								if (!o->addr[0]) snprintf(o->addr, sizeof(o->addr), "%s", s);
								sd_bus_message_exit_container(r);
							} else if (!strcmp(kk, "prefix") && sd_bus_message_enter_container(r, 'v', "u") > 0) {
								sd_bus_message_read(r, "u", &p);
								o->prefix = (int)p;
								sd_bus_message_exit_container(r);
							} else sd_bus_message_skip(r, "v");
							sd_bus_message_exit_container(r);
						}
						sd_bus_message_exit_container(r);
					}
					sd_bus_message_exit_container(r);
					sd_bus_message_exit_container(r);
				} else if (!strcmp(k, "dns") && sd_bus_message_enter_container(r, 'v', "au") > 0) {
					const void *d;
					size_t len;
					if (sd_bus_message_read_array(r, 'u', &d, &len) >= 0) {
						const uint32_t *u = d;
						size_t used = 0;
						for (size_t j = 0; j < len / 4 && used + 20 < sizeof(o->dns); j++) {
							char b[INET_ADDRSTRLEN];
							struct in_addr ia = { .s_addr = u[j] };
							inet_ntop(AF_INET, &ia, b, sizeof(b));
							used += snprintf(o->dns + used, sizeof(o->dns) - used, "%s%s", used ? ", " : "", b);
						}
						o->own_dns = len > 0;
					}
					sd_bus_message_exit_container(r);
				} else sd_bus_message_skip(r, "v");
				sd_bus_message_exit_container(r);
			}
			sd_bus_message_exit_container(r);
			sd_bus_message_exit_container(r);
		}
	sd_bus_message_unref(r);
	return true;
}

static bool ip4_ok(const char *s) { struct in_addr a; return inet_pton(AF_INET, s, &a) == 1; }

/* GetSettings -> same dict with a new ipv4 group -> Update (saved to disk) ->
 * activate again so the new addresses apply now */
bool net_eth_set_ipv4(int i, const struct net_ipv4 *in) {
	const struct net_eth *e = net_eth(i);
	if (!e) return false;
	uint32_t dns[8];
	int ndns = 0;
	char tmp[160];
	snprintf(tmp, sizeof(tmp), "%s", in->dns);
	for (char *t = strtok(tmp, ", ;"); t && ndns < 8; t = strtok(NULL, ", ;")) {
		struct in_addr a;
		if (inet_pton(AF_INET, t, &a) != 1) return false;
		dns[ndns++] = a.s_addr; /* NM wants network byte order */
	}
	if (in->manual && (!ip4_ok(in->addr) || in->prefix < 1 || in->prefix > 32 ||
			(in->gw[0] && !ip4_ok(in->gw)))) return false;
	sd_bus_message *r = NULL, *m = NULL;
	if (sd_bus_call_method(n.bus, NM, e->path, NM ".Settings.Connection", "GetSettings", NULL, &r, "") < 0 ||
			sd_bus_message_new_method_call(n.bus, &m, NM, e->path, NM ".Settings.Connection", "Update") < 0) {
		sd_bus_message_unref(r);
		return false;
	}
	sd_bus_message_open_container(m, 'a', "{sa{sv}}");
	if (sd_bus_message_enter_container(r, 'a', "{sa{sv}}") > 0)
		while (sd_bus_message_enter_container(r, 'e', "sa{sv}") > 0) {
			const char *grp;
			sd_bus_message_read(r, "s", &grp);
			if (!strcmp(grp, "ipv4")) sd_bus_message_skip(r, "a{sv}");
			else {
				sd_bus_message_open_container(m, 'e', "sa{sv}");
				sd_bus_message_append(m, "s", grp);
				sd_bus_message_copy(m, r, false);
				sd_bus_message_close_container(m);
			}
			sd_bus_message_exit_container(r);
		}
	sd_bus_message_open_container(m, 'e', "sa{sv}");
	sd_bus_message_append(m, "s", "ipv4");
	sd_bus_message_open_container(m, 'a', "{sv}");
	sd_bus_message_append(m, "{sv}", "method", "s", in->manual ? "manual" : "auto");
	if (in->manual) {
		sd_bus_message_open_container(m, 'e', "sv");
		sd_bus_message_append(m, "s", "address-data");
		sd_bus_message_open_container(m, 'v', "aa{sv}");
		sd_bus_message_open_container(m, 'a', "a{sv}");
		sd_bus_message_append(m, "a{sv}", 2, "address", "s", in->addr, "prefix", "u", (uint32_t)in->prefix);
		sd_bus_message_close_container(m);
		sd_bus_message_close_container(m);
		sd_bus_message_close_container(m);
		if (in->gw[0]) sd_bus_message_append(m, "{sv}", "gateway", "s", in->gw);
	}
	if (ndns) {
		sd_bus_message_open_container(m, 'e', "sv");
		sd_bus_message_append(m, "s", "dns");
		sd_bus_message_open_container(m, 'v', "au");
		sd_bus_message_append_array(m, 'u', dns, ndns * sizeof(uint32_t));
		sd_bus_message_close_container(m);
		sd_bus_message_close_container(m);
		if (!in->manual) sd_bus_message_append(m, "{sv}", "ignore-auto-dns", "b", 1);
	}
	sd_bus_message_close_container(m);
	sd_bus_message_close_container(m);
	sd_bus_message_close_container(m);
	sd_bus_message_unref(r);
	sd_bus_error err = SD_BUS_ERROR_NULL;
	int rc = sd_bus_call(n.bus, m, TMO, &err, NULL);
	sd_bus_message_unref(m);
	if (rc < 0) { fprintf(stderr, "xde: ipv4 update failed: %s\n", err.message ? err.message : "?"); sd_bus_error_free(&err); return false; }
	sd_bus_call_method_async(n.bus, NULL, NM, NMP, NM, "ActivateConnection", NULL, NULL,
		"ooo", e->path, n.edev[0] ? n.edev : "/", "/");
	n.dirty = true;
	return true;
}
