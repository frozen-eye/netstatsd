/* Interface tracking and sampling cycles. */
#ifndef NETSTATSD_COLLECTOR_H
#define NETSTATSD_COLLECTOR_H

#include "netstatsd/config.h"
#include "netstatsd/logging.h"
#include "netstatsd/metrics.h"
#include "netstatsd/source.h"

#define NS_MAX_INTERFACES 1024
#define NS_SETTINGS_REFRESH_NS (30 * NS_SEC)
#define NS_SCHEMA_REFRESH_NS (60 * NS_SEC)

enum ns_validity {
	NS_VALID,
	NS_INVALID_ABSENT,		/* interface does not exist */
	NS_INVALID_BACKEND_ERROR,
	NS_INVALID_NO_BASELINE,		/* first sample after a (re)start */
	NS_INVALID_DISCONTINUITY	/* reset, glitch or implausible change */
};

struct ns_iface {
	struct ns_link link;
	bool literal;		/* configured by exact name: never dropped */
	bool present;
	bool deleted;		/* a removal notification was received */
	bool refresh;		/* re-read settings and statistic names */
	bool seen;		/* scratch flag of the discovery pass */
	bool physical;
	uint32_t last_speed;	/* last known link speed */
	uint64_t t_settings;
	uint64_t t_schema;

	struct ns_group standard;
	struct ns_group extended;
	struct ns_metrics metrics;
	const struct ns_group *metrics_group;	/* may be NULL */

	enum ns_validity validity;
	uint64_t wall_ns;
	uint64_t mono_ns;
	uint64_t collection_ns;

	bool failing[2];
	bool announced[2];	/* the current failure was logged */
	struct ns_ratelimit fail_rl[2];
};

struct ns_clock {
	uint64_t (*mono)(void);
	uint64_t (*wall)(void);
};

struct ns_collector {
	const struct ns_config *cfg;
	const struct ns_link_source *links;
	const struct ns_ext_source *ext;
	struct ns_clock clock;

	struct ns_iface **ifaces;
	uint32_t n_ifaces, cap_ifaces;
	struct ns_link *scan;		/* discovery scratch buffer */
	uint32_t n_scan, cap_scan;
	int scan_err;
	struct ns_schema scratch;	/* schema refresh scratch buffer */
	bool rescan;
	bool synced;			/* discovery has succeeded at least once */

	uint64_t sequence;		/* completed cycles */
	uint64_t samples_ok, samples_failed;
	uint64_t cycle_ns;		/* duration of the last cycle */
	struct ns_ratelimit scan_rl;
	struct ns_ratelimit limit_rl;
};

/* clock may be NULL for the system clocks. */
int ns_collector_init(struct ns_collector *c, const struct ns_config *cfg,
		      const struct ns_link_source *links,
		      const struct ns_ext_source *ext,
		      const struct ns_clock *clock);
void ns_collector_free(struct ns_collector *c);
/* Process notifications and discovery without sampling. */
int ns_collector_sync(struct ns_collector *c);
/* Run one sampling cycle over all monitored interfaces. */
void ns_collector_cycle(struct ns_collector *c);
/* Total number of statistics currently exposed. */
uint64_t ns_collector_counters(const struct ns_collector *c);

/* True for Ethernet ports backed by a device, including DSA user ports. */
bool ns_link_physical(const struct ns_link *l);
const char *ns_validity_name(enum ns_validity v);
const char *ns_backend_status_name(enum ns_backend_status s);

#endif
