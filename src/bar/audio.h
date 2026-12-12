#ifndef XDE_AUDIO_H
#define XDE_AUDIO_H
#include <stdbool.h>
struct pollfd;
struct audio_sink { const char *name, *desc; };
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
/* implemented by the UI (qs.c): state changed, redraw */
void audio_changed(void);
#endif
