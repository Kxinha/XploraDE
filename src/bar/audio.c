/* PipeWire volume/output control for xde-bar.
 * Mirrors what WirePlumber's mixer-api and wpctl do (checked in the WirePlumber
 * source, modules/module-mixer-api.c and module-default-streams-api.c):
 *  - volume/mute go to the device Route param (index, device, props, save=true)
 *    when the sink node belongs to a device route, else to the node Props param;
 *  - values on the wire are linear, the UI uses a cubic scale (cbrt);
 *  - default output = metadata "default", key "default.configured.audio.sink",
 *    type "Spa:String:JSON", value {"name":"<node.name>"}; the effective sink
 *    is published as "default.audio.sink" in the same format.
 * The pw_loop fd is driven by the bar poll loop: no pw_thread_loop. */
#define _GNU_SOURCE
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pipewire/pipewire.h>
#include <pipewire/extensions/metadata.h>
#include <spa/param/props.h>
#include <spa/param/route.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>
#include <spa/pod/parser.h>
#include <spa/utils/json.h>
#include "shell.h"
#include "audio.h"

#define MAXSINK 48
#define MAXDEV 16
#define MAXCH 64

struct route { int index, device; float vol[MAXCH]; int nch; bool mute, has_vol; };

struct dev {
	uint32_t id;
	struct pw_device *proxy;
	struct spa_hook listener;
	struct route routes[8];
	int nroutes;
	struct route pending[8];
	int npending;
	int sync_seq;
};

struct sinkx {
	struct audio_sink pub;
	int kind;             /* AK_SINK, AK_SOURCE, AK_STREAM */
	uint32_t id;
	struct pw_node *proxy;
	struct spa_hook listener;
	uint32_t device_id;   /* SPA_ID_INVALID if none */
	int profile_device;   /* card.profile.device, -1 if none */
	float vol[MAXCH];
	int nch;
	bool mute, has_vol;
};

static struct {
	struct pw_loop *loop;
	struct pw_context *ctx;
	struct pw_core *core;
	struct spa_hook core_listener;
	struct pw_registry *reg;
	struct spa_hook reg_listener;
	struct pw_metadata *md;
	struct spa_hook md_listener;
	uint32_t md_id;
	struct sinkx sinks[MAXSINK];
	int nsinks;
	struct dev devs[MAXDEV];
	int ndevs;
	char def_name[256], def_src[256];
	char cfg_name[256], cfg_src[256]; /* configured choice, used until WirePlumber publishes the effective one */
	bool ok;
} a = { .md_id = SPA_ID_INVALID };

/* ---------- lookup ---------- */

static struct sinkx *sink_by_id(uint32_t id) {
	for (int i = 0; i < a.nsinks; i++) if (a.sinks[i].id == id) return &a.sinks[i];
	return NULL;
}
static struct dev *dev_by_id(uint32_t id) {
	for (int i = 0; i < a.ndevs; i++) if (a.devs[i].id == id) return &a.devs[i];
	return NULL;
}
static struct route *route_for(struct sinkx *s, struct dev **out) {
	if (s->device_id == SPA_ID_INVALID || s->profile_device < 0) return NULL;
	struct dev *d = dev_by_id(s->device_id);
	if (!d) return NULL;
	for (int i = 0; i < d->nroutes; i++) {
		if (d->routes[i].device == s->profile_device && d->routes[i].has_vol) {
			if (out) *out = d;
			return &d->routes[i];
		}
	}
	return NULL;
}

/* i-th node of a kind (sinks, sources and app streams share one array) */
static struct sinkx *nth(int kind, int i) {
	for (int k = 0; k < a.nsinks; k++)
		if (a.sinks[k].kind == kind && i-- == 0) return &a.sinks[k];
	return NULL;
}
int audio_n(int kind) {
	int n = 0;
	for (int k = 0; k < a.nsinks; k++) n += a.sinks[k].kind == kind;
	return n;
}
const struct audio_sink *audio_node(int kind, int i) {
	struct sinkx *s = nth(kind, i);
	return s ? &s->pub : NULL;
}
int audio_default_of(int kind) {
	const char *want = kind == AK_SOURCE ? (a.def_src[0] ? a.def_src : a.cfg_src) :
		(a.def_name[0] ? a.def_name : a.cfg_name);
	int n = audio_n(kind);
	for (int i = 0; i < n; i++)
		if (!strcmp(nth(kind, i)->pub.name, want)) return i;
	return n ? 0 : -1;
}
int audio_default(void) { return audio_default_of(AK_SINK); }
int audio_nsinks(void) { return audio_n(AK_SINK); }
const struct audio_sink *audio_sink(int i) { return audio_node(AK_SINK, i); }
bool audio_ok(void) { return a.ok && audio_n(AK_SINK) > 0; }

static void volume_of(struct sinkx *s, float *vol, bool *mute) {
	struct route *r = route_for(s, NULL);
	const float *v = r ? r->vol : s->vol;
	int n = r ? r->nch : s->nch;
	*mute = r ? r->mute : s->mute;
	float sum = 0;
	for (int i = 0; i < n; i++) sum += v[i];
	float lin = n ? sum / n : 0;
	*vol = lin <= 0 ? 0 : cbrtf(lin);
}

float audio_vol_of(int kind, int i) {
	struct sinkx *s = nth(kind, i);
	if (!s) return 0;
	float v; bool m;
	volume_of(s, &v, &m);
	return v;
}
bool audio_mute_of(int kind, int i) {
	struct sinkx *s = nth(kind, i);
	if (!s) return false;
	float v; bool m;
	volume_of(s, &v, &m);
	return m;
}
float audio_volume(void) { return audio_vol_of(AK_SINK, audio_default()); }
bool audio_muted(void) { return audio_mute_of(AK_SINK, audio_default()); }

/* ---------- param parsing ---------- */

static bool parse_props(const struct spa_pod *pod, float *vol, int *nch, bool *mute) {
	if (!spa_pod_is_object(pod)) return false;
	bool any = false;
	const struct spa_pod_prop *p;
	struct spa_pod_object *obj = (struct spa_pod_object *)pod;
	SPA_POD_OBJECT_FOREACH(obj, p) {
		if (p->key == SPA_PROP_channelVolumes) {
			uint32_t n = spa_pod_copy_array(&p->value, SPA_TYPE_Float, vol, MAXCH);
			if (n > 0) { *nch = n; any = true; }
		} else if (p->key == SPA_PROP_mute) {
			bool m;
			if (spa_pod_get_bool(&p->value, &m) == 0) *mute = m;
		}
	}
	return any;
}

static void changed(void) { audio_changed(); }

/* ---------- node ---------- */

static void node_param(void *data, int seq, uint32_t id, uint32_t index, uint32_t next,
		const struct spa_pod *param) {
	struct sinkx *s = data;
	if (id != SPA_PARAM_Props || !param) return;
	float vol[MAXCH]; int nch = 0; bool mute = s->mute;
	if (parse_props(param, vol, &nch, &mute)) {
		memcpy(s->vol, vol, sizeof(vol));
		s->nch = nch;
		s->has_vol = true;
	}
	s->mute = mute;
	changed();
}
static const struct pw_node_events node_events = {
	PW_VERSION_NODE_EVENTS, .param = node_param,
};

/* ---------- device ---------- */

static void dev_info(void *data, const struct pw_device_info *info) {
	struct dev *d = data;
	for (uint32_t i = 0; i < info->n_params; i++) {
		if (info->params[i].id != SPA_PARAM_Route) continue;
		if (!(info->params[i].flags & SPA_PARAM_INFO_READ)) continue;
		/* re-enumerate routes; results arrive through dev_param */
		d->npending = 0;
		pw_device_enum_params(d->proxy, 0, SPA_PARAM_Route, 0, UINT32_MAX, NULL);
		d->sync_seq = pw_core_sync(a.core, PW_ID_CORE, 0);
	}
}
static void dev_param(void *data, int seq, uint32_t id, uint32_t index, uint32_t next,
		const struct spa_pod *param) {
	struct dev *d = data;
	if (id != SPA_PARAM_Route || !param || d->npending >= 8) return;
	struct route r = { .index = -1, .device = -1 };
	const struct spa_pod *props = NULL;
	if (spa_pod_parse_object(param, SPA_TYPE_OBJECT_ParamRoute, NULL,
			SPA_PARAM_ROUTE_index, SPA_POD_Int(&r.index),
			SPA_PARAM_ROUTE_device, SPA_POD_Int(&r.device),
			SPA_PARAM_ROUTE_props, SPA_POD_OPT_Pod(&props)) < 0) return;
	if (props) r.has_vol = parse_props(props, r.vol, &r.nch, &r.mute);
	d->pending[d->npending++] = r;
}
static const struct pw_device_events dev_events = {
	PW_VERSION_DEVICE_EVENTS, .info = dev_info, .param = dev_param,
};

static void core_done(void *data, uint32_t id, int seq) {
	struct dev *d = NULL;
	for (int i = 0; i < a.ndevs; i++) if (a.devs[i].sync_seq == seq) d = &a.devs[i];
	if (!d) return;
	d->sync_seq = -1;
	memcpy(d->routes, d->pending, sizeof(d->pending));
	d->nroutes = d->npending;
	changed();
}

/* ---------- metadata ---------- */

static bool json_name(const char *json, char *out, size_t len) {
	struct spa_json it[2];
	char key[64];
	spa_json_init(&it[0], json, strlen(json));
	if (spa_json_enter_object(&it[0], &it[1]) <= 0) return false;
	while (spa_json_get_string(&it[1], key, sizeof(key)) > 0) {
		if (!strcmp(key, "name")) return spa_json_get_string(&it[1], out, len) > 0;
		const char *v;
		if (spa_json_next(&it[1], &v) <= 0) break;
	}
	return false;
}

static int md_property(void *data, uint32_t subject, const char *key, const char *type,
		const char *value) {
	if (subject != PW_ID_CORE) return 0;
	if (key && !strcmp(key, "default.audio.sink")) {
		if (!value || !json_name(value, a.def_name, sizeof(a.def_name))) a.def_name[0] = 0;
		changed();
	} else if (key && (!strcmp(key, "default.configured.audio.sink") || !strcmp(key, "default.configured.audio.source"))) {
		char *dst = strstr(key, "source") ? a.cfg_src : a.cfg_name;
		if (!value || !json_name(value, dst, 256)) dst[0] = 0;
		changed();
	} else if (key && !strcmp(key, "default.audio.source")) {
		if (!value || !json_name(value, a.def_src, sizeof(a.def_src))) a.def_src[0] = 0;
		changed();
	}
	return 0;
}
static const struct pw_metadata_events md_events = {
	PW_VERSION_METADATA_EVENTS, .property = md_property,
};

/* ---------- registry ---------- */

static void reg_global(void *data, uint32_t id, uint32_t perms, const char *type,
		uint32_t version, const struct spa_dict *props) {
	if (!props) return;
	if (!strcmp(type, PW_TYPE_INTERFACE_Node)) {
		const char *mc = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
		int kind = !mc ? -1 : !strcmp(mc, "Audio/Sink") ? AK_SINK : !strcmp(mc, "Audio/Source") ? AK_SOURCE :
			!strcmp(mc, "Stream/Output/Audio") ? AK_STREAM : -1;
		const char *mon = spa_dict_lookup(props, PW_KEY_STREAM_MONITOR);
		if (kind < 0 || a.nsinks >= MAXSINK || (mon && !strcmp(mon, "true"))) return;
		struct sinkx *s = &a.sinks[a.nsinks++];
		memset(s, 0, sizeof(*s));
		s->id = id;
		s->kind = kind;
		const char *v;
		s->pub.name = strdup((v = spa_dict_lookup(props, PW_KEY_NODE_NAME)) ? v : "?");
		if (kind == AK_STREAM) {
			/* mixer row: app name, what it plays, its icon */
			v = spa_dict_lookup(props, PW_KEY_APP_NAME);
			free((char *)s->pub.name);
			s->pub.name = strdup(v ? v : (v = spa_dict_lookup(props, PW_KEY_NODE_NAME)) ? v : "App");
			v = spa_dict_lookup(props, PW_KEY_MEDIA_NAME);
			s->pub.desc = strdup(v ? v : "");
			v = spa_dict_lookup(props, PW_KEY_APP_ICON_NAME);
			if (!v) v = spa_dict_lookup(props, PW_KEY_APP_PROCESS_BINARY);
			s->pub.icon = strdup(v ? v : "");
		} else {
			v = spa_dict_lookup(props, PW_KEY_NODE_DESCRIPTION);
			if (!v) v = spa_dict_lookup(props, PW_KEY_NODE_NICK);
			s->pub.desc = strdup(v ? v : s->pub.name);
		}
		v = spa_dict_lookup(props, PW_KEY_DEVICE_ID);
		s->device_id = v ? (uint32_t)atoi(v) : SPA_ID_INVALID;
		v = spa_dict_lookup(props, "card.profile.device");
		s->profile_device = v ? atoi(v) : -1;
		s->proxy = pw_registry_bind(a.reg, id, type, PW_VERSION_NODE, 0);
		pw_node_add_listener(s->proxy, &s->listener, &node_events, s);
		uint32_t ids[] = { SPA_PARAM_Props };
		pw_node_subscribe_params(s->proxy, ids, 1);
		changed();
	} else if (!strcmp(type, PW_TYPE_INTERFACE_Device)) {
		const char *mc = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
		if (!mc || strcmp(mc, "Audio/Device") || a.ndevs >= MAXDEV) return;
		struct dev *d = &a.devs[a.ndevs++];
		memset(d, 0, sizeof(*d));
		d->id = id;
		d->proxy = pw_registry_bind(a.reg, id, type, PW_VERSION_DEVICE, 0);
		pw_device_add_listener(d->proxy, &d->listener, &dev_events, d);
		uint32_t ids[] = { SPA_PARAM_Route };
		pw_device_subscribe_params(d->proxy, ids, 1);
	} else if (!strcmp(type, PW_TYPE_INTERFACE_Metadata) && !a.md) {
		const char *n = spa_dict_lookup(props, PW_KEY_METADATA_NAME);
		if (!n || strcmp(n, "default")) return;
		a.md_id = id;
		a.md = pw_registry_bind(a.reg, id, type, PW_VERSION_METADATA, 0);
		pw_metadata_add_listener(a.md, &a.md_listener, &md_events, NULL);
	}
}

static void reg_remove(void *data, uint32_t id) {
	struct sinkx *s = sink_by_id(id);
	if (s) {
		spa_hook_remove(&s->listener);
		pw_proxy_destroy((struct pw_proxy *)s->proxy);
		free((char *)s->pub.name);
		free((char *)s->pub.desc);
		free((char *)s->pub.icon);
		int i = s - a.sinks;
		memmove(&a.sinks[i], &a.sinks[i + 1], (a.nsinks - i - 1) * sizeof(*s));
		a.nsinks--;
		/* hooks point into moved structs: re-register them */
		for (int k = i; k < a.nsinks; k++) {
			spa_hook_remove(&a.sinks[k].listener);
			pw_node_add_listener(a.sinks[k].proxy, &a.sinks[k].listener, &node_events,
				&a.sinks[k]);
		}
		changed();
		return;
	}
	struct dev *d = dev_by_id(id);
	if (d) {
		spa_hook_remove(&d->listener);
		pw_proxy_destroy((struct pw_proxy *)d->proxy);
		int i = d - a.devs;
		memmove(&a.devs[i], &a.devs[i + 1], (a.ndevs - i - 1) * sizeof(*d));
		a.ndevs--;
		for (int k = i; k < a.ndevs; k++) {
			spa_hook_remove(&a.devs[k].listener);
			pw_device_add_listener(a.devs[k].proxy, &a.devs[k].listener, &dev_events,
				&a.devs[k]);
		}
		changed();
		return;
	}
	if (id == a.md_id && a.md) {
		spa_hook_remove(&a.md_listener);
		pw_proxy_destroy((struct pw_proxy *)a.md);
		a.md = NULL;
		a.md_id = SPA_ID_INVALID;
	}
}
static const struct pw_registry_events reg_events = {
	PW_VERSION_REGISTRY_EVENTS, .global = reg_global, .global_remove = reg_remove,
};

/* ---------- setters ---------- */

static struct spa_pod *props_pod(struct spa_pod_builder *bld, const float *vol, int nch,
		const bool *mute) {
	struct spa_pod_frame f;
	spa_pod_builder_push_object(bld, &f, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
	if (vol) {
		spa_pod_builder_prop(bld, SPA_PROP_channelVolumes, 0);
		spa_pod_builder_array(bld, sizeof(float), SPA_TYPE_Float, nch, vol);
	}
	if (mute) {
		spa_pod_builder_prop(bld, SPA_PROP_mute, 0);
		spa_pod_builder_bool(bld, *mute);
	}
	return spa_pod_builder_pop(bld, &f);
}

static void apply(struct sinkx *s, const float *cubic, const bool *mute) {
	uint8_t buf[1024];
	struct spa_pod_builder bld = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
	struct dev *d = NULL;
	struct route *r = route_for(s, &d);
	int nch = r ? r->nch : (s->nch ? s->nch : 2);
	float vol[MAXCH];
	if (cubic) {
		float c = *cubic < 0 ? 0 : *cubic > 1 ? 1 : *cubic;
		for (int i = 0; i < nch; i++) vol[i] = c * c * c;
	}
	if (r) {
		struct spa_pod_frame f;
		spa_pod_builder_push_object(&bld, &f, SPA_TYPE_OBJECT_ParamRoute, SPA_PARAM_Route);
		spa_pod_builder_add(&bld,
			SPA_PARAM_ROUTE_index, SPA_POD_Int(r->index),
			SPA_PARAM_ROUTE_device, SPA_POD_Int(r->device), 0);
		spa_pod_builder_prop(&bld, SPA_PARAM_ROUTE_props, 0);
		props_pod(&bld, cubic ? vol : NULL, nch, mute);
		spa_pod_builder_add(&bld, SPA_PARAM_ROUTE_save, SPA_POD_Bool(true), 0);
		struct spa_pod *pod = spa_pod_builder_pop(&bld, &f);
		pw_device_set_param(d->proxy, SPA_PARAM_Route, 0, pod);
	} else {
		struct spa_pod *pod = props_pod(&bld, cubic ? vol : NULL, nch, mute);
		pw_node_set_param(s->proxy, SPA_PARAM_Props, 0, pod);
	}
}

void audio_set_vol_of(int kind, int i, float cubic) {
	struct sinkx *s = nth(kind, i);
	if (!s) return;
	bool unmute = false; /* raising the volume unmutes, like Windows */
	apply(s, &cubic, audio_mute_of(kind, i) && cubic > 0 ? &unmute : NULL);
}
void audio_set_mute_of(int kind, int i, bool mute) {
	struct sinkx *s = nth(kind, i);
	if (s) apply(s, NULL, &mute);
}
void audio_set_default_of(int kind, int i) {
	struct sinkx *s = nth(kind, i);
	if (!s || kind == AK_STREAM || !a.md) return;
	char json[300];
	snprintf(json, sizeof(json), "{ \"name\": \"%s\" }", s->pub.name);
	pw_metadata_set_property(a.md, PW_ID_CORE, kind == AK_SOURCE ? "default.configured.audio.source" :
		"default.configured.audio.sink", "Spa:String:JSON", json);
}
void audio_set_volume(float cubic) { audio_set_vol_of(AK_SINK, audio_default(), cubic); }
void audio_set_mute(bool mute) { audio_set_mute_of(AK_SINK, audio_default(), mute); }
void audio_set_default(int i) { audio_set_default_of(AK_SINK, i); }

/* ---------- loop ---------- */

static void core_error(void *data, uint32_t id, int seq, int res, const char *msg) {
	if (id == PW_ID_CORE && res == -EPIPE) { /* PipeWire went away */
		a.ok = false;
		changed();
	}
}

bool audio_init(void) {
	pw_init(NULL, NULL);
	a.loop = pw_loop_new(NULL);
	if (!a.loop) return false;
	a.ctx = pw_context_new(a.loop, pw_properties_new(
		/* no realtime, no data-loop worker thread: we only do control */
		PW_KEY_CONFIG_NAME, "client.conf",
		"context.num-data-loops", "0",
		"support.dbus", "false",
		NULL), 0);
	if (!a.ctx) return false;
	a.core = pw_context_connect(a.ctx, NULL, 0);
	if (!a.core) {
		fprintf(stderr, "xde-bar: PipeWire not running, volume off\n");
		return false;
	}
	static const struct pw_core_events ev = {
		PW_VERSION_CORE_EVENTS, .done = core_done, .error = core_error,
	};
	pw_core_add_listener(a.core, &a.core_listener, &ev, NULL);
	a.reg = pw_core_get_registry(a.core, PW_VERSION_REGISTRY, 0);
	pw_registry_add_listener(a.reg, &a.reg_listener, &reg_events, NULL);
	a.ok = true;
	return true;
}

void audio_pollfd(struct pollfd *p) {
	*p = (struct pollfd){ .fd = a.loop ? pw_loop_get_fd(a.loop) : -1, .events = POLLIN };
}

void audio_dispatch(struct pollfd *p) {
	if (!a.loop) return;
	if (p->revents & POLLIN) {
		pw_loop_enter(a.loop);
		pw_loop_iterate(a.loop, 0);
		pw_loop_leave(a.loop);
	}
}
