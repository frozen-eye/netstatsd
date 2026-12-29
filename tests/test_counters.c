#include "check.h"

#include <stdlib.h>

#include "netstatsd/counters.h"
#include "netstatsd/profile.h"

#define DESC(name, w, u) \
	{ .raw = name, .width = w, .unit = u, .accum = NS_ACCUM_MONOTONIC }

static const struct ns_counter_desc d16 = DESC("c16", 16, NS_UNIT_FRAMES);
static const struct ns_counter_desc d32 = DESC("c32", 32, NS_UNIT_FRAMES);
static const struct ns_counter_desc d64 = DESC("c64", 64, NS_UNIT_OCTETS);

/* Group with one counter per descriptor, NULL meaning "unknown". */
static struct ns_group group(const struct ns_counter_desc *const *d, uint32_t n)
{
	struct ns_group g = { 0 };
	uint32_t i;

	if (ns_schema_reserve(&g.schema, n))
		abort();
	for (i = 0; i < n; i++)
		g.schema.desc[i] = d[i];
	if (ns_group_reserve(&g))
		abort();
	return g;
}

static void done(struct ns_group *g)
{
	ns_group_free(g);
	ns_schema_free(&g->schema);
}

/* One second passes between consecutive samples. */
static void sample(struct ns_group *g, uint32_t speed, const uint64_t *v)
{
	memcpy(g->cur, v, g->schema.count * sizeof(*v));
	g->t_cur += NS_SEC;
	ns_group_process(g, speed);
}

static struct ns_group pair(const struct ns_counter_desc *d, uint32_t speed,
			    uint64_t a, uint64_t b)
{
	struct ns_group g = group(&d, 1);

	sample(&g, speed, &a);
	CHECK(!g.has_delta);
	CHECK_U64(g.state[0], NS_DELTA_NO_BASELINE);
	sample(&g, speed, &b);
	CHECK(g.has_delta);
	return g;
}

static void expect(const struct ns_counter_desc *d, uint32_t speed, uint64_t a,
		   uint64_t b, uint8_t state, uint64_t delta)
{
	struct ns_group g = pair(d, speed, a, b);

	CHECK_STR(ns_delta_state_name(g.state[0]), ns_delta_state_name(state));
	CHECK_U64(g.delta[0], delta);
	CHECK_U64(g.elapsed_ns, NS_SEC);
	done(&g);
}

static void normal_increment(void)
{
	expect(&d32, 100, 1000, 1500, NS_DELTA_OK, 500);
	expect(&d64, 0, 1000, 1500, NS_DELTA_OK, 500);
	expect(NULL, 0, 1000, 1500, NS_DELTA_OK, 500);
}

static void zero_traffic(void)
{
	expect(&d32, 100, 1000, 1000, NS_DELTA_OK, 0);
	expect(&d16, 100, 7, 7, NS_DELTA_OK, 0);
	expect(&d64, 100, 0, 0, NS_DELTA_OK, 0);
}

static void wrap_16_bit(void)
{
	/* At 10 Mb/s less than one full turn fits into a second. */
	expect(&d16, 10, 65530, 10, NS_DELTA_WRAP, 16);
	/* At 100 Mb/s it may have turned more than once. */
	expect(&d16, 100, 65530, 10, NS_DELTA_AMBIGUOUS, 0);
	expect(&d16, 100, 10, 20, NS_DELTA_MAY_ALIAS, 10);
	/* Without a known speed nothing can be concluded. */
	expect(&d16, 0, 65530, 10, NS_DELTA_AMBIGUOUS, 0);
	expect(&d16, 0, 10, 20, NS_DELTA_MAY_ALIAS, 10);
}

static void wrap_32_bit(void)
{
	expect(&d32, 100, UINT32_MAX - 9, 90, NS_DELTA_WRAP, 100);
	expect(&d32, 100, UINT32_MAX, 0, NS_DELTA_WRAP, 1);
	expect(&d32, 1000, UINT32_MAX, 99, NS_DELTA_WRAP, 100);
	expect(&d32, 0, UINT32_MAX - 9, 90, NS_DELTA_AMBIGUOUS, 0);
}

static void counter_64_bit(void)
{
	expect(&d64, 100, 0xffffffffull, 0x100000000ull, NS_DELTA_OK, 1);
	expect(&d64, 0, UINT64_MAX - 10, UINT64_MAX - 1, NS_DELTA_OK, 9);
	/* A 64-bit counter does not wrap in practice: this is a reset. */
	expect(&d64, 100, UINT64_MAX - 10, 5, NS_DELTA_RESET, 0);
}

static void ambiguous_and_reset(void)
{
	/* Would be a wrap by 4.29e9 frames in one second. */
	expect(&d32, 100, 5000, 20, NS_DELTA_RESET, 0);
	/* An unknown statistic may be a gauge. */
	expect(NULL, 100, 5000, 20, NS_DELTA_AMBIGUOUS, 0);
}

static void implausible_increment(void)
{
	expect(&d64, 100, 1000, 1000 + 500000000ull, NS_DELTA_IMPLAUSIBLE, 0);
	expect(&d64, 1000, 1000, 1000 + 125000000ull, NS_DELTA_OK, 125000000);
	expect(&d64, 0, 1000, 1000 + 500000000ull, NS_DELTA_OK, 500000000);
}

static void read_errors(void)
{
	const struct ns_counter_desc *d = &d32;
	struct ns_group g = pair(d, 100, 100, UINT64_MAX);
	uint64_t v = 200;

	CHECK_U64(g.state[0], NS_DELTA_READ_ERROR);
	/* The error marker must not serve as a baseline. */
	sample(&g, 100, &v);
	CHECK_U64(g.state[0], NS_DELTA_NO_BASELINE);
	v = 210;
	sample(&g, 100, &v);
	CHECK_U64(g.state[0], NS_DELTA_OK);
	CHECK_U64(g.delta[0], 10);
	done(&g);
	/* Also anything that does not fit the counter width. */
	expect(&d32, 100, 100, 0x100000000ull, NS_DELTA_READ_ERROR, 0);
	expect(NULL, 0, 100, UINT64_MAX, NS_DELTA_READ_ERROR, 0);
}

static void reset_affects_whole_group(void)
{
	const struct ns_counter_desc *d[] = { &d64, &d32, NULL };
	struct ns_group g = group(d, 3);
	uint64_t a[] = { 100000, 10, 10 };
	uint64_t b[] = { 5000, 40, 40 };	/* 40 is past the old value */
	uint64_t c[] = { 6000, 50, 50 };

	sample(&g, 100, a);
	sample(&g, 100, b);
	CHECK(g.discontinuity);
	CHECK_U64(g.state[0], NS_DELTA_RESET);
	CHECK_U64(g.state[1], NS_DELTA_RESET);
	CHECK_U64(g.state[2], NS_DELTA_RESET);
	CHECK_U64(g.delta[1], 0);
	sample(&g, 100, c);
	CHECK(!g.discontinuity);
	CHECK_U64(g.delta[0], 1000);
	CHECK_U64(g.delta[1], 10);
	done(&g);
}

static void unknown_decrease_is_local(void)
{
	const struct ns_counter_desc *d[] = { NULL, &d64 };
	struct ns_group g = group(d, 2);
	uint64_t a[] = { 50, 100 }, b[] = { 40, 150 };

	sample(&g, 100, a);
	sample(&g, 100, b);
	CHECK(!g.discontinuity);
	CHECK_U64(g.state[0], NS_DELTA_AMBIGUOUS);
	CHECK_U64(g.delta[1], 50);
	done(&g);
}

/* A failed hardware snapshot shows up as zeros, then the values return. */
static void zero_glitch_makes_no_spike(void)
{
	const struct ns_counter_desc *d[] = { &d64, &d32 };
	struct ns_group g = group(d, 2);
	uint64_t a[] = { 90000, 900 }, zero[] = { 0, 0 };
	uint64_t b[] = { 90100, 901 }, c[] = { 90300, 903 };

	sample(&g, 100, a);
	sample(&g, 100, zero);
	CHECK(g.discontinuity);
	sample(&g, 100, zero);
	CHECK_U64(g.delta[0], 0);
	sample(&g, 100, b);
	CHECK(g.discontinuity);
	CHECK(!ns_delta_valid(g.state[0]));
	CHECK(!ns_delta_valid(g.state[1]));
	sample(&g, 100, c);
	CHECK(!g.discontinuity);
	CHECK_U64(g.delta[0], 200);
	CHECK_U64(g.delta[1], 2);
	done(&g);
}

static void group_reset_forgets(void)
{
	struct ns_group g = pair(&d32, 100, 1, 2);
	uint64_t v = 1000;

	ns_group_reset(&g);
	sample(&g, 100, &v);
	CHECK(!g.has_delta);
	CHECK_U64(g.state[0], NS_DELTA_NO_BASELINE);
	done(&g);
}

static void schema_names_are_unique(void)
{
	struct ns_schema s = { 0 };

	CHECK(!ns_schema_reserve(&s, 5));
	strcpy(s.names[0], "queue");
	strcpy(s.names[1], "a");
	strcpy(s.names[2], "queue");
	strcpy(s.names[4], "queue");
	CHECK(!ns_schema_uniquify(&s));
	CHECK_STR(s.names[0], "queue");
	CHECK_STR(s.names[1], "a");
	CHECK_STR(s.names[2], "queue#2");
	CHECK_STR(s.names[3], "unnamed");
	CHECK_STR(s.names[4], "queue#4");
	ns_schema_free(&s);
}

static void profile_matching(void)
{
	static const char *const names[] = {
		"rx_bytes", "in_good_octets", "in_fcs_error", "out_octets",
		"hist_1024_max_bytes", "sw_in_filtered", "something_new",
	};
	struct ns_schema s = { 0 };
	uint32_t i;

	CHECK(!ns_schema_reserve(&s, 7));
	for (i = 0; i < 7; i++)
		strcpy(s.names[i], names[i]);
	ns_profile_apply(&s, "e1000e");
	CHECK(!s.profile);
	ns_profile_apply(&s, "dsa");
	CHECK(s.profile != NULL);
	CHECK_U64(s.desc[1]->width, 64);
	CHECK_U64(s.desc[2]->width, 32);
	CHECK_U64(s.desc[5]->width, 16);
	CHECK(s.desc[6] == NULL);
	ns_schema_free(&s);
}

static const char *profile_for(const char *driver, const char *const *names,
			       uint32_t n)
{
	struct ns_schema s = { 0 };
	const char *name;
	uint32_t i;

	CHECK(!ns_schema_reserve(&s, n));
	for (i = 0; i < n; i++)
		strcpy(s.names[i], names[i]);
	ns_profile_apply(&s, driver);
	name = s.profile ? s.profile->name : "none";
	for (i = 0; s.profile && i < n; i++) {
		CHECK(s.desc[i] != NULL);
		CHECK_U64(s.desc[i]->width, 64);
	}
	ns_schema_free(&s);
	return name;
}

static void switch_profiles(void)
{
	static const char *const ocelot[] = {
		"rx_octets", "rx_crc_align_errs", "rx_frames_below_65_octets",
		"drop_green_prio_7", "tx_yellow_prio_0",
	};
	static const char *const sparx5[] = {
		"rx_in_bytes_cnt", "rx_port_policer_drop", "tx_local_drop",
		"rx_port_drop_yellow_p7",
	};

	CHECK(!strcmp(profile_for("dsa", ocelot, 5), "ocelot"));
	CHECK(!strcmp(profile_for("ocelot-switch", ocelot, 5), "ocelot"));
	CHECK(!strcmp(profile_for("e1000e", ocelot, 5), "none"));
	CHECK(!strcmp(profile_for("dsa", ocelot, 3), "none"));
	CHECK(!strcmp(profile_for("sparx5-switch", sparx5, 4), "sparx5"));
	CHECK(!strcmp(profile_for("sparx5-switch", ocelot, 5), "none"));
	CHECK(!strcmp(profile_for("dsa", sparx5, 4), "none"));
}

int main(void)
{
	RUN(normal_increment);
	RUN(zero_traffic);
	RUN(wrap_16_bit);
	RUN(wrap_32_bit);
	RUN(counter_64_bit);
	RUN(ambiguous_and_reset);
	RUN(implausible_increment);
	RUN(read_errors);
	RUN(reset_affects_whole_group);
	RUN(unknown_decrease_is_local);
	RUN(zero_glitch_makes_no_spike);
	RUN(group_reset_forgets);
	RUN(schema_names_are_unique);
	RUN(profile_matching);
	RUN(switch_profiles);
	return TEST_RESULT();
}
