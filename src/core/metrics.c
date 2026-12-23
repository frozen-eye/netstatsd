/* Formulas, units and sources are documented in docs/counter-semantics.md. */
#include "netstatsd/metrics.h"

#include <math.h>
#include <string.h>

#include "netstatsd/counters.h"

struct value {
	double v;
	bool ok;
};

static struct value invalid(void)
{
	return (struct value){ 0, false };
}

static struct value add(struct value a, struct value b)
{
	return (struct value){ a.v + b.v, a.ok && b.ok };
}

static struct value scale(struct value a, double f)
{
	return (struct value){ a.v * f, a.ok };
}

static struct value ratio(struct value num, struct value den)
{
	if (!num.ok || !den.ok || den.v <= 0)
		return invalid();
	return (struct value){ num.v / den.v, true };
}

static struct value first_ok(struct value a, struct value b)
{
	return a.ok ? a : b;
}

static void set(struct ns_metrics *m, enum ns_metric id, struct value v)
{
	if (v.ok && isfinite(v.v)) {
		m->value[id] = v.v;
		m->valid[id] = true;
	}
}

void ns_metrics_compute(const struct ns_group *g, uint32_t speed_mbps,
			struct ns_metrics *out)
{
	struct value in[NS_N_COUNT] = { 0 };
	bool seen[NS_N_COUNT] = { false };
	struct value rx, tx, hist, per_s;
	double inv_s;
	uint32_t i;

	memset(out, 0, sizeof(*out));
	if (!g || g->status != NS_BACKEND_OK || !g->has_delta || !g->elapsed_ns)
		return;

	for (i = 0; i < g->schema.count; i++) {
		const struct ns_counter_desc *d = g->schema.desc[i];
		struct value v;

		if (!d || d->norm == NS_N_NONE)
			continue;
		v.v = (double)g->delta[i];
		v.ok = ns_delta_valid(g->state[i]);
		in[d->norm] = seen[d->norm] ? add(in[d->norm], v) : v;
		seen[d->norm] = true;
	}

	inv_s = 1e9 / (double)g->elapsed_ns;
	rx = seen[NS_N_RX_FRAMES] ? in[NS_N_RX_FRAMES] :
	     add(add(in[NS_N_RX_UCAST], in[NS_N_RX_BCAST]), in[NS_N_RX_MCAST]);
	tx = seen[NS_N_TX_FRAMES] ? in[NS_N_TX_FRAMES] :
	     add(add(in[NS_N_TX_UCAST], in[NS_N_TX_BCAST]), in[NS_N_TX_MCAST]);

	per_s = scale(in[NS_N_RX_OCTETS], inv_s);
	set(out, NS_M_RX_BYTES_PER_S, per_s);
	set(out, NS_M_RX_BPS, scale(per_s, 8));
	if (speed_mbps)
		set(out, NS_M_RX_UTILIZATION_PCT,
		    scale(per_s, 8 * 100 / (speed_mbps * 1e6)));
	per_s = scale(in[NS_N_TX_OCTETS], inv_s);
	set(out, NS_M_TX_BYTES_PER_S, per_s);
	set(out, NS_M_TX_BPS, scale(per_s, 8));
	if (speed_mbps)
		set(out, NS_M_TX_UTILIZATION_PCT,
		    scale(per_s, 8 * 100 / (speed_mbps * 1e6)));

	set(out, NS_M_RX_PPS, scale(rx, inv_s));
	set(out, NS_M_TX_PPS, scale(tx, inv_s));
	set(out, NS_M_RX_BROADCAST_PPS, scale(in[NS_N_RX_BCAST], inv_s));
	set(out, NS_M_TX_BROADCAST_PPS, scale(in[NS_N_TX_BCAST], inv_s));
	set(out, NS_M_RX_MULTICAST_PPS,
	    scale(first_ok(in[NS_N_RX_MCAST], in[NS_N_RX_MCAST_DEVICE]), inv_s));
	set(out, NS_M_TX_MULTICAST_PPS, scale(in[NS_N_TX_MCAST], inv_s));
	set(out, NS_M_RX_BROADCAST_RATIO, ratio(in[NS_N_RX_BCAST], rx));
	set(out, NS_M_TX_BROADCAST_RATIO, ratio(in[NS_N_TX_BCAST], tx));
	set(out, NS_M_RX_MULTICAST_RATIO, ratio(in[NS_N_RX_MCAST], rx));
	set(out, NS_M_TX_MULTICAST_RATIO, ratio(in[NS_N_TX_MCAST], tx));
	set(out, NS_M_RX_AVG_FRAME_BYTES, ratio(in[NS_N_RX_OCTETS], rx));
	set(out, NS_M_TX_AVG_FRAME_BYTES, ratio(in[NS_N_TX_OCTETS], tx));

	set(out, NS_M_RX_ERRORS_PER_S, scale(in[NS_N_RX_ERRORS], inv_s));
	set(out, NS_M_TX_ERRORS_PER_S, scale(in[NS_N_TX_ERRORS], inv_s));
	set(out, NS_M_RX_ERROR_RATIO,
	    ratio(in[NS_N_RX_ERRORS], add(rx, in[NS_N_RX_ERRORS])));
	set(out, NS_M_TX_ERROR_RATIO,
	    ratio(in[NS_N_TX_ERRORS], add(tx, in[NS_N_TX_ERRORS])));
	set(out, NS_M_RX_DISCARDS_PER_S, scale(in[NS_N_RX_DISCARDS], inv_s));
	set(out, NS_M_TX_DISCARDS_PER_S, scale(in[NS_N_TX_DISCARDS], inv_s));

	hist = (struct value){ 0, true };
	for (i = NS_N_HIST_64; i <= NS_N_HIST_1024_MAX; i++)
		hist = add(hist, in[i]);
	for (i = NS_N_HIST_64; i <= NS_N_HIST_1024_MAX; i++)
		set(out, NS_M_FRAMES_64_RATIO + (i - NS_N_HIST_64),
		    ratio(in[i], hist));
}

const char *ns_metric_name(enum ns_metric m)
{
	static const char *const names[NS_M_COUNT] = {
		[NS_M_RX_BYTES_PER_S] = "rx_bytes_per_s",
		[NS_M_TX_BYTES_PER_S] = "tx_bytes_per_s",
		[NS_M_RX_BPS] = "rx_bps",
		[NS_M_TX_BPS] = "tx_bps",
		[NS_M_RX_PPS] = "rx_pps",
		[NS_M_TX_PPS] = "tx_pps",
		[NS_M_RX_BROADCAST_PPS] = "rx_broadcast_pps",
		[NS_M_TX_BROADCAST_PPS] = "tx_broadcast_pps",
		[NS_M_RX_MULTICAST_PPS] = "rx_multicast_pps",
		[NS_M_TX_MULTICAST_PPS] = "tx_multicast_pps",
		[NS_M_RX_BROADCAST_RATIO] = "rx_broadcast_ratio",
		[NS_M_TX_BROADCAST_RATIO] = "tx_broadcast_ratio",
		[NS_M_RX_MULTICAST_RATIO] = "rx_multicast_ratio",
		[NS_M_TX_MULTICAST_RATIO] = "tx_multicast_ratio",
		[NS_M_RX_AVG_FRAME_BYTES] = "rx_avg_frame_bytes",
		[NS_M_TX_AVG_FRAME_BYTES] = "tx_avg_frame_bytes",
		[NS_M_RX_ERRORS_PER_S] = "rx_errors_per_s",
		[NS_M_TX_ERRORS_PER_S] = "tx_errors_per_s",
		[NS_M_RX_ERROR_RATIO] = "rx_error_ratio",
		[NS_M_TX_ERROR_RATIO] = "tx_error_ratio",
		[NS_M_RX_DISCARDS_PER_S] = "rx_discards_per_s",
		[NS_M_TX_DISCARDS_PER_S] = "tx_discards_per_s",
		[NS_M_RX_UTILIZATION_PCT] = "rx_utilization_pct",
		[NS_M_TX_UTILIZATION_PCT] = "tx_utilization_pct",
		[NS_M_FRAMES_64_RATIO] = "frames_64_ratio",
		[NS_M_FRAMES_65_127_RATIO] = "frames_65_127_ratio",
		[NS_M_FRAMES_128_255_RATIO] = "frames_128_255_ratio",
		[NS_M_FRAMES_256_511_RATIO] = "frames_256_511_ratio",
		[NS_M_FRAMES_512_1023_RATIO] = "frames_512_1023_ratio",
		[NS_M_FRAMES_1024_MAX_RATIO] = "frames_1024_max_ratio",
	};

	return names[m];
}
