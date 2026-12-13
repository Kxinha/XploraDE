#define _GNU_SOURCE
/* xde-shot fallback: outputs on a second GPU are shown through a linear copy, which
 * wlroots screencopy cannot read (no primary swapchain). xde-shot connects here,
 * sends "copy CONNECTOR\n" and gets "OK w h stride wl_shm_format\n" plus a memfd.
 * The socket is 0600 in the user's runtime dir; one short request per connection.
 * "paste\n" (from the clipboard history in xde-bar) types Ctrl+V into the focused
 * window a moment later, once the history popup has given the keyboard back. */
#include "xde.h"
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/time.h>
#include <unistd.h>

static char sock_path[108];

static void reply(int c, struct xde_server *server, const char *name) {
	struct xde_output *o;
	wl_list_for_each(o, &server->outputs, link) {
		if (strcmp(o->wlr_output->name, name)) continue;
		int w, h, stride;
		uint32_t fmt;
		int fd = output_copy_snapshot(o, &w, &h, &stride, &fmt);
		if (fd < 0) break;
		char msg[96];
		int n = snprintf(msg, sizeof(msg), "OK %d %d %d %u\n", w, h, stride, fmt);
		union { char b[CMSG_SPACE(sizeof(int))]; struct cmsghdr al; } cb = { 0 };
		struct iovec iov = { msg, n };
		struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = cb.b, .msg_controllen = sizeof(cb.b) };
		struct cmsghdr *cm = CMSG_FIRSTHDR(&m);
		cm->cmsg_level = SOL_SOCKET; cm->cmsg_type = SCM_RIGHTS; cm->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(cm), &fd, sizeof(int));
		if (sendmsg(c, &m, MSG_NOSIGNAL) < 0) {}
		close(fd);
		return;
	}
	if (write(c, "ERR\n", 4) < 0) {}
}

static int on_accept(int fd, uint32_t mask, void *data) {
	struct xde_server *server = data;
	int c = accept4(fd, NULL, NULL, SOCK_CLOEXEC);
	if (c < 0) return 0;
	/* the client writes its line right after connect; never block the compositor long */
	struct timeval tv = { 0, 200000 };
	setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
	char buf[64] = { 0 };
	ssize_t n = read(c, buf, sizeof(buf) - 1);
	if (n > 5 && !strncmp(buf, "copy ", 5)) {
		buf[strcspn(buf, "\r\n")] = 0;
		reply(c, server, buf + 5);
	} else if (n >= 5 && !strncmp(buf, "paste", 5)) xde_paste_later(server);
	close(c);
	return 0;
}

static void cleanup(void) { if (sock_path[0]) unlink(sock_path); }

void shotsrv_init(struct xde_server *server, const char *socket_name) {
	const char *rt = getenv("XDG_RUNTIME_DIR");
	if (!rt || !socket_name) return;
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	if (snprintf(a.sun_path, sizeof(a.sun_path), "%s/xde-shot-%s.sock", rt, socket_name) >= (int)sizeof(a.sun_path)) return;
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd < 0) return;
	unlink(a.sun_path);
	mode_t old = umask(077);
	bool ok = bind(fd, (struct sockaddr *)&a, sizeof(a)) == 0 && listen(fd, 4) == 0;
	umask(old);
	if (!ok) { close(fd); return; }
	snprintf(sock_path, sizeof(sock_path), "%s", a.sun_path);
	atexit(cleanup);
	wl_event_loop_add_fd(wl_display_get_event_loop(server->wl_display), fd, WL_EVENT_READABLE, on_accept, server);
}
