#include "netstatsd/profile.h"

#include <string.h>

#include "../profiles/profiles.h"

static const struct ns_profile *const profiles[] = {
	&ns_profile_mv88e6xxx,
	&ns_profile_ocelot,
	&ns_profile_sparx5,
};

bool ns_schema_has(const struct ns_schema *schema, const char *name)
{
	uint32_t i;

	for (i = 0; i < schema->count; i++)
		if (!strcmp(schema->names[i], name))
			return true;
	return false;
}

void ns_profile_apply(struct ns_schema *schema, const char *driver)
{
	const struct ns_profile *p = NULL;
	uint32_t i;
	size_t j;

	for (j = 0; j < sizeof(profiles) / sizeof(profiles[0]); j++)
		if (profiles[j]->match(driver, schema)) {
			p = profiles[j];
			break;
		}
	schema->profile = p;
	if (!p)
		return;
	for (i = 0; i < schema->count; i++)
		for (j = 0; j < p->n_desc; j++)
			if (!strcmp(schema->names[i], p->desc[j].raw)) {
				schema->desc[i] = &p->desc[j];
				break;
			}
}

const char *ns_unit_name(uint8_t unit)
{
	static const char *const n[] = { "unknown", "octets", "frames", "events" };

	return unit < 4 ? n[unit] : "unknown";
}

const char *ns_direction_name(uint8_t direction)
{
	static const char *const n[] = { "unknown", "rx", "tx", "both" };

	return direction < 4 ? n[direction] : "unknown";
}
