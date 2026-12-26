#ifndef NETSTATSD_COUNTERS_H
#define NETSTATSD_COUNTERS_H

#include "netstatsd/types.h"

int ns_group_reserve(struct ns_group *g);
void ns_group_free(struct ns_group *g);
/* Drops the baseline. */
void ns_group_reset(struct ns_group *g);

/*
 * Computes delta and state from cur/prev, then moves the baseline to cur.
 * speed_mbps: highest link speed during the interval, 0 if unknown.
 */
void ns_group_process(struct ns_group *g, uint32_t speed_mbps);

/* UINT64_MAX: no limit known */
uint64_t ns_max_increment(enum ns_unit unit, uint32_t speed_mbps,
			  uint64_t elapsed_ns);

static inline bool ns_delta_valid(uint8_t state)
{
	return state == NS_DELTA_OK || state == NS_DELTA_WRAP ||
	       state == NS_DELTA_MAY_ALIAS;
}

const char *ns_delta_state_name(uint8_t state);

#endif
