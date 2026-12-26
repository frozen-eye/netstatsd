#include "netstatsd/scheduler.h"

void ns_sched_init(struct ns_scheduler *s, uint64_t start_ns,
		   uint64_t interval_ns)
{
	s->interval_ns = interval_ns;
	s->next_ns = start_ns;
	s->overruns = 0;
	s->skipped = 0;
}

uint64_t ns_sched_advance(struct ns_scheduler *s, uint64_t now_ns)
{
	uint64_t missed = 0;

	s->next_ns += s->interval_ns;
	if (now_ns > s->next_ns) {
		missed = (now_ns - s->next_ns - 1) / s->interval_ns + 1;
		s->next_ns += missed * s->interval_ns;
		s->overruns++;
		s->skipped += missed;
	}
	return missed;
}
