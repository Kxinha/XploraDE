#ifndef XDE_AUDIO_H
#define XDE_AUDIO_H
#include <stdbool.h>
struct pollfd;
/* name: node.name (app name for streams); desc: description (media name); icon: streams only */
struct audio_sink { const char *name, *desc, *icon; };
enum { AK_SINK, AK_SOURCE, AK_STREAM };
bool audio_init(void);
void audio_pollfd(struct pollfd *p);
void audio_dispatch(struct pollfd *p);
bool audio_ok(void);
int audio_nsinks(void);
const struct audio_sink *audio_sink(int i);
int audio_default(void);
float audio_volume(void);   /* 0..1, cubic (what the slider shows) */
bool audio_muted(void);
void audio_set_volume(float cubic);
void audio_set_mute(bool mute);
void audio_set_default(int i);
/* any kind: outputs, inputs (microphones) and app streams (volume mixer) */
int audio_n(int kind);
const struct audio_sink *audio_node(int kind, int i);
int audio_default_of(int kind);
float audio_vol_of(int kind, int i);
bool audio_mute_of(int kind, int i);
void audio_set_vol_of(int kind, int i, float cubic);
void audio_set_mute_of(int kind, int i, bool mute);
void audio_set_default_of(int kind, int i);
/* implemented by the UI (qs.c): state changed, redraw */
void audio_changed(void);
#endif
