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
/* Ethernet, like KDE's connection editor: profiles, live details, IPv4 */
struct net_eth {
	char id[64], path[128];
	char active[128]; /* active connection, "" when off */
};
struct net_wired_info {
	char iface[32], mac[32], ip4[48], gw4[48], dns[160], ip6[80];
	unsigned speed;
	bool up;
};
struct net_ipv4 {
	bool manual, own_dns;
	char addr[48], gw[48], dns[160]; /* dns: comma separated */
	int prefix;
};
int net_neth(void);
const struct net_eth *net_eth(int i);
void net_eth_toggle(int i);
/* reads the wired device (slow-ish sync calls: only the settings app uses it) */
void net_wired_details(struct net_wired_info *out);
bool net_eth_get_ipv4(int i, struct net_ipv4 *out);
/* saves to disk and re-activates the profile; returns false on bad input */
bool net_eth_set_ipv4(int i, const struct net_ipv4 *in);
/* implemented by the UI (qs.c) */
void net_changed(void);
#endif
