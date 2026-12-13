#ifndef XDE_NET_H
#define XDE_NET_H
/* NetworkManager client (system bus, sd-bus, no thread). API checked against
 * networkmanager.dev/docs/api/latest (Manager, Device.Wireless, AccessPoint,
 * Settings, Settings.Connection, Connection.Active). */
#include <stdbool.h>
struct pollfd;

enum { NET_NONE, NET_WIRED, NET_WIFI };

struct net_ap {
	char ssid[64];
	char path[128];
	int strength;     /* 0..100 */
	bool secure, active, saved;
};
struct net_vpn {
	char id[64];
	char path[128];   /* settings connection */
	char active[128]; /* active connection, "" when off */
};

bool net_init(void);
struct sd_bus *net_bus(void); /* shared system bus (bt.c), NULL without one */
void net_pollfd(struct pollfd *p);
void net_dispatch(struct pollfd *p);
bool net_ok(void);
int net_kind(void);
int net_strength(void);
const char *net_name(void);    /* primary connection id, "" if none */
unsigned net_speed(void);      /* wired link speed in Mb/s, 0 unknown */         /* active AP, 0 when not on Wi-Fi */
bool net_has_wifi(void);
bool net_wifi_enabled(void);
void net_set_wifi(bool on);
int net_naps(void);
const struct net_ap *net_ap(int i);
int net_nvpn(void);
const struct net_vpn *net_vpn(int i);
/* returns false when a password is needed (secure and not saved) */
bool net_connect(int i, const char *psk);
void net_disconnect(int i);
void net_vpn_toggle(int i);
/* implemented by the UI (qs.c) */
void net_changed(void);
#endif
