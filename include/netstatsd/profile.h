#ifndef NETSTATSD_PROFILE_H
#define NETSTATSD_PROFILE_H

#include "netstatsd/types.h"

struct ns_profile {
	const char *name;
	bool (*match)(const char *driver, const struct ns_schema *schema);
	const struct ns_counter_desc *desc;
	size_t n_desc;
	/*
	 * The driver feeds the standard counters from port hardware, and the
	 * extended ones do not suffice for metrics: derive them from the former.
	 */
	bool standard_metrics;
};

/* struct rtnl_link_stats64, in member order */
extern const struct ns_counter_desc ns_standard_desc[];
extern const uint32_t ns_standard_count;

void ns_profile_apply(struct ns_schema *schema, const char *driver);
bool ns_schema_has(const struct ns_schema *schema, const char *name);

const char *ns_unit_name(uint8_t unit);
const char *ns_direction_name(uint8_t direction);

#endif
