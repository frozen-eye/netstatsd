/*
 * Statistics source interfaces. The collector only sees these tables, which
 * keeps it testable with mock sources. All functions return 0 or a negative
 * errno value.
 */
#ifndef NETSTATSD_SOURCE_H
#define NETSTATSD_SOURCE_H

#include "netstatsd/types.h"

enum ns_link_event { NS_LINK_NEW, NS_LINK_DEL };

typedef void (*ns_link_cb)(void *arg, const struct ns_link *link);
typedef void (*ns_event_cb)(void *arg, enum ns_link_event ev, int ifindex,
			    const char *name);

/* Interface discovery, metadata and generic statistics. */
struct ns_link_source {
	const char *name;
	void *ctx;
	int (*list)(void *ctx, ns_link_cb cb, void *arg);
	/*
	 * Deliver pending change notifications without blocking. -ENOBUFS means
	 * notifications were lost; any other error means none are available.
	 */
	int (*events)(void *ctx, ns_event_cb cb, void *arg);
	/*
	 * Read metadata and statistics of one interface. Only fields known to
	 * the source are written to *link. stats has room for
	 * ns_standard_count values, *count returns how many are supported.
	 */
	int (*read)(void *ctx, int ifindex, struct ns_link *link,
		    uint64_t *stats, uint32_t *count);
};

/* Link settings and driver-specific statistics. */
struct ns_ext_source {
	const char *name;
	void *ctx;
	/* Fill speed, duplex and driver of *link; unknown values are cleared. */
	int (*settings)(void *ctx, struct ns_link *link);
	/* Fill schema names. -EOPNOTSUPP when there are no statistics. */
	int (*discover)(void *ctx, const struct ns_link *link,
			struct ns_schema *schema);
	/* Read count values. -ESTALE when the statistic count has changed. */
	int (*read)(void *ctx, const struct ns_link *link, uint64_t *values,
		    uint32_t count);
};

int ns_rtnetlink_open(struct ns_link_source *src);
void ns_rtnetlink_close(struct ns_link_source *src);
int ns_ethtool_open(struct ns_ext_source *src);
void ns_ethtool_close(struct ns_ext_source *src);

#endif
