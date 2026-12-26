#include "netstatsd/logging.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static enum ns_log_level max_level = NS_LOG_INFO;
static bool journal;

void ns_log_init(enum ns_log_level level)
{
	max_level = level;
	journal = getenv("JOURNAL_STREAM") && !isatty(STDERR_FILENO);
}

void ns_log(enum ns_log_level level, const char *fmt, ...)
{
	/* syslog priorities understood by the service manager */
	static const char *const prio[] = { "<3>", "<4>", "<6>", "<7>" };
	static const char *const word[] = { "error: ", "warning: ", "info: ",
					    "debug: " };
	char line[512];
	va_list ap;

	if (level > max_level)
		return;
	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	fprintf(stderr, "%s%s\n", journal ? prio[level] : word[level], line);
}

bool ns_ratelimit_ok(struct ns_ratelimit *rl, uint64_t now_ns,
		     uint32_t *suppressed)
{
	if (rl->last && now_ns - rl->last < NS_RATELIMIT_NS) {
		rl->suppressed++;
		return false;
	}
	*suppressed = rl->suppressed;
	rl->suppressed = 0;
	rl->last = now_ns ? now_ns : 1;
	return true;
}
