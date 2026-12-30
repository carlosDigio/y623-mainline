// Person hooks: plain-HTTP GETs sent from their own thread, so that a slow or
// unreachable server never delays the detection. A failed request is repeated
// after 1, 2, 4, 8 and then every 15 s, for up to HOOK_KEEP_S.
//
// Only the latest state matters: "gone" is sent after a pending "appeared", and
// a person who comes back meanwhile cancels the pending "gone".
#ifndef HOOK_H
#define HOOK_H
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#ifndef HOOK_KEEP_S
#define HOOK_KEEP_S	300
#endif
#define HOOK_GAP_MAX_S	15

static void logmsg(const char *fmt, ...);

/* GET http://host[:port]/path, 2 s timeouts; returns the HTTP status or -errno */
static int http_get(const char *url)
{
	char host[128], port[8] = "80", path[512] = "/";
	const char *p = url;
	if (strncmp(p, "http://", 7))
		return -EINVAL;
	p += 7;
	size_t hl = strcspn(p, ":/");
	if (hl == 0 || hl >= sizeof(host))
		return -EINVAL;
	memcpy(host, p, hl); host[hl] = 0; p += hl;
	if (*p == ':') {
		size_t pl = strcspn(++p, "/");
		if (pl == 0 || pl >= sizeof(port))
			return -EINVAL;
		memcpy(port, p, pl); port[pl] = 0; p += pl;
	}
	if (*p)
		snprintf(path, sizeof(path), "%s", p);

	struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *ai;
	if (getaddrinfo(host, port, &hints, &ai))
		return -EHOSTUNREACH;
	int fd = socket(AF_INET, SOCK_STREAM, 0), status = -EPROTO;
	if (fd < 0) { status = -errno; freeaddrinfo(ai); return status; }
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	fcntl(fd, F_SETFL, O_NONBLOCK);
	if (connect(fd, ai->ai_addr, ai->ai_addrlen) && errno != EINPROGRESS) {
		status = -errno;
		goto out;
	}
	struct pollfd pf = { .fd = fd, .events = POLLOUT };
	int err = 0; socklen_t el = sizeof(err);
	if (poll(&pf, 1, 2000) != 1) {
		status = -ETIMEDOUT;
		goto out;
	}
	if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) || err) {
		status = err ? -err : -EIO;
		goto out;
	}
	char req[768];
	int n = snprintf(req, sizeof(req), "GET %s HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n", path, host);
	if (write(fd, req, n) != n) {
		status = -EIO;
		goto out;
	}
	char resp[64];
	pf.events = POLLIN;
	if (poll(&pf, 1, 2000) != 1) {
		status = -ETIMEDOUT;
	} else if ((n = read(fd, resp, sizeof(resp) - 1)) > 12) {
		resp[n] = 0;
		if (!strncmp(resp, "HTTP/1.", 7))
			status = atoi(resp + 9);
	}
out:
	close(fd);
	freeaddrinfo(ai);
	return status;
}

/* index 0: gone, 1: appeared (always sent first) */
static struct hook {
	char url[256];
	int pending, tries;
	unsigned id;
	double since, next;
} hooks[2];
static pthread_mutex_t hook_lock = PTHREAD_MUTEX_INITIALIZER;
static int hook_pipe[2] = { -1, -1 };

static double hook_now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static void hook_done(int on, unsigned id, int status)
{
	static const char *const name[2] = { "off", "on" };
	struct hook *h = &hooks[on];
	int tries, retry = 0, gap = 0;

	pthread_mutex_lock(&hook_lock);
	if (h->id != id) {	/* replaced or cancelled during the request */
		pthread_mutex_unlock(&hook_lock);
		return;
	}
	tries = ++h->tries;
	if (status >= 200 && status < 400) {
		h->pending = 0;
	} else {
		gap = tries < 5 ? 1 << (tries - 1) : HOOK_GAP_MAX_S;
		h->next = hook_now() + gap;
		retry = h->next - h->since <= HOOK_KEEP_S;
		h->pending = retry;
	}
	pthread_mutex_unlock(&hook_lock);

	if (status > 0 && status >= 200 && status < 400)
		logmsg("person %s hook: HTTP %d%s", name[on], status, tries > 1 ? " (after retrying)" : "");
	else if (retry)
		logmsg("person %s hook: failed (%s %d), try %d, again in %d s", name[on],
		       status < 0 ? strerror(-status) : "HTTP", status, tries, gap);
	else
		logmsg("person %s hook: given up after %d tries (%s %d)", name[on], tries,
		       status < 0 ? strerror(-status) : "HTTP", status);
}

static void *hook_thread(void *arg)
{
	(void)arg;
	for (;;) {
		char url[256], drain[16];
		unsigned id = 0;
		int wait = -1, send = 0;

		pthread_mutex_lock(&hook_lock);
		int on = hooks[1].pending;
		if (hooks[on].pending) {
			double left = hooks[on].next - hook_now();
			if (left <= 0) {
				send = 1;
				id = hooks[on].id;
				memcpy(url, hooks[on].url, sizeof(url));
			} else {
				wait = (int)(left * 1000) + 1;
			}
		}
		pthread_mutex_unlock(&hook_lock);
		if (send) {
			hook_done(on, id, http_get(url));
			continue;
		}
		struct pollfd pf = { .fd = hook_pipe[0], .events = POLLIN };
		if (poll(&pf, 1, wait) == 1 && read(hook_pipe[0], drain, sizeof(drain)) < 0)
			usleep(100000);
	}
	return NULL;
}

/* Queue the hook for "a person appeared" (on) or "is gone"; never blocks. */
static void hook_send(int on, const char *url)
{
	pthread_mutex_lock(&hook_lock);
	struct hook *h = &hooks[on];
	if (on) {
		hooks[0].pending = 0;
		hooks[0].id++;
	}
	snprintf(h->url, sizeof(h->url), "%s", url ? url : "");
	h->id++;
	h->tries = 0;
	h->since = h->next = hook_now();
	h->pending = h->url[0] != 0;
	pthread_mutex_unlock(&hook_lock);
	if (write(hook_pipe[1], "", 1) < 0) { }	/* full: the thread is awake anyway */
}

static int hook_start(void)
{
	pthread_t t;
	if (pipe(hook_pipe))
		return -1;
	for (int i = 0; i < 2; i++) {
		fcntl(hook_pipe[i], F_SETFD, FD_CLOEXEC);
		fcntl(hook_pipe[i], F_SETFL, O_NONBLOCK);
	}
	if (pthread_create(&t, NULL, hook_thread, NULL))
		return -1;
	return pthread_detach(t);
}
#endif
