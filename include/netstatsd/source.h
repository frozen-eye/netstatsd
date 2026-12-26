/*
 * Statistics sources, mocked in the tests.
 * All functions return 0 or a negative errno.
 */
#ifndef NETSTATSD_SOURCE_H
#define NETSTATSD_SOURCE_H

#include "netstatsd/types.h"

enum ns_link_event { NS_LINK_NEW, NS_LINK_DEL };

typedef void (*ns_link_cb)(void *arg, const struct ns_link *link);
typedef void (*ns_event_cb)(void *arg, enum ns_link_event ev, int ifindex,
			    const char *name);

struct ns_link_source {
	const char *name;
	void *ctx;
	int (*list)(void *ctx, ns_link_cb cb, void *arg);
	/* Non-blocking. -ENOBUFS: notifications were lost. */
	int (*events)(void *ctx, ns_event_cb cb, void *arg);
	/* stats has room for ns_standard_count values, *count is set. */
	int (*read)(void *ctx, int ifindex, struct ns_link *link,
		    uint64_t *stats, uint32_t *count);
};

struct ns_ext_source {
	const char *name;
	void *ctx;
	/* Sets speed, duplex and driver. */
	int (*settings)(void *ctx, struct ns_link *link);
	/* -EOPNOTSUPP: no statistics. */
	int (*discover)(void *ctx, const struct ns_link *link,
			struct ns_schema *schema);
	/* -ESTALE: the number of statistics changed. */
	int (*read)(void *ctx, const struct ns_link *link, uint64_t *values,
		    uint32_t count);
};

int ns_rtnetlink_open(struct ns_link_source *src);
void ns_rtnetlink_close(struct ns_link_source *src);
int ns_ethtool_open(struct ns_ext_source *src);
void ns_ethtool_close(struct ns_ext_source *src);

#endif
