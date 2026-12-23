/* Fixed-rate schedule on the monotonic clock. Pure arithmetic, no I/O. */
#ifndef NETSTATSD_SCHEDULER_H
#define NETSTATSD_SCHEDULER_H

#include <stdint.h>

struct ns_scheduler {
	uint64_t interval_ns;
	uint64_t next_ns;	/* next deadline */
	uint64_t overruns;	/* cycles that ran past the next deadline */
	uint64_t skipped;	/* deadlines dropped because of overruns */
};

/* The first deadline is start_ns itself. */
void ns_sched_init(struct ns_scheduler *s, uint64_t start_ns,
		   uint64_t interval_ns);
/*
 * Call when the cycle of the current deadline has finished. Missed deadlines
 * are skipped, never replayed. Returns the number of skipped deadlines.
 */
uint64_t ns_sched_advance(struct ns_scheduler *s, uint64_t now_ns);

#endif
