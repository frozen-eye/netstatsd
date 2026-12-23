#include "netstatsd/types.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int ns_schema_reserve(struct ns_schema *s, uint32_t count)
{
	if (count > s->cap) {
		void *names = calloc(count, sizeof(*s->names));
		void *desc = calloc(count, sizeof(*s->desc));

		if (!names || !desc) {
			free(names);
			free(desc);
			return -ENOMEM;
		}
		free(s->names);
		free(s->desc);
		s->names = names;
		s->desc = desc;
		s->cap = count;
	}
	if (count) {
		memset(s->names, 0, count * sizeof(*s->names));
		memset(s->desc, 0, count * sizeof(*s->desc));
	}
	s->count = count;
	s->profile = NULL;
	return 0;
}

void ns_schema_free(struct ns_schema *s)
{
	free(s->names);
	free(s->desc);
	memset(s, 0, sizeof(*s));
}

bool ns_schema_same_names(const struct ns_schema *a, const struct ns_schema *b)
{
	return a->count == b->count &&
	       (!a->count ||
		!memcmp(a->names, b->names, a->count * sizeof(*a->names)));
}

static int cmp_name_ptr(const void *a, const void *b)
{
	const char *x = *(char *const *)a;
	const char *y = *(char *const *)b;
	int r = strcmp(x, y);

	/* Same name: keep the reporting order. */
	return r ? r : (x > y) - (x < y);
}

static void add_index_suffix(struct ns_schema *s, char *name)
{
	size_t index = (size_t)(name - s->names[0]) / NS_STAT_NAME_LEN;
	size_t len = strlen(name);

	/* Source names have at most 32 bytes, so the suffix always fits. */
	snprintf(name + len, NS_STAT_NAME_LEN - len, "#%zu", index);
}

int ns_schema_uniquify(struct ns_schema *s)
{
	char **sorted;
	uint32_t i;

	if (!s->count)
		return 0;
	sorted = malloc(s->count * sizeof(*sorted));
	if (!sorted)
		return -ENOMEM;
	for (i = 0; i < s->count; i++) {
		if (!s->names[i][0])
			memcpy(s->names[i], "unnamed", sizeof("unnamed"));
		sorted[i] = s->names[i];
	}
	qsort(sorted, s->count, sizeof(*sorted), cmp_name_ptr);
	/* Backwards, so that each name is compared before it is renamed. */
	for (i = s->count - 1; i > 0; i--)
		if (!strcmp(sorted[i], sorted[i - 1]))
			add_index_suffix(s, sorted[i]);
	free(sorted);
	return 0;
}
