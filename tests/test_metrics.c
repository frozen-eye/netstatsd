#include "check.h"

#include <stdlib.h>

#include "netstatsd/counters.h"
#include "netstatsd/metrics.h"
#include "netstatsd/profile.h"

struct item {
	const char *name;
	uint64_t delta;
};

/* Processed group with the given deltas over two seconds. */
static struct ns_group make(const struct item *items, uint32_t n, bool hardware)
{
	struct ns_group g = { 0 };
	uint32_t i, j;

	if (ns_schema_reserve(&g.schema, n))
		abort();
	for (i = 0; i < n; i++)
		strcpy(g.schema.names[i], items[i].name);
	if (hardware)
		ns_profile_apply(&g.schema, "dsa");
	for (i = 0; !hardware && i < n; i++)
		for (j = 0; j < ns_standard_count; j++)
			if (!strcmp(ns_standard_desc[j].raw, items[i].name))
				g.schema.desc[i] = &ns_standard_desc[j];
	if (ns_group_reserve(&g))
		abort();
	g.status = NS_BACKEND_OK;
	g.t_cur = NS_SEC;
	ns_group_process(&g, 0);
	for (i = 0; i < n; i++)
		g.cur[i] = items[i].delta;
	g.t_cur = 3 * NS_SEC;
	ns_group_process(&g, 0);
	return g;
}

static void done(struct ns_group *g)
{
	ns_group_free(g);
	ns_schema_free(&g->schema);
}

#define EXPECT(id, expected)                            \
	do {                                            \
		CHECK(m.valid[id]);                     \
		CHECK_NEAR(m.value[id], (double)(expected)); \
	} while (0)
#define N(a) ((uint32_t)(sizeof(a) / sizeof((a)[0])))

static void standard_metrics(void)
{
	static const struct item items[] = {
		{ "rx_bytes", 2000000 }, { "rx_packets", 2000 },
		{ "tx_bytes", 1000000 }, { "tx_packets", 4000 },
		{ "rx_errors", 500 },	 { "rx_dropped", 10 },
		{ "multicast", 3000 },
	};
	struct ns_group g = make(items, N(items), false);
	struct ns_metrics m;

	ns_metrics_compute(&g, 100, &m);
	EXPECT(NS_M_RX_BYTES_PER_S, 1000000);
	EXPECT(NS_M_RX_BPS, 8000000);
	EXPECT(NS_M_TX_BPS, 4000000);
	EXPECT(NS_M_RX_UTILIZATION_PCT, 8);
	EXPECT(NS_M_TX_UTILIZATION_PCT, 4);
	EXPECT(NS_M_RX_PPS, 1000);
	EXPECT(NS_M_TX_PPS, 2000);
	EXPECT(NS_M_RX_AVG_FRAME_BYTES, 1000);
	EXPECT(NS_M_TX_AVG_FRAME_BYTES, 250);
	EXPECT(NS_M_RX_ERRORS_PER_S, 250);
	EXPECT(NS_M_RX_ERROR_RATIO, 0.2);
	EXPECT(NS_M_RX_DISCARDS_PER_S, 5);
	EXPECT(NS_M_RX_MULTICAST_PPS, 1500);
	/* Counted elsewhere than rx_packets: a ratio would be meaningless. */
	CHECK(!m.valid[NS_M_RX_MULTICAST_RATIO]);
	/* Missing counters are not zeros. */
	CHECK(!m.valid[NS_M_RX_BROADCAST_PPS]);
	CHECK(!m.valid[NS_M_TX_ERRORS_PER_S]);
	CHECK(!m.valid[NS_M_FRAMES_64_RATIO]);
	ns_metrics_compute(&g, 0, &m);
	CHECK(!m.valid[NS_M_RX_UTILIZATION_PCT]);
	CHECK(m.valid[NS_M_RX_BPS]);
	done(&g);
}

static const struct item hw[] = {
	/* host traffic, must not leak into the port metrics */
	{ "rx_packets", 77 }, { "rx_bytes", 7777 },
	{ "in_good_octets", 200000 }, { "in_unicast", 600 },
	{ "in_broadcasts", 300 }, { "in_multicasts", 100 },
	{ "out_octets", 64000 }, { "out_unicast", 1000 },
	{ "out_broadcasts", 0 }, { "out_multicasts", 0 },
	{ "in_fcs_error", 4 }, { "in_undersize", 1 }, { "in_fragments", 2 },
	{ "in_oversize", 1 }, { "in_jabber", 2 }, { "in_rx_error", 50 },
	{ "hist_64bytes", 100 }, { "hist_65_127bytes", 300 },
	{ "hist_128_255bytes", 0 }, { "hist_256_511bytes", 0 },
	{ "hist_512_1023bytes", 0 }, { "hist_1024_max_bytes", 600 },
};

static void hardware_metrics(void)
{
	struct ns_group g = make(hw, N(hw), true);
	struct ns_metrics m;

	CHECK(g.schema.profile != NULL);
	ns_metrics_compute(&g, 100, &m);
	EXPECT(NS_M_RX_BPS, 800000);
	EXPECT(NS_M_RX_PPS, 500);
	EXPECT(NS_M_RX_BROADCAST_PPS, 150);
	EXPECT(NS_M_RX_BROADCAST_RATIO, 0.3);
	EXPECT(NS_M_RX_MULTICAST_RATIO, 0.1);
	EXPECT(NS_M_TX_BROADCAST_RATIO, 0);
	EXPECT(NS_M_RX_AVG_FRAME_BYTES, 200);
	EXPECT(NS_M_TX_AVG_FRAME_BYTES, 64);
	EXPECT(NS_M_RX_ERRORS_PER_S, 5);
	EXPECT(NS_M_FRAMES_64_RATIO, 0.1);
	EXPECT(NS_M_FRAMES_1024_MAX_RATIO, 0.6);
	done(&g);
}

static void ocelot_metrics(void)
{
	static const struct item items[] = {
		{ "rx_packets", 77 }, { "rx_bytes", 7777 },
		{ "rx_octets", 200000 }, { "rx_unicast", 600 },
		{ "rx_broadcast", 300 }, { "rx_multicast", 100 },
		{ "rx_shorts", 1 }, { "rx_fragments", 2 }, { "rx_jabbers", 3 },
		{ "rx_longs", 4 }, { "rx_crc_align_errs", 10 },
		{ "rx_sym_errs", 500 },
		{ "rx_frames_below_65_octets", 100 },
		{ "rx_frames_65_to_127_octets", 300 },
		{ "rx_frames_128_to_255_octets", 0 },
		{ "rx_frames_256_to_511_octets", 0 },
		{ "rx_frames_512_to_1023_octets", 0 },
		{ "rx_frames_1024_to_1526_octets", 400 },
		{ "rx_frames_over_1526_octets", 200 },
		{ "tx_octets", 64000 }, { "tx_unicast", 700 },
		{ "tx_broadcast", 200 }, { "tx_multicast", 100 },
		/* must not leak into the RX histogram */
		{ "tx_frames_below_65_octets", 1000 },
		{ "tx_drops", 5 }, { "tx_aged", 1 },
		{ "drop_local", 1000 }, { "rx_red_prio_0", 1000 },
		{ "drop_tail", 2 }, { "drop_yellow_prio_3", 4 },
		{ "drop_green_prio_7", 8 },
	};
	struct ns_group g = make(items, N(items), true);
	struct ns_metrics m;

	CHECK(g.schema.profile != NULL);
	ns_metrics_compute(&g, 100, &m);
	EXPECT(NS_M_RX_BPS, 800000);
	EXPECT(NS_M_TX_BPS, 256000);
	EXPECT(NS_M_RX_PPS, 500);
	EXPECT(NS_M_TX_PPS, 500);
	EXPECT(NS_M_RX_BROADCAST_RATIO, 0.3);
	EXPECT(NS_M_TX_BROADCAST_RATIO, 0.2);
	EXPECT(NS_M_RX_MULTICAST_RATIO, 0.1);
	EXPECT(NS_M_RX_ERRORS_PER_S, 10);
	CHECK(!m.valid[NS_M_TX_ERRORS_PER_S]);
	EXPECT(NS_M_RX_DISCARDS_PER_S, 7);
	EXPECT(NS_M_TX_DISCARDS_PER_S, 3);
	EXPECT(NS_M_FRAMES_64_RATIO, 0.1);
	EXPECT(NS_M_FRAMES_1024_MAX_RATIO, 0.6);
	done(&g);
}

static void one_invalid_input(void)
{
	struct ns_group g = make(hw, N(hw), true);
	struct ns_metrics m;

	g.state[5] = NS_DELTA_READ_ERROR;	/* in_multicasts */
	ns_metrics_compute(&g, 100, &m);
	CHECK(!m.valid[NS_M_RX_PPS]);
	CHECK(!m.valid[NS_M_RX_BROADCAST_RATIO]);
	CHECK(!m.valid[NS_M_RX_AVG_FRAME_BYTES]);
	CHECK(m.valid[NS_M_RX_BPS]);
	CHECK(m.valid[NS_M_RX_BROADCAST_PPS]);
	CHECK(m.valid[NS_M_TX_PPS]);
	done(&g);
}

static void division_by_zero(void)
{
	struct item idle[N(hw)];
	struct ns_group g;
	struct ns_metrics m;
	int i;

	memcpy(idle, hw, sizeof(hw));
	for (i = 0; i < (int)N(hw); i++)
		idle[i].delta = 0;
	g = make(idle, N(idle), true);
	ns_metrics_compute(&g, 100, &m);
	EXPECT(NS_M_RX_BPS, 0);
	EXPECT(NS_M_RX_PPS, 0);
	CHECK(!m.valid[NS_M_RX_AVG_FRAME_BYTES]);
	CHECK(!m.valid[NS_M_RX_BROADCAST_RATIO]);
	CHECK(!m.valid[NS_M_RX_ERROR_RATIO]);
	CHECK(!m.valid[NS_M_FRAMES_64_RATIO]);
	g.elapsed_ns = 0;
	ns_metrics_compute(&g, 100, &m);
	for (i = 0; i < NS_M_COUNT; i++)
		CHECK(!m.valid[i]);
	ns_metrics_compute(NULL, 100, &m);
	CHECK(!m.valid[NS_M_RX_BPS]);
	done(&g);
}

static void names_complete(void)
{
	int i;

	for (i = 0; i < NS_M_COUNT; i++)
		CHECK(ns_metric_name((enum ns_metric)i) != NULL);
}

int main(void)
{
	RUN(standard_metrics);
	RUN(hardware_metrics);
	RUN(ocelot_metrics);
	RUN(one_invalid_input);
	RUN(division_by_zero);
	RUN(names_complete);
	return TEST_RESULT();
}
