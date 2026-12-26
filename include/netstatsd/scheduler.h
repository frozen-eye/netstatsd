#ifndef NETSTATSD_SCHEDULER_H
#define NETSTATSD_SCHEDULER_H

#include <stdint.h>

struct ns_scheduler {
	uint64_t interval_ns;
	uint64_t next_ns;
	uint64_t overruns;	/* cycles that ran past the next deadline */
	uint64_t skipped;	/* deadlines dropped because of overruns */
};

void ns_sched_init(struct ns_scheduler *s, uint64_t start_ns,
		   uint64_t interval_ns);
/*
 * Call at the end of a cycle. Returns the number of missed deadlines, which
 * are skipped.
 */
uint64_t ns_sched_advance(struct ns_scheduler *s, uint64_t now_ns);

#endif
