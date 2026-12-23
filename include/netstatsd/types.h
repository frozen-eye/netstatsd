/* Shared data model: links, statistic schemas and counter groups. */
#ifndef NETSTATSD_TYPES_H
#define NETSTATSD_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NS_IFNAME_LEN 16
/* 32-byte kernel string plus room for a "#<index>" de-duplication suffix. */
#define NS_STAT_NAME_LEN 48
#define NS_MSEC 1000000ull
#define NS_SEC 1000000000ull

/* ---- Interface metadata ------------------------------------------------ */

enum ns_duplex { NS_DUPLEX_UNKNOWN, NS_DUPLEX_HALF, NS_DUPLEX_FULL };

struct ns_link {
	int ifindex;
	char name[NS_IFNAME_LEN];
	uint16_t type;		/* ARPHRD_* */
	uint32_t flags;		/* IFF_* */
	uint8_t operstate;	/* IF_OPER_* */
	int8_t carrier;		/* 1, 0 or -1 when unknown */
	uint32_t mtu;
	uint8_t mac[32];
	uint8_t mac_len;
	char kind[16];		/* rtnetlink link kind, "" when absent */
	char parent_bus[16];	/* parent device bus, "" when unknown */
	bool has_parent;	/* backed by a parent (hardware) device */

	/* Link settings, not provided by rtnetlink. */
	uint32_t speed_mbps;	/* 0 when unknown */
	uint8_t duplex;		/* enum ns_duplex */
	char driver[32];	/* "" when unknown */
};

/* ---- Counter descriptions ---------------------------------------------- */

enum ns_unit { NS_UNIT_UNKNOWN, NS_UNIT_OCTETS, NS_UNIT_FRAMES, NS_UNIT_EVENTS };
enum ns_direction { NS_DIR_UNKNOWN, NS_DIR_RX, NS_DIR_TX, NS_DIR_BOTH };
enum ns_accum { NS_ACCUM_UNKNOWN, NS_ACCUM_MONOTONIC };

/*
 * Normalized inputs of the metrics engine. Counters of one group that share
 * an input are summed, so they must be mutually exclusive by definition.
 */
enum ns_norm {
	NS_N_NONE,
	NS_N_RX_OCTETS,
	NS_N_TX_OCTETS,
	NS_N_RX_FRAMES,
	NS_N_TX_FRAMES,
	NS_N_RX_UCAST,
	NS_N_RX_BCAST,
	NS_N_RX_MCAST,
	NS_N_TX_UCAST,
	NS_N_TX_BCAST,
	NS_N_TX_MCAST,
	/* Multicast whose counting point differs from RX_FRAMES: no ratio. */
	NS_N_RX_MCAST_DEVICE,
	NS_N_RX_ERRORS,
	NS_N_TX_ERRORS,
	NS_N_RX_DISCARDS,
	NS_N_TX_DISCARDS,
	NS_N_HIST_64,
	NS_N_HIST_65_127,
	NS_N_HIST_128_255,
	NS_N_HIST_256_511,
	NS_N_HIST_512_1023,
	NS_N_HIST_1024_MAX,
	NS_N_COUNT
};

struct ns_counter_desc {
	const char *raw;	/* statistic name as reported by the source */
	uint8_t norm;		/* enum ns_norm */
	uint8_t width;		/* verified counter width in bits, 0 = unverified */
	uint8_t unit;
	uint8_t direction;
	uint8_t accum;
	const char *semantics;
};

struct ns_profile;

/* The set of statistics one backend exposes for one interface. */
struct ns_schema {
	uint32_t count;
	uint32_t cap;
	char (*names)[NS_STAT_NAME_LEN];
	const struct ns_counter_desc **desc;	/* entries may be NULL */
	const struct ns_profile *profile;	/* may be NULL */
};

int ns_schema_reserve(struct ns_schema *s, uint32_t count);
void ns_schema_free(struct ns_schema *s);
bool ns_schema_same_names(const struct ns_schema *a, const struct ns_schema *b);
/* Rename empty and duplicate names so that names are usable as unique keys. */
int ns_schema_uniquify(struct ns_schema *s);

/* ---- Counter groups ---------------------------------------------------- */

enum ns_backend_status {
	NS_BACKEND_DISABLED,
	NS_BACKEND_UNSUPPORTED,
	NS_BACKEND_ERROR,
	NS_BACKEND_OK
};

enum ns_delta_state {
	NS_DELTA_NO_BASELINE,	/* nothing to compare with */
	NS_DELTA_OK,
	NS_DELTA_WRAP,		/* valid, one wraparound was resolved */
	NS_DELTA_MAY_ALIAS,	/* lower bound: could have wrapped unseen */
	NS_DELTA_AMBIGUOUS,	/* invalid: decrease that cannot be classified */
	NS_DELTA_RESET,		/* invalid: counter or its whole group was reset */
	NS_DELTA_IMPLAUSIBLE,	/* invalid: faster than the link permits */
	NS_DELTA_READ_ERROR	/* invalid: value is an error marker */
};

/* Per-interface state of one backend. All arrays hold `cap` entries. */
struct ns_group {
	enum ns_backend_status status;
	int err;			/* negative errno for NS_BACKEND_ERROR */
	struct ns_schema schema;
	uint32_t cap;
	uint64_t *cur;
	uint64_t *prev;
	uint64_t *delta;
	uint64_t *zero_ref;		/* value seen before a drop to zero */
	uint8_t *state;			/* enum ns_delta_state */
	bool *base_ok;

	bool has_prev;
	bool has_delta;			/* deltas of this cycle were computed */
	bool discontinuity;
	uint64_t t_cur;			/* monotonic ns, start of the read */
	uint64_t t_prev;
	uint64_t elapsed_ns;
	uint64_t duration_ns;

	/* Timing totals over the process lifetime. */
	uint64_t n_ok, n_fail;
	uint64_t dur_sum, dur_min, dur_max;
};

#endif
