#ifndef XDE_BT_H
#define XDE_BT_H
/* BlueZ client + pairing agent on the bar's system bus connection (shared
 * with net.c, no extra thread or socket). API from bluez doc/org.bluez.*.rst:
 * Adapter1, Device1, AgentManager1 (/org/bluez), Agent1. */
#include <stdbool.h>
#include <stdint.h>
typedef struct sd_bus sd_bus;

enum { BTREQ_NONE, BTREQ_CONFIRM, BTREQ_PIN, BTREQ_PASSKEY, BTREQ_DISPLAY, BTREQ_AUTH };

struct bt_dev {
	char path[128];
	char name[64];
	char icon[32];
	bool paired, connected, busy, failed;
};

/* false before bt_init: no pairing agent (Settings leaves that to the bar) */
extern bool bt_agent_enabled;
void bt_init(sd_bus *bus);
void bt_after_dispatch(void);   /* refresh when a BlueZ signal came in */
bool bt_ok(void);               /* an adapter exists */
bool bt_powered(void);
bool bt_discovering(void);
void bt_set_powered(bool on);
void bt_scan(bool on);          /* discovery while the flyout is open */
int bt_ndev(void);
const struct bt_dev *bt_dev(int i);
void bt_activate(int i);        /* connect, disconnect or pair */
/* pending agent request (one at a time) */
int bt_req(void);
int bt_req_dev(void);           /* index of the device asking, -1 if unknown */
uint32_t bt_req_passkey(void);
void bt_req_answer(bool yes, const char *entry);
/* implemented by the UI (qs.c) */
void bt_changed(void);
void bt_request_ui(void);
#endif
