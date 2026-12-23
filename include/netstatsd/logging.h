/* Operational logging to standard error, never mixed with datasets. */
#ifndef NETSTATSD_LOGGING_H
#define NETSTATSD_LOGGING_H

#include <stdbool.h>
#include <stdint.h>

enum ns_log_level { NS_LOG_ERROR, NS_LOG_WARNING, NS_LOG_INFO, NS_LOG_DEBUG };

void ns_log_init(enum ns_log_level level);
void ns_log(enum ns_log_level level, const char *fmt, ...)
	__attribute__((format(printf, 2, 3)));

/* Zero-initialize. Allows one message per NS_RATELIMIT_NS. */
#define NS_RATELIMIT_NS (60ull * 1000000000ull)
struct ns_ratelimit {
	uint64_t last;
	uint32_t suppressed;
};
/* True when a message may be logged; *suppressed gets the skipped count. */
bool ns_ratelimit_ok(struct ns_ratelimit *rl, uint64_t now_ns,
		     uint32_t *suppressed);

#endif
