/* Counter processing: deltas, wraparound, reset and glitch detection. */
#ifndef NETSTATSD_COUNTERS_H
#define NETSTATSD_COUNTERS_H

#include "netstatsd/types.h"

/* Make the value arrays large enough for g->schema.count entries. */
int ns_group_reserve(struct ns_group *g);
void ns_group_free(struct ns_group *g);
/* Forget all history; the next sample becomes a first sample. */
void ns_group_reset(struct ns_group *g);

/*
 * Compare g->cur / g->t_cur with the last successful sample, fill g->delta and
 * g->state, then make the current sample the new baseline.
 *
 * speed_mbps is the highest link speed that applied during the interval, or 0
 * when unknown. It bounds physically plausible increments.
 */
void ns_group_process(struct ns_group *g, uint32_t speed_mbps);

/* Largest plausible increment, UINT64_MAX when no bound is known. */
uint64_t ns_max_increment(enum ns_unit unit, uint32_t speed_mbps,
			  uint64_t elapsed_ns);

static inline bool ns_delta_valid(uint8_t state)
{
	return state == NS_DELTA_OK || state == NS_DELTA_WRAP ||
	       state == NS_DELTA_MAY_ALIAS;
}

const char *ns_delta_state_name(uint8_t state);

#endif
