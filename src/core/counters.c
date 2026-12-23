#include "netstatsd/counters.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

int ns_group_reserve(struct ns_group *g)
{
	uint32_t n = g->schema.count;

	if (n <= g->cap)
		return 0;
	ns_group_free(g);
	g->cur = calloc(n, sizeof(*g->cur));
	g->prev = calloc(n, sizeof(*g->prev));
	g->delta = calloc(n, sizeof(*g->delta));
	g->zero_ref = calloc(n, sizeof(*g->zero_ref));
	g->state = calloc(n, sizeof(*g->state));
	g->base_ok = calloc(n, sizeof(*g->base_ok));
	if (!g->cur || !g->prev || !g->delta || !g->zero_ref || !g->state ||
	    !g->base_ok) {
		ns_group_free(g);
		return -ENOMEM;
	}
	g->cap = n;
	ns_group_reset(g);
	return 0;
}

void ns_group_free(struct ns_group *g)
{
	free(g->cur);
	free(g->prev);
	free(g->delta);
	free(g->zero_ref);
	free(g->state);
	free(g->base_ok);
	g->cur = g->prev = g->delta = g->zero_ref = NULL;
	g->state = NULL;
	g->base_ok = NULL;
	g->cap = 0;
}

void ns_group_reset(struct ns_group *g)
{
	g->has_prev = false;
	g->has_delta = false;
	g->discontinuity = false;
	g->elapsed_ns = 0;
	if (g->cap) {
		memset(g->zero_ref, 0, g->cap * sizeof(*g->zero_ref));
		memset(g->state, NS_DELTA_NO_BASELINE, g->cap);
		memset(g->base_ok, 0, g->cap * sizeof(*g->base_ok));
	}
}

uint64_t ns_max_increment(enum ns_unit unit, uint32_t speed_mbps,
			  uint64_t elapsed_ns)
{
	double bits, bits_per_unit, max;

	if (!speed_mbps)
		return UINT64_MAX;
	/*
	 * 10% covers clock tolerance. Two extra seconds cover drivers that
	 * refresh cached statistics periodically and publish them in steps.
	 */
	bits = speed_mbps * 1e6 * 1.1 * ((double)elapsed_ns / 1e9 + 2.0);

	switch (unit) {
	case NS_UNIT_OCTETS:
		bits_per_unit = 8;
		break;
	case NS_UNIT_FRAMES:
		/* 64-byte frame, preamble and inter-frame gap */
		bits_per_unit = 84 * 8;
		break;
	case NS_UNIT_EVENTS:
		/* shortest activity on the wire: preamble, 1 byte, gap */
		bits_per_unit = 21 * 8;
		break;
	default:
		return UINT64_MAX;
	}
	max = bits / bits_per_unit;
	return max >= 1.8e19 ? UINT64_MAX : (uint64_t)max;
}

static uint64_t width_mask(uint8_t width)
{
	return width && width < 64 ? (1ull << width) - 1 : UINT64_MAX;
}

/* Classify one counter that has a baseline, and compute its delta. */
static uint8_t classify(const struct ns_counter_desc *d, uint64_t prev,
			uint64_t cur, uint32_t speed_mbps, uint64_t elapsed_ns,
			uint64_t *delta)
{
	uint8_t width = d ? d->width : 0;
	uint64_t mask = width_mask(width);
	bool narrow = width && width < 64;
	uint64_t max = ns_max_increment(d ? d->unit : NS_UNIT_UNKNOWN,
					speed_mbps, elapsed_ns);

	if (cur >= prev) {
		*delta = cur - prev;
		if (*delta > max)
			return NS_DELTA_IMPLAUSIBLE;
		/*
		 * More than one full turn may fit into the interval. With an
		 * unknown rate this is only a practical concern for counters
		 * of 16 bits and less.
		 */
		if (*delta && narrow && max > mask &&
		    (max != UINT64_MAX || width <= 16))
			return NS_DELTA_MAY_ALIAS;
		return NS_DELTA_OK;
	}

	/* Not known to be accumulating: it may well be a gauge. */
	if (!d || d->accum != NS_ACCUM_MONOTONIC)
		return NS_DELTA_AMBIGUOUS;
	if (!narrow)
		return NS_DELTA_RESET;
	/* A wrap and a reset look the same without a usable rate bound. */
	if (max > mask)
		return NS_DELTA_AMBIGUOUS;
	*delta = mask - prev + cur + 1;
	return *delta <= max ? NS_DELTA_WRAP : NS_DELTA_RESET;
}

void ns_group_process(struct ns_group *g, uint32_t speed_mbps)
{
	uint32_t n = g->schema.count;
	bool have_base = g->has_prev && g->t_cur > g->t_prev;
	bool group_reset = false;
	uint32_t i;

	g->discontinuity = false;
	g->has_delta = have_base;
	g->elapsed_ns = have_base ? g->t_cur - g->t_prev : 0;

	for (i = 0; i < n; i++) {
		const struct ns_counter_desc *d = g->schema.desc[i];
		uint64_t cur = g->cur[i];

		g->delta[i] = 0;
		/*
		 * Drivers report failed register reads as all-ones. A value
		 * beyond the counter width cannot be a reading either.
		 */
		if (cur == UINT64_MAX || cur > width_mask(d ? d->width : 0))
			g->state[i] = NS_DELTA_READ_ERROR;
		else if (!have_base || !g->base_ok[i])
			g->state[i] = NS_DELTA_NO_BASELINE;
		else
			g->state[i] = classify(d, g->prev[i], cur, speed_mbps,
					       g->elapsed_ns, &g->delta[i]);

		/*
		 * Some drivers report zeros when a hardware snapshot fails.
		 * When the counter then returns to its former level, the jump
		 * from zero is not traffic.
		 */
		if (g->zero_ref[i] && cur && g->state[i] != NS_DELTA_READ_ERROR) {
			if (cur >= g->zero_ref[i] && ns_delta_valid(g->state[i])) {
				g->state[i] = NS_DELTA_AMBIGUOUS;
				g->discontinuity = true;
			}
			g->zero_ref[i] = 0;
		}
		if (!cur && have_base && g->base_ok[i] && g->prev[i] &&
		    g->state[i] != NS_DELTA_WRAP)
			g->zero_ref[i] = g->prev[i];

		if (g->state[i] == NS_DELTA_RESET)
			group_reset = true;
		if (g->state[i] == NS_DELTA_IMPLAUSIBLE)
			g->discontinuity = true;
	}

	/*
	 * A reset affects all counters of the device. Those that already
	 * exceed their old value would otherwise yield a wrong valid delta.
	 */
	if (group_reset) {
		g->discontinuity = true;
		for (i = 0; i < n; i++)
			if (g->state[i] != NS_DELTA_READ_ERROR &&
			    g->state[i] != NS_DELTA_NO_BASELINE)
				g->state[i] = NS_DELTA_RESET;
	}

	for (i = 0; i < n; i++) {
		if (!ns_delta_valid(g->state[i]))
			g->delta[i] = 0;
		g->base_ok[i] = g->state[i] != NS_DELTA_READ_ERROR;
		g->prev[i] = g->cur[i];
	}
	g->t_prev = g->t_cur;
	g->has_prev = true;
}

const char *ns_delta_state_name(uint8_t state)
{
	static const char *const names[] = {
		[NS_DELTA_NO_BASELINE] = "no_baseline",
		[NS_DELTA_OK] = "ok",
		[NS_DELTA_WRAP] = "wrap",
		[NS_DELTA_MAY_ALIAS] = "may_alias",
		[NS_DELTA_AMBIGUOUS] = "ambiguous",
		[NS_DELTA_RESET] = "reset",
		[NS_DELTA_IMPLAUSIBLE] = "implausible",
		[NS_DELTA_READ_ERROR] = "read_error",
	};

	return state < sizeof(names) / sizeof(names[0]) ? names[state] : "?";
}
