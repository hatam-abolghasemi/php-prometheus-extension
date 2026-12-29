/*
 * The listener: a process forked at MINIT that serves GET /metrics.
 *
 * It reads the shared block, writes to it only to recycle idle slots, and
 * never calls into the Zend engine. The
 * fork may happen in a multi-threaded process (FrankenPHP, ZTS Apache), where
 * only async-signal-safe calls are safe in the child, so after the fork this
 * file uses raw syscalls only: no malloc, no stdio, no locale, no printf.
 * Numbers are formatted by hand from integers.
 *
 * Lifetime: every PHP process of the group holds the write end of a pipe
 * (inherited by fork, closed by exec). When the last one is gone, read()
 * returns EOF and the listener exits. No process manager is involved.
 */
#include "pp_listener.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

#include "php_prometheus.h"

static int live_fd = -1; /* write end, held by PHP processes */

static conn_t conns[MAX_CONNS];

/* ---------------------------------------------------------------- http */

static void conn_close(conn_t *c)
{
	const bool scraped = c->metrics && c->finished;
	const uint64_t began = c->t0;
	if (scraped) {
		pp_last_scrape_ns = pp_mono_ns() - began;
	}
	close(c->fd);
	c->state = C_FREE;
	c->fd = -1;
	/* after the close: the whole response is on its way before a lingering run may end */
	if (scraped && began > __atomic_load_n(&pp_hdr->last_scrape_ns, __ATOMIC_RELAXED)) {
		__atomic_store_n(&pp_hdr->last_scrape_ns, began, __ATOMIC_RELEASE);
	}
}

/*
 * Every connection is taken: the one to close for a new one, so idle clients
 * can't keep Prometheus out. The oldest that has not sent its request within
 * EVICT_READ_MS, else the oldest still reading its response after EVICT_WRITE_MS.
 */
static conn_t *evict(uint64_t now)
{
	conn_t *idle = NULL, *slow = NULL;
	for (int i = 0; i < MAX_CONNS; i++) {
		conn_t *c = &conns[i];
		if (c->state == C_READ && now - c->opened >= EVICT_READ_MS && (!idle || c->opened < idle->opened)) {
			idle = c;
		} else if (c->state == C_WRITE && now - c->opened >= EVICT_WRITE_MS && (!slow || c->opened < slow->opened)) {
			slow = c;
		}
	}
	conn_t *c = idle ? idle : slow;
	if (c) {
		c->finished = false; /* not a finished scrape */
	}
	return c;
}

static void respond(conn_t *c, const char *status, const char *extra, const char *body)
{
	out_t o = {c->out, 0, OUT_CAP};
	o_str(&o, "HTTP/1.1 ");
	o_str(&o, status);
	o_str(&o, "\r\nContent-Type: text/plain; charset=utf-8\r\nConnection: close\r\n");
	o_str(&o, extra);
	o_str(&o, "\r\n");
	o_str(&o, body);
	c->outlen = o.n;
	c->outpos = 0;
	c->finished = true;
	c->state = C_WRITE;
	c->deadline = mono_ms() + WRITE_MS;
}

static bool ieq(const char *a, const char *b, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		char x = a[i], y = b[i];
		if (x >= 'A' && x <= 'Z') {
			x = (char) (x + 32);
		}
		if (y >= 'A' && y <= 'Z') {
			y = (char) (y + 32);
		}
		if (x != y) {
			return false;
		}
	}
	return true;
}

/* constant time in the token's length */
static bool token_ok(const char *head, size_t len)
{
	if (pp_cfg.token_len == 0) {
		return true;
	}
	for (size_t i = 0; i + 2 < len; i++) {
		if (head[i] != '\n') {
			continue;
		}
		const char *h = head + i + 1;
		size_t rest = len - i - 1;
		if (rest < 22 || !ieq(h, "authorization: bearer ", 22)) {
			continue;
		}
		const char *v = h + 22;
		size_t vlen = 0;
		while (22 + vlen < rest && v[vlen] != '\r' && v[vlen] != '\n') {
			vlen++;
		}
		unsigned diff = (unsigned) (vlen ^ pp_cfg.token_len);
		for (size_t k = 0; k < pp_cfg.token_len; k++) {
			diff |= (unsigned) (unsigned char) (pp_cfg.token[k] ^ (k < vlen ? v[k] : 0));
		}
		return diff == 0;
	}
	return false;
}

static void handle_request(conn_t *c)
{
	const char *h = c->in;
	size_t len = c->inlen;

	if (len < 4 || memcmp(h, "GET ", 4) != 0) {
		const char *sp = memchr(h, ' ', len);
		if (!sp) {
			respond(c, "400 Bad Request", "", "bad request\n");
		} else {
			respond(c, "405 Method Not Allowed", "Allow: GET\r\n", "only GET\n");
		}
		return;
	}
	const char *path = h + 4;
	const char *end = memchr(path, ' ', len - 4);
	if (!end) {
		respond(c, "400 Bad Request", "", "bad request\n");
		return;
	}
	size_t plen = (size_t) (end - path);
	const char *q = memchr(path, '?', plen);
	if (q) {
		plen = (size_t) (q - path);
	}

	if (plen == 8 && memcmp(path, "/healthz", 8) == 0) {
		respond(c, "200 OK", "", "ok\n");
		return;
	}
	if (!(plen == 8 && memcmp(path, "/metrics", 8) == 0)) {
		respond(c, "404 Not Found", "", "only /metrics and /healthz\n");
		return;
	}
	if (!token_ok(h, len)) {
		respond(c, "401 Unauthorized", "WWW-Authenticate: Bearer\r\n", "unauthorized\n");
		return;
	}
	if (pp_hdr->magic != PP_SHM_MAGIC || pp_hdr->version != PP_SHM_VERSION) {
		respond(c, "500 Internal Server Error", "", "shared memory layout mismatch\n");
		return;
	}

	pp_scrape_prepare(c);
	out_t o = {c->out, 0, OUT_CAP};
	o_str(&o, "HTTP/1.1 200 OK\r\nContent-Type: text/plain; version=0.0.4; charset=utf-8\r\n"
		"Connection: close\r\n\r\n");
	c->outlen = o.n;
	c->outpos = 0;
	c->metrics = true;
	c->finished = false;
	c->fam = F_CALLS;
	c->idx = 0;
	c->state = C_WRITE;
	c->deadline = mono_ms() + WRITE_MS;
}

static void refill(conn_t *c)
{
	if (c->outpos) {
		memmove(c->out, c->out + c->outpos, c->outlen - c->outpos);
		c->outlen -= c->outpos;
		c->outpos = 0;
	}
	while (!c->finished && OUT_CAP - c->outlen >= UNIT_MAX) {
		out_t o = {c->out + c->outlen, 0, OUT_CAP - c->outlen};
		if (!pp_scrape_step(c, &o)) {
			c->finished = true;
		}
		c->outlen += o.n;
	}
}

static void on_readable(conn_t *c)
{
	for (;;) {
		ssize_t r = recv(c->fd, c->in + c->inlen, IN_CAP - c->inlen, 0);
		if (r > 0) {
			c->inlen += (size_t) r;
			if (c->inlen >= 4 && memmem(c->in, c->inlen, "\r\n\r\n", 4)) {
				handle_request(c);
				return;
			}
			if (c->inlen == IN_CAP) {
				respond(c, "431 Request Header Fields Too Large", "", "request too large\n");
				return;
			}
			continue;
		}
		if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
			return;
		}
		conn_close(c);
		return;
	}
}

static void on_writable(conn_t *c)
{
	for (;;) {
		if (c->outpos == c->outlen) {
			if (c->finished) {
				shutdown(c->fd, SHUT_WR);
				conn_close(c);
				return;
			}
			refill(c);
			if (c->outpos == c->outlen && c->finished) {
				continue;
			}
		}
		ssize_t w = send(c->fd, c->out + c->outpos, c->outlen - c->outpos, MSG_NOSIGNAL);
		if (w > 0) {
			c->outpos += (size_t) w;
			c->deadline = mono_ms() + WRITE_MS;
			if (c->metrics && !c->finished && c->outlen - c->outpos < UNIT_MAX) {
				refill(c);
			}
			continue;
		}
		if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
			return;
		}
		conn_close(c);
		return;
	}
}

/* ---------------------------------------------------------------- process */

static void say(const char *s)
{
	ssize_t r = write(2, s, strlen(s));
	(void) r;
}

static void say_u64(uint64_t v)
{
	char b[24];
	out_t o = {b, 0, sizeof(b) - 1};
	o_u64(&o, v);
	b[o.n] = 0;
	say(b);
}

static int try_listen(void)
{
	for (uint32_t port = pp_cfg.port_lo; port <= pp_cfg.port_hi; port++) {
		int fd = socket(pp_cfg.family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
		if (fd < 0) {
			return -errno;
		}
		int one = 1;
		setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
		int rc;
		if (pp_cfg.family == AF_INET6) {
			struct sockaddr_in6 a;
			memset(&a, 0, sizeof(a));
			a.sin6_family = AF_INET6;
			a.sin6_port = htons((uint16_t) port);
			memcpy(&a.sin6_addr, pp_cfg.addr, 16);
			rc = bind(fd, (struct sockaddr *) &a, sizeof(a));
		} else {
			struct sockaddr_in a;
			memset(&a, 0, sizeof(a));
			a.sin_family = AF_INET;
			a.sin_port = htons((uint16_t) port);
			memcpy(&a.sin_addr, pp_cfg.addr, 4);
			rc = bind(fd, (struct sockaddr *) &a, sizeof(a));
		}
		if (rc == 0 && listen(fd, 64) == 0) {
			return fd;
		}
		int err = errno;
		close(fd);
		if (err != EADDRINUSE || port == pp_cfg.port_hi) {
			return -err;
		}
	}
	return -EADDRINUSE;
}

#ifdef __linux__
#ifndef SYS_close_range
# define SYS_close_range 436 /* the same on every architecture PHP runs on; older headers don't name it */
#endif

/* Before Linux 5.9: close the descriptors /proc/self/fd lists. Trying every
 * number up to RLIMIT_NOFILE takes minutes where a container sets it to a
 * billion. Raw syscalls: opendir() allocates. */
static bool close_listed(void)
{
	struct entry { /* linux_dirent64 */
		uint64_t ino;
		int64_t  off;
		uint16_t reclen;
		uint8_t  type;
		char     name[];
	};
	char buf[4096] __attribute__((aligned(8)));
	int dir = open("/proc/self/fd", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dir < 0) {
		return false;
	}
	long n;
	while ((n = syscall(SYS_getdents64, dir, buf, sizeof(buf))) > 0) {
		for (long at = 0; at < n; ) {
			const struct entry *e = (const struct entry *) (buf + at);
			int fd = 0;
			for (const char *p = e->name; *p >= '0' && *p <= '9'; p++) {
				fd = fd * 10 + (*p - '0');
			}
			if (fd > 3 && fd != dir) { /* "." and ".." are 0 */
				close(fd);
			}
			at += e->reclen;
		}
	}
	close(dir);
	return n == 0;
}
#endif

static void close_inherited(int keep)
{
	int devnull = open("/dev/null", O_RDWR);
	if (devnull >= 0) {
		dup2(devnull, 0);
		dup2(devnull, 1);
		if (devnull > 2) {
			close(devnull);
		}
	}
	if (keep != 3) {
		dup2(keep, 3);
		close(keep);
	}
#ifdef __linux__
	if (syscall(SYS_close_range, 4u, ~0u, 0u) == 0 || close_listed()) {
		return;
	}
#endif
	struct rlimit rl;
	long max = getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY ? (long) rl.rlim_cur : 65536;
	for (long fd = 4; fd < max; fd++) {
		close((int) fd);
	}
}

static void drop_privileges(void)
{
	if (!pp_cfg.drop_privileges) {
		return;
	}
	/* raw syscalls act on this (only) thread, without glibc's setxid broadcast */
	if (syscall(SYS_setgroups, 0, NULL) != 0
			|| syscall(SYS_setgid, pp_cfg.gid) != 0
			|| syscall(SYS_setuid, pp_cfg.uid) != 0
			|| getuid() == 0 || geteuid() == 0) {
		say("php_prometheus: listener could not drop root privileges; exiting\n");
		_exit(1);
	}
}

static void listener_main(int live_rd)
{
	/* inherited handlers may point into a runtime this process doesn't have */
	struct sigaction dfl;
	memset(&dfl, 0, sizeof(dfl));
	dfl.sa_handler = SIG_DFL;
	for (int s = 1; s < NSIG; s++) {
		sigaction(s, &dfl, NULL);
	}
	dfl.sa_handler = SIG_IGN;
	sigaction(SIGPIPE, &dfl, NULL);
	sigset_t none;
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);

	close_inherited(live_rd);
	live_rd = 3;
#ifdef __linux__
	prctl(PR_SET_NAME, "php-prometheus", 0, 0, 0);
#endif
	drop_privileges();
#ifdef __linux__
	prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
#endif

	for (int i = 0; i < MAX_CONNS; i++) {
		conns[i].state = C_FREE;
		conns[i].fd = -1;
	}
	/* activity table for gauge expiry and slot recycling: listener memory only, 24 bytes per slot */
	void *p = mmap(NULL, (size_t) pp_hdr->nslots * sizeof(seen_t), PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	pp_seen = p == MAP_FAILED ? NULL : p; /* without it, gauges just never expire */
	/* function_metrics = top with caller_categories: per connection, the caller
	 * pairs outside the top set (pages are only touched as they're used) */
	if (pp_hdr->fn_series && (pp_hdr->flags & (PP_F_CALLER | PP_F_QUERY))) {
		size_t one = (size_t) pp_hdr->max_functions * sizeof(uint32_t);
		size_t qone = (size_t) pp_hdr->max_queries * sizeof(uint32_t);
		void *h = mmap(NULL, (one + qone) * MAX_CONNS, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		for (int i = 0; h != MAP_FAILED && i < MAX_CONNS; i++) {
			conns[i].hid = (uint32_t *) ((char *) h + (one + qone) * (size_t) i);
			conns[i].qhid = qone ? (uint32_t *) ((char *) conns[i].hid + one) : NULL;
		}
	}

	int lfd = -1;
	bool warned = false, announced = false;
	uint64_t next_try = 0, fail_since = 0, retry_ms = RETRY_MS;
	const uint64_t born = mono_ms();

	for (;;) {
		uint64_t now = mono_ms();

		/* One line with the effective settings, once the group has lived for
		 * ANNOUNCE_MS: commands that only inspect PHP (php-fpm -m, -i, -t)
		 * end before that, and this process exits with them, silently. */
		if (!announced && now - born >= ANNOUNCE_MS) {
			say(pp_cfg.startup_line);
			announced = true;
		}

		if (lfd < 0 && now >= next_try) {
			int r = try_listen();
			if (r >= 0) {
				lfd = r;
				if (warned) {
					say("php_prometheus: now listening on port ");
					say_u64(pp_cfg.port_lo);
					say("\n");
				}
				warned = false;
				fail_since = 0;
				retry_ms = RETRY_MS;
			} else {
				/* A reload's old listener holds the port until the old group is
				 * gone, usually within seconds: retry quietly. Only a port held
				 * for WARN_MS is worth one line; after that, back off. */
				if (!fail_since) {
					fail_since = now;
				}
				if (!warned && now - fail_since >= WARN_MS) {
					say("php_prometheus: cannot listen on port ");
					say_u64(pp_cfg.port_lo);
					if (pp_cfg.port_hi != pp_cfg.port_lo) {
						say("-");
						say_u64(pp_cfg.port_hi);
					}
					say(" (errno ");
					say_u64((uint64_t) -r);
					say(r == -EADDRINUSE
						? ": address in use, another process holds the port); still retrying, up to every 30 s\n"
						: "); still retrying, up to every 30 s\n");
					warned = true;
				}
				if (now - fail_since >= WARN_MS) {
					retry_ms = retry_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : retry_ms * 2;
				}
				next_try = now + retry_ms;
			}
		}

		struct pollfd pfd[2 + MAX_CONNS];
		int map[2 + MAX_CONNS];
		int n = 0, free_conns = 0;
		int timeout = -1;

		pfd[n].fd = live_rd;
		pfd[n].events = POLLIN;
		map[n++] = -1;
		for (int i = 0; i < MAX_CONNS; i++) {
			conn_t *c = &conns[i];
			if (c->state == C_FREE) {
				free_conns++;
				continue;
			}
			pfd[n].fd = c->fd;
			pfd[n].events = c->state == C_READ ? POLLIN : POLLOUT;
			map[n++] = i;
			int left = c->deadline > now ? (int) (c->deadline - now) : 0;
			if (timeout < 0 || left < timeout) {
				timeout = left;
			}
		}
		int lidx = -1;
		if (lfd >= 0) {
			lidx = n;
			pfd[n].fd = lfd;
			pfd[n].events = POLLIN;
			map[n++] = -2;
		} else {
			int left = next_try > now ? (int) (next_try - now) : 0;
			if (timeout < 0 || left < timeout) {
				timeout = left;
			}
		}
		if (!announced) {
			int left = born + ANNOUNCE_MS > now ? (int) (born + ANNOUNCE_MS - now) : 0;
			if (timeout < 0 || left < timeout) {
				timeout = left;
			}
		}

		int report = pp_log_report(now, false);
		if (report >= 0 && (timeout < 0 || report < timeout)) {
			timeout = report;
		}

		int rc = poll(pfd, (nfds_t) n, timeout);
		if (rc < 0 && errno != EINTR) {
			say("php_prometheus " PHP_PROMETHEUS_VERSION ": error: the listener stopped (poll failed, errno ");
			say_u64((uint64_t) errno);
			say("); no metrics until PHP is restarted\n");
			_exit(1);
		}
		now = mono_ms();

		if (pfd[0].revents) {
			char b;
			ssize_t r = read(live_rd, &b, 1);
			if (r == 0 || (r < 0 && errno != EINTR && errno != EAGAIN)) {
				pp_log_report(now, true);
				_exit(0); /* the last PHP process of the group is gone */
			}
		}

		for (int k = 1; k < n; k++) {
			if (map[k] < 0 || !pfd[k].revents) {
				continue;
			}
			conn_t *c = &conns[map[k]];
			if (c->state == C_READ) {
				on_readable(c);
			} else if (c->state == C_WRITE) {
				on_writable(c);
			}
		}

		if (lidx >= 0 && (pfd[lidx].revents & POLLIN)) {
			for (;;) {
				int fd = accept4(lfd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
				if (fd < 0) {
					break;
				}
				conn_t *c = NULL;
				for (int i = 0; i < MAX_CONNS && free_conns; i++) {
					if (conns[i].state == C_FREE) {
						c = &conns[i];
						break;
					}
				}
				if (c) {
					free_conns--;
				} else if ((c = evict(now)) != NULL) {
					conn_close(c);
				} else {
					close(fd); /* over the connection cap */
					continue;
				}
				c->opened = now;
				c->fd = fd;
				c->state = C_READ;
				c->inlen = 0;
				c->metrics = false;
				c->finished = false;
				c->deadline = now + READ_MS;
			}
		}

		for (int i = 0; i < MAX_CONNS; i++) {
			if (conns[i].state != C_FREE && conns[i].deadline <= now) {
				conns[i].finished = false; /* timed out: not a finished scrape */
				conn_close(&conns[i]);
			}
		}
	}
}

/*
 * Called from MINIT. Double fork, so the listener is never a child of the
 * SAPI's own process manager (fpm, Apache, Swoole reap their children and
 * would see an unknown one).
 */
int pp_listener_start(void)
{
	int fds[2];
	if (pipe(fds) != 0) {
		return FAILURE;
	}
	/* write end: kept by PHP processes, dropped on exec */
	fcntl(fds[1], F_SETFD, FD_CLOEXEC);
	fcntl(fds[1], F_SETFL, O_NONBLOCK); /* a crashing process wakes the listener through it, and never waits */

	pid_t p = fork();
	if (p < 0) {
		close(fds[0]);
		close(fds[1]);
		return FAILURE;
	}
	if (p == 0) {
		close(fds[1]);
		pid_t q = fork();
		if (q == 0) {
			listener_main(fds[0]);
		}
		_exit(0);
	}
	close(fds[0]);
	while (waitpid(p, NULL, 0) < 0 && errno == EINTR) {
	}
	live_fd = fds[1];

	/* the token now lives in the listener only */
	memset(pp_cfg.token, 0, sizeof(pp_cfg.token));
	return SUCCESS;
}

int pp_listener_fd(void)
{
	return live_fd;
}

void pp_listener_stop(void)
{
	if (live_fd >= 0) {
		close(live_fd);
		live_fd = -1;
	}
}
