#ifndef XDE_APPS_H
#define XDE_APPS_H
/* Installed programs (.desktop files, Desktop Entry Specification 1.5), default
 * programs (MIME Applications Associations) and programs that start at login
 * (Desktop Application Autostart). Used by the shell and by Settings. */
#include <stdbool.h>

struct app {
	char *id;                    /* org.kde.dolphin.desktop */
	char *path, *name, *exec, *icon;
	char *hay;                   /* lowercase name + generic + keywords + exec, for search */
	char *mime, *cats;           /* MimeType= and Categories= as written, NULL if none */
	bool terminal;
	bool on, ours;               /* startup list: starts here, made by autostart_add */
	int delay;                   /* X-GNOME-Autostart-Delay */
	int cat;                     /* free for the caller (Start menu category) */
};

/* every visible program, by name */
int apps_load(struct app **out);
void app_clear(struct app *a);
void apps_free(struct app *a, int n);
/* does ";" list a have any item of ";" list b? */
bool apps_list_any(const char *a, const char *b);

/* The program that opens a type, as xdg-open would pick it. app_clear it after. */
bool app_default(const char *type, struct app *a);
/* Make a the default for the types of the ";" list it supports (NULL: no choice of
 * our own any more, the general default counts). Written to
 * xplorade-mimeapps.list, which only this desktop reads: KDE's stay as they are. */
bool app_set_default(const struct app *a, const char *types);

/* Exec= without the field codes, file (may be NULL) in their place. malloc'd */
char *app_command(const char *exec, const char *file);
/* terminal program: xde.conf "terminal", $TERMINAL, first installed */
void app_terminal(char *out, int n);

void app_shell(const char *cmd, bool terminal, const char *dir); /* detached; dir NULL = home */
void app_launch(const struct app *a, const char *file);

/* Entries of ~/.config/autostart and /etc/xdg/autostart meant for this desktop */
int autostart_load(struct app **out);
bool autostart_set(const char *id, bool on);       /* kept in xplora-de/autostart.off */
bool autostart_add(const struct app *a);           /* ~/.config/autostart, this desktop only */
bool autostart_remove(const struct app *a);        /* only what autostart_add made */
void autostart_run(void);
#endif
