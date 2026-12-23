#define _DEFAULT_SOURCE
/* The shell process (xde-bar: taskbar, desktop, tray, notifications). It is a
 * separate process so a crash never takes the session down; here we notice the
 * crash and start it again. */
#include "xde.h"
#include <signal.h>
#include <sys/syscall.h>

/* What every program we start needs before exec. We block SIGTERM for our own
 * event loop and a blocked signal is inherited: without this, programs would
 * ignore a normal "kill". */
void xde_child_signals(void) {
	sigset_t none;
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);
	signal(SIGCHLD, SIG_DFL);
}

static int64_t mono_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void shell_gone(struct xde_server *server) {
	/* lived a while: back almost at once. Dies at start: wait longer each time. */
	server->bar_fails = mono_ms() - server->bar_started >= 10000 ? 0 : server->bar_fails + 1;
	int delay = server->bar_fails >= 8 ? 30000 : 200 << server->bar_fails;
	wlr_log(WLR_ERROR, "the shell went away, starting it again in %d ms", delay);
	wl_event_source_timer_update(server->bar_timer, delay);
}

static int shell_exited(int fd, uint32_t mask, void *data) {
	struct xde_server *server = data;
	wl_event_source_remove(server->bar_exit);
	server->bar_exit = NULL;
	shell_gone(server);
	return 0;
}

static int shell_start(void *data) {
	struct xde_server *server = data;
	server->bar_started = mono_ms();
	pid_t pid = fork();
	/* set by the session script: the first shell starts the login programs */
	if (pid != 0) unsetenv("XDE_LOGIN");
	if (pid == 0) {
		xde_child_signals();
		execlp(server->bar_cmd, server->bar_cmd, (void *)NULL);
		_exit(127);
	}
	/* a pidfd turns readable when the process ends, whoever reaps it */
	int fd = pid > 0 ? (int)syscall(SYS_pidfd_open, pid, 0) : -1;
	if (fd >= 0) {
		server->bar_exit = wl_event_loop_add_fd(wl_display_get_event_loop(server->wl_display),
			fd, WL_EVENT_READABLE, shell_exited, server);
		close(fd); /* the event loop keeps its own copy */
	} else if (pid < 0 || errno == ESRCH) shell_gone(server); /* already dead */
	return 0;
}

void shell_init(struct xde_server *server) {
	const char *bar = getenv("XDE_BAR");
	server->bar_cmd = bar ? bar : "xde-bar";
	if (!*server->bar_cmd || !strcmp(server->bar_cmd, "none")) return;
	server->bar_timer = wl_event_loop_add_timer(wl_display_get_event_loop(server->wl_display), shell_start, server);
	shell_start(server);
}

void shell_finish(struct xde_server *server) {
	if (server->bar_exit) wl_event_source_remove(server->bar_exit);
	if (server->bar_timer) wl_event_source_remove(server->bar_timer);
	server->bar_exit = server->bar_timer = NULL;
}
