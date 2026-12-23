#include "netstatsd/output.h"

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <unistd.h>

/* A pipe reported as writable accepts this much without blocking. */
#define CHUNK 4096

struct stdout_ctx {
	sigset_t wait_mask;
	const volatile sig_atomic_t *stop;
};

static int stdout_write(void *ctx, const char *data, size_t len, uint64_t now_ns)
{
	struct stdout_ctx *c = ctx;

	(void)now_ns;
	while (len) {
		struct pollfd p = { .fd = STDOUT_FILENO, .events = POLLOUT };
		ssize_t n;

		if (ppoll(&p, 1, NULL, &c->wait_mask) < 0) {
			if (errno != EINTR)
				return -errno;
			if (*c->stop)
				return -EINTR;
			continue;
		}
		n = write(STDOUT_FILENO, data, len < CHUNK ? len : CHUNK);
		if (n < 0) {
			if (errno == EINTR || errno == EAGAIN)
				continue;
			return -errno;
		}
		data += n;
		len -= (size_t)n;
	}
	return 0;
}

static uint64_t stdout_tick(void *ctx, uint64_t now_ns)
{
	(void)ctx;
	(void)now_ns;
	return NS_NO_DEADLINE;
}

static void stdout_close(void *ctx, uint64_t now_ns)
{
	(void)now_ns;
	free(ctx);
}

int ns_stdout_open(struct ns_sink *sink, const sigset_t *wait_mask,
		   const volatile sig_atomic_t *stop)
{
	struct stdout_ctx *c = malloc(sizeof(*c));

	if (!c)
		return -ENOMEM;
	c->wait_mask = *wait_mask;
	c->stop = stop;
	*sink = (struct ns_sink){ c, stdout_write, stdout_tick, stdout_close };
	return 0;
}
