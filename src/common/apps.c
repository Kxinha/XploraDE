#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "apps.h"
#include "themefile.h"

struct list { struct app *v; int n; };

/* ---------- small helpers ---------- */

static char *dupval(const char *v) {
	/* Unescape \s \n \t \r \\ per the spec's string escapes. */
	char *o = malloc(strlen(v) + 1), *p = o;
	for (; *v; v++) {
		if (*v == '\\' && v[1]) {
			v++;
			*p++ = *v == 's' ? ' ' : *v == 'n' ? '\n' : *v == 't' ? '\t' : *v == 'r' ? '\r' : *v;
		} else *p++ = *v;
	}
	*p = 0;
	return o;
}

static bool list_has(const char *list, const char *item, size_t n) {
	for (const char *p = list; *p;) {
		size_t l = strcspn(p, ";");
		if (l == n && !strncasecmp(p, item, n)) return true;
		if (!p[l]) break;
		p += l + 1;
	}
	return false;
}
bool apps_list_any(const char *a, const char *b) {
	for (const char *p = b; a && p && *p;) {
		size_t l = strcspn(p, ";");
		if (l && list_has(a, p, l)) return true;
		if (!p[l]) break;
		p += l + 1;
	}
	return false;
}

static void locale_keys(char *full, size_t fl, char *lang, size_t ll) {
	const char *l = getenv("LC_ALL");
	if (!l || !*l) l = getenv("LC_MESSAGES");
	if (!l || !*l) l = getenv("LANG");
	if (!l) l = "";
	snprintf(full, fl, "%s", l);
	full[strcspn(full, ".@")] = 0; /* pt_BR.UTF-8 -> pt_BR */
	snprintf(lang, ll, "%s", full);
	lang[strcspn(lang, "_")] = 0;  /* pt */
}

static bool on_path(const char *prog, size_t n) {
	char buf[1024];
	if (memchr(prog, '/', n)) {
		snprintf(buf, sizeof(buf), "%.*s", (int)n, prog);
		return access(buf, X_OK) == 0;
	}
	const char *path = getenv("PATH");
	if (!path) path = "/usr/local/bin:/usr/bin";
	for (const char *p = path; *p;) {
		size_t l = strcspn(p, ":");
		snprintf(buf, sizeof(buf), "%.*s/%.*s", (int)l, p, (int)n, prog);
		if (access(buf, X_OK) == 0) return true;
		if (!p[l]) break;
		p += l + 1;
	}
	return false;
}

/* i-th directory of an XDG search list: the home one first. sub = "applications"... */
static bool xdg_dir(int i, bool conf, char *out, size_t n) {
	const char *home = getenv("HOME");
	if (i == 0) {
		const char *h = getenv(conf ? "XDG_CONFIG_HOME" : "XDG_DATA_HOME");
		if (h && *h) snprintf(out, n, "%s", h);
		else snprintf(out, n, "%s/%s", home ? home : "", conf ? ".config" : ".local/share");
		return true;
	}
	const char *d = getenv(conf ? "XDG_CONFIG_DIRS" : "XDG_DATA_DIRS");
	if (!d || !*d) d = conf ? "/etc/xdg" : "/usr/local/share:/usr/share";
	for (; --i; d++) {
		d += strcspn(d, ":");
		if (!*d) return false;
	}
	size_t l = strcspn(d, ":");
	if (!l) return false;
	snprintf(out, n, "%.*s", (int)l, d);
	return true;
}

/* ---------- .desktop files ---------- */

void app_clear(struct app *a) {
	free(a->id); free(a->path); free(a->name); free(a->exec);
	free(a->icon); free(a->hay); free(a->mime); free(a->cats);
	*a = (struct app){ 0 };
}
void apps_free(struct app *a, int n) {
	for (int i = 0; i < n; i++) app_clear(&a[i]);
	free(a);
}
static struct app *push(struct list *l, const char *id) {
	if (l->n % 64 == 0) l->v = realloc(l->v, (l->n + 64) * sizeof(struct app));
	struct app *a = &l->v[l->n++];
	*a = (struct app){ .id = strdup(id), .on = true };
	return a;
}
static bool seen(const struct list *l, const char *id) {
	for (int i = 0; i < l->n; i++) if (!strcmp(l->v[i].id, id)) return true;
	return false;
}

/* Fills a (id already set). false: not a program for this desktop; name stays
 * NULL then, and the entry still shadows the same id in later directories. */
static bool parse(const char *path, struct app *a, bool startup) {
	FILE *f = fopen(path, "r");
	if (!f) return false;
	char full[32], lang[16], kfull[48], klang[48], line[4096];
	locale_keys(full, sizeof(full), lang, sizeof(lang));
	snprintf(kfull, sizeof(kfull), "Name[%s]", full);
	snprintf(klang, sizeof(klang), "Name[%s]", lang);
	char *name = NULL, *lname = NULL, *fname = NULL, *gen = NULL, *kw = NULL, *type = NULL;
	bool hidden = false, in_group = false;
	const char *desk = getenv("XDG_CURRENT_DESKTOP");
	if (!desk || !*desk) desk = "XploraDE";
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (line[0] == '[') {
			if (in_group) break; /* only the [Desktop Entry] group matters */
			in_group = !strcmp(line, "[Desktop Entry]");
			continue;
		}
		if (!in_group || line[0] == '#') continue;
		char *eq = strchr(line, '=');
		if (!eq) continue;
		char *k = line, *v = eq + 1, *ke = eq;
		while (ke > k && ke[-1] == ' ') ke--;
		*ke = 0;
		while (*v == ' ') v++;
		if (!strcmp(k, "Name") && !name) name = dupval(v);
		else if (!strcmp(k, kfull) && !fname) fname = dupval(v);
		else if (!strcmp(k, klang) && !lname) lname = dupval(v);
		else if (!strcmp(k, "GenericName") && !gen) gen = dupval(v);
		else if (!strcmp(k, "Keywords") && !kw) kw = dupval(v);
		else if (!strcmp(k, "Exec") && !a->exec) a->exec = dupval(v);
		else if (!strcmp(k, "Icon") && !a->icon) a->icon = dupval(v);
		else if (!strcmp(k, "Type") && !type) type = dupval(v);
		else if (!strcmp(k, "Categories") && !a->cats) a->cats = dupval(v);
		else if (!strcmp(k, "MimeType") && !a->mime) a->mime = dupval(v);
		else if (!strcmp(k, "NoDisplay")) hidden |= !startup && !strcmp(v, "true");
		else if (!strcmp(k, "Hidden")) hidden |= !strcmp(v, "true");
		else if (!strcmp(k, "X-GNOME-Autostart-enabled")) hidden |= startup && !strcmp(v, "false");
		else if (!strcmp(k, "X-GNOME-Autostart-Delay")) a->delay = atoi(v);
		else if (!strcmp(k, "X-XploraDE-Startup")) a->ours = !strcmp(v, "true");
		else if (!strcmp(k, "Terminal")) a->terminal = !strcmp(v, "true");
		else if (!strcmp(k, "OnlyShowIn")) hidden |= !list_has(v, desk, strlen(desk));
		else if (!strcmp(k, "NotShowIn")) hidden |= list_has(v, desk, strlen(desk));
		else if (!strcmp(k, "TryExec")) hidden |= !on_path(v, strlen(v));
	}
	fclose(f);
	const char *show = fname ? fname : lname ? lname : name;
	bool ok = !hidden && show && a->exec && type && !strcmp(type, "Application");
	if (ok) {
		a->path = strdup(path);
		a->name = strdup(show);
		size_t hl = strlen(show) + (name ? strlen(name) : 0) + (gen ? strlen(gen) : 0) +
			(kw ? strlen(kw) : 0) + strlen(a->exec) + 8;
		a->hay = malloc(hl);
		snprintf(a->hay, hl, "%s\n%s\n%s\n%s\n%s", show, name ? name : "", gen ? gen : "",
			kw ? kw : "", a->exec);
		for (char *p = a->hay; *p; p++) *p = tolower((unsigned char)*p);
	}
	free(name); free(lname); free(fname); free(gen); free(kw); free(type);
	return ok;
}

static void scan_dir(struct list *l, const char *dir, const char *prefix, bool startup) {
	DIR *d = opendir(dir);
	if (!d) return;
	struct dirent *e;
	while ((e = readdir(d))) {
		if (e->d_name[0] == '.') continue;
		char path[1024], id[512];
		snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
		struct stat st;
		if (stat(path, &st) < 0) continue;
		if (S_ISDIR(st.st_mode)) {
			/* subdirs become id prefixes: kde/foo.desktop -> kde-foo.desktop */
			if (startup) continue;
			snprintf(id, sizeof(id), "%s%s-", prefix, e->d_name);
			scan_dir(l, path, id, startup);
		} else {
			size_t n = strlen(e->d_name);
			if (n <= 8 || strcmp(e->d_name + n - 8, ".desktop")) continue;
			snprintf(id, sizeof(id), "%s%s", prefix, e->d_name);
			if (!seen(l, id)) parse(path, push(l, id), startup); /* earlier dirs win */
		}
	}
	closedir(d);
}

static int by_name(const void *a, const void *c) {
	return strcasecmp(((const struct app *)a)->name, ((const struct app *)c)->name);
}
/* drop what is not for us, sort by name */
static int finish(struct list *l, struct app **out) {
	int k = 0;
	for (int i = 0; i < l->n; i++) {
		if (l->v[i].name) l->v[k++] = l->v[i];
		else app_clear(&l->v[i]);
	}
	if (k) qsort(l->v, k, sizeof(struct app), by_name);
	*out = l->v;
	return k;
}

int apps_load(struct app **out) {
	struct list l = { 0 };
	char base[900], dir[1000];
	for (int i = 0; xdg_dir(i, false, base, sizeof(base)); i++) {
		snprintf(dir, sizeof(dir), "%s/applications", base);
		scan_dir(&l, dir, "", false);
	}
	return finish(&l, out);
}

/* ---------- default programs ---------- */

/* find_id: kde-foo.desktop may also live in applications/kde/foo.desktop */
static bool find_id(const char *id, struct app *a) {
	char base[900], path[1400];
	for (int i = 0; xdg_dir(i, false, base, sizeof(base)); i++) {
		snprintf(path, sizeof(path), "%s/applications/%s", base, id);
		char *rel = path + strlen(base) + 14;
		for (;;) {
			if (access(path, R_OK) == 0) {
				*a = (struct app){ .id = strdup(id), .on = true };
				if (parse(path, a, true)) return true; /* NoDisplay handlers count */
				app_clear(a);
				return false;
			}
			char *dash = strchr(rel, '-');
			if (!dash) break;
			*dash = '/';
			rel = dash + 1;
		}
	}
	return false;
}

/* first usable program of "type=a.desktop;b.desktop" in a group of an ini file */
static bool ini_app(const char *file, const char *group, const char *type, struct app *a) {
	FILE *f = fopen(file, "r");
	if (!f) return false;
	char line[4096];
	size_t tl = strlen(type), gl = strlen(group);
	bool in = false, ok = false;
	while (!ok && fgets(line, sizeof(line), f)) {
		if (line[0] == '[') { in = !strncmp(line + 1, group, gl) && line[gl + 1] == ']'; continue; }
		if (!in || strncmp(line, type, tl)) continue;
		char *v = line + tl;
		while (*v == ' ') v++;
		if (*v++ != '=') continue;
		for (char *t = strtok(v, "; \r\n"); t && !ok; t = strtok(NULL, "; \r\n")) ok = find_id(t, a);
	}
	fclose(f);
	return ok;
}

bool app_default(const char *type, struct app *a) {
	static const char *names[] = { "xplorade-mimeapps.list", "mimeapps.list" };
	static const char *groups[] = { "Default Applications", "Added Associations" };
	char base[900], file[1000];
	for (int g = 0; g < 2; g++) for (int conf = 1; conf >= 0; conf--)
		for (int i = 0; xdg_dir(i, conf, base, sizeof(base)); i++) for (int k = 0; k < 2; k++) {
			snprintf(file, sizeof(file), "%s/%s%s", base, conf ? "" : "applications/", names[k]);
			if (ini_app(file, groups[g], type, a)) return true;
		}
	for (int i = 0; xdg_dir(i, false, base, sizeof(base)); i++) {
		snprintf(file, sizeof(file), "%s/applications/mimeinfo.cache", base);
		if (ini_app(file, "MIME Cache", type, a)) return true;
	}
	/* no cache in that directory: ask the programs themselves */
	struct app *v;
	int n = apps_load(&v);
	bool ok = false;
	for (int i = 0; i < n && !ok; i++) if (apps_list_any(v[i].mime, type)) ok = find_id(v[i].id, a);
	apps_free(v, n);
	return ok;
}

bool app_set_default(const struct app *a, const char *types) {
	char base[900], file[1000], tmp[1010], line[4096];
	xdg_dir(0, true, base, sizeof(base));
	mkdir(base, 0700);
	snprintf(file, sizeof(file), "%s/xplorade-mimeapps.list", base);
	snprintf(tmp, sizeof(tmp), "%s.new", file);
	FILE *in = fopen(file, "r"), *out = fopen(tmp, "w");
	if (!out) { if (in) fclose(in); return false; }
	/* our group first with the new lines, then everything else as it was */
	fputs("[Default Applications]\n", out);
	char mine[2048] = "";
	size_t used = 0;
	for (const char *p = types; *p;) {
		size_t l = strcspn(p, ";");
		if (l && (!a || (a->mime && list_has(a->mime, p, l))) && used + l + 2 < sizeof(mine)) {
			if (a) fprintf(out, "%.*s=%s\n", (int)l, p, a->id);
			used += snprintf(mine + used, sizeof(mine) - used, "%.*s;", (int)l, p);
		}
		if (!p[l]) break;
		p += l + 1;
	}
	bool in_def = false;
	while (in && fgets(line, sizeof(line), in)) { /* the rest of that group */
		if (line[0] == '[') { in_def = !strncmp(line, "[Default Applications]", 22); continue; }
		size_t k = strcspn(line, " =\r\n");
		if (in_def && k && !list_has(mine, line, k)) fputs(line, out);
	}
	if (in) rewind(in);
	in_def = false;
	while (in && fgets(line, sizeof(line), in)) {
		if (line[0] == '[') in_def = !strncmp(line, "[Default Applications]", 22);
		if (!in_def) fputs(line, out);
	}
	if (in) fclose(in);
	if (fclose(out) || rename(tmp, file)) { unlink(tmp); return false; }
	return true;
}

/* ---------- starting programs ---------- */

static void quote(char **o, const char *s) { /* 'it'\''s' */
	*(*o)++ = '\'';
	for (; *s; s++) {
		if (*s == '\'') { memcpy(*o, "'\\''", 4); *o += 4; }
		else *(*o)++ = *s;
	}
	*(*o)++ = '\'';
}

char *app_command(const char *exec, const char *file) {
	size_t fl = file ? strlen(file) * 4 + 3 : 0;
	char *cmd = malloc(strlen(exec) + fl + 2), *o = cmd;
	bool put = !file;
	for (const char *p = exec; *p; p++) {
		if (*p != '%' || !p[1]) { *o++ = *p; continue; }
		p++;
		if (*p == '%') *o++ = '%';
		else if (strchr("fFuU", *p) && !put) { quote(&o, file); put = true; }
	}
	if (!put) { *o++ = ' '; quote(&o, file); } /* Exec without a place for files */
	*o = 0;
	return cmd;
}

void app_terminal(char *out, int n) {
	static const char *known[] = { "foot", "konsole", "alacritty", "kitty", "ghostty", "wezterm",
		"gnome-terminal", "xfce4-terminal", "xterm" };
	char dir[500], conf[600];
	themefile_paths(dir, sizeof(dir), conf, sizeof(conf));
	themefile_conf_get(conf, "terminal", out, n, "");
	if (out[0] && on_path(out, strcspn(out, " "))) return;
	const char *env = getenv("TERMINAL");
	snprintf(out, n, "%s", env && *env ? env : "foot");
	if (on_path(out, strcspn(out, " "))) return;
	for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++)
		if (on_path(known[i], strlen(known[i]))) { snprintf(out, n, "%s", known[i]); return; }
}

void app_shell(const char *cmd, bool terminal, const char *dir) {
	char *full = NULL;
	if (terminal) {
		char term[256];
		app_terminal(term, sizeof(term));
		full = malloc(strlen(term) + strlen(cmd) * 4 + 32);
		/* GNOME's take the command after "--", everybody else after "-e" */
		char *o = full + sprintf(full, "%s %s /bin/sh -c ", term,
			strstr(term, "gnome-terminal") || strstr(term, "ptyxis") || strstr(term, "kgx") ? "--" : "-e");
		quote(&o, cmd);
		*o = 0;
		cmd = full;
	}
	pid_t pid = fork();
	if (pid == 0) {
		setsid();
		if (fork() == 0) {
			if (!dir) dir = getenv("HOME");
			if (dir && chdir(dir) < 0) { /* stay where we are */ }
			sigset_t none;
			sigemptyset(&none);
			sigprocmask(SIG_SETMASK, &none, NULL);
			execl("/bin/sh", "/bin/sh", "-c", cmd, (void *)NULL);
			_exit(127);
		}
		_exit(0);
	}
	if (pid > 0) waitpid(pid, NULL, 0);
	free(full);
}

void app_launch(const struct app *a, const char *file) {
	char *cmd = app_command(a->exec, file);
	app_shell(cmd, a->terminal, NULL);
	free(cmd);
}

/* ---------- programs that start at login ---------- */

/* ids the user turned off for this desktop, one per line */
static char *off_read(char *path, int n) {
	char dir[500], conf[600];
	themefile_paths(dir, sizeof(dir), conf, sizeof(conf));
	snprintf(path, n, "%s/autostart.off", dir);
	char *s = NULL;
	size_t len = 0;
	FILE *f = fopen(path, "r");
	if (f) {
		if (getdelim(&s, &len, 0, f) < 0) { free(s); s = NULL; }
		fclose(f);
	}
	return s;
}
static bool off_has(const char *off, const char *id) {
	size_t n = strlen(id);
	for (const char *p = off; p && *p;) {
		size_t l = strcspn(p, "\n");
		if (l == n && !strncmp(p, id, n)) return true;
		p += l + (p[l] != 0);
	}
	return false;
}
bool autostart_set(const char *id, bool on) {
	char path[600], tmp[610];
	char *off = off_read(path, sizeof(path));
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	FILE *f = fopen(tmp, "w");
	if (!f) { free(off); return false; }
	size_t n = strlen(id);
	for (const char *p = off; p && *p;) {
		size_t l = strcspn(p, "\n");
		if (l && !(l == n && !strncmp(p, id, n))) fprintf(f, "%.*s\n", (int)l, p);
		p += l + (p[l] != 0);
	}
	if (!on) fprintf(f, "%s\n", id);
	free(off);
	return fclose(f) == 0 && rename(tmp, path) == 0;
}

int autostart_load(struct app **out) {
	struct list l = { 0 };
	char base[900], dir[1000], path[600];
	for (int i = 0; xdg_dir(i, true, base, sizeof(base)); i++) {
		snprintf(dir, sizeof(dir), "%s/autostart", base);
		scan_dir(&l, dir, "", true);
	}
	int n = finish(&l, out);
	char *off = off_read(path, sizeof(path));
	for (int i = 0; i < n; i++) (*out)[i].on = !off_has(off, (*out)[i].id);
	free(off);
	return n;
}

bool autostart_add(const struct app *a) {
	char base[900], file[1300];
	xdg_dir(0, true, base, sizeof(base));
	mkdir(base, 0700);
	snprintf(file, sizeof(file), "%s/autostart", base);
	mkdir(file, 0755);
	snprintf(file, sizeof(file), "%s/autostart/%s", base, a->id);
	autostart_set(a->id, true);
	FILE *f = fopen(file, "wx"); /* never over an entry somebody else made */
	if (!f) return false;
	fprintf(f, "[Desktop Entry]\nType=Application\nName=%s\nExec=", a->name);
	for (const char *p = a->exec; *p; p++) { if (*p == '\\') fputc('\\', f); fputc(*p, f); }
	fprintf(f, "\nIcon=%s\nTerminal=%s\nOnlyShowIn=XploraDE;\nX-XploraDE-Startup=true\n",
		a->icon ? a->icon : "", a->terminal ? "true" : "false");
	return fclose(f) == 0;
}
bool autostart_remove(const struct app *a) { return a->ours && unlink(a->path) == 0; }

void autostart_run(void) {
	struct app *a;
	int n = autostart_load(&a);
	for (int i = 0; i < n; i++) {
		if (!a[i].on) continue;
		char *cmd = app_command(a[i].exec, NULL);
		if (a[i].delay > 0 && a[i].delay <= 600) {
			char *late = malloc(strlen(cmd) + 32);
			sprintf(late, "sleep %d; %s", a[i].delay, cmd);
			free(cmd);
			cmd = late;
		}
		app_shell(cmd, a[i].terminal, NULL);
		free(cmd);
	}
	apps_free(a, n);
}
