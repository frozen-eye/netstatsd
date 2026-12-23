/* Counter mappings. Hardware-specific knowledge lives in src/profiles only. */
#ifndef NETSTATSD_PROFILE_H
#define NETSTATSD_PROFILE_H

#include "netstatsd/types.h"

struct ns_profile {
	const char *name;
	bool (*match)(const char *driver, const struct ns_schema *schema);
	const struct ns_counter_desc *desc;
	size_t n_desc;
};

/* Mapping of struct rtnl_link_stats64, in structure order. */
extern const struct ns_counter_desc ns_standard_desc[];
extern const uint32_t ns_standard_count;

/* Attach the first matching profile, if any, to an extended schema. */
void ns_profile_apply(struct ns_schema *schema, const char *driver);
bool ns_schema_has(const struct ns_schema *schema, const char *name);

const char *ns_unit_name(uint8_t unit);
const char *ns_direction_name(uint8_t direction);

#endif
