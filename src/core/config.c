#include "netstatsd/config.h"

#include <ctype.h>
#include <errno.h>
#include <fnmatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "netstatsd/logging.h"

enum value_type { V_U32, V_SIZE, V_BOOL, V_ENUM, V_PATTERNS, V_PATH };

struct option_def {
	const char *section;
	const char *key;
	enum value_type type;
	size_t offset;
	uint64_t min, max;
	const char *const *choices;	/* V_ENUM, NULL-terminated */
};

static const char *const class_names[] = { "any", "physical", "virtual", NULL };
static const char *const mode_names[] = { "none", "stdout", "file", NULL };
static const char *const level_names[] = { "error", "warning", "info", "debug",
					   NULL };

#define OPT(sec, name, type, min, max, choices) \
	{ sec, #name, type, offsetof(struct ns_config, name), min, max, choices }
#define OPT_AS(sec, key, field, type, choices) \
	{ sec, key, type, offsetof(struct ns_config, field), 0, 0, choices }

static const struct option_def options[] = {
	OPT("collector", interval_ms, V_U32, 10, 3600000, NULL),
	OPT("collector", interfaces, V_PATTERNS, 0, 0, NULL),
	OPT("collector", exclude, V_PATTERNS, 0, 0, NULL),
	OPT_AS("collector", "interface_class", iface_class, V_ENUM, class_names),
	OPT("collector", include_loopback, V_BOOL, 0, 0, NULL),
	OPT("collector", include_mac, V_BOOL, 0, 0, NULL),
	OPT("collector", plausibility_check, V_BOOL, 0, 0, NULL),
	OPT("backends", rtnetlink, V_BOOL, 0, 0, NULL),
	OPT("backends", ethtool, V_BOOL, 0, 0, NULL),
	OPT("backends", profiles, V_BOOL, 0, 0, NULL),
	OPT_AS("output", "mode", output_mode, V_ENUM, mode_names),
	OPT("output", directory, V_PATH, 0, 0, NULL),
	OPT("output", max_file_size, V_SIZE, 65536, 1ull << 40, NULL),
	OPT("output", max_files, V_U32, 1, 1000, NULL),
	OPT("output", max_total_size, V_SIZE, 0, 1ull << 50, NULL),
	OPT("output", min_free_space, V_SIZE, 0, 1ull << 50, NULL),
	OPT("output", flush_interval_ms, V_U32, 100, 3600000, NULL),
	OPT_AS("logging", "level", log_level, V_ENUM, level_names),
	OPT("logging", summary_interval_s, V_U32, 0, 604800, NULL),
};
#define N_OPTIONS (sizeof(options) / sizeof(options[0]))

void ns_config_defaults(struct ns_config *c)
{
	memset(c, 0, sizeof(*c));
	c->interval_ms = 1000;
	c->plausibility_check = true;
	c->rtnetlink = true;
	c->ethtool = true;
	c->profiles = true;
	c->output_mode = NS_OUT_NONE;
	strcpy(c->directory, "/var/lib/netstatsd");
	c->max_file_size = 8u << 20;
	c->max_files = 4;
	c->min_free_space = 16u << 20;
	c->flush_interval_ms = 5000;
	c->log_level = NS_LOG_INFO;
}

/* ---- Value parsing ----------------------------------------------------- */

static int parse_u64(const char *s, bool size_suffix, uint64_t *out)
{
	unsigned long long v;
	unsigned int shift = 0;
	char *end;

	if (!isdigit((unsigned char)*s))
		return -1;
	errno = 0;
	v = strtoull(s, &end, 10);
	if (errno)
		return -1;
	if (size_suffix && *end) {
		switch (toupper((unsigned char)*end)) {
		case 'K':
			shift = 10;
			break;
		case 'M':
			shift = 20;
			break;
		case 'G':
			shift = 30;
			break;
		default:
			return -1;
		}
		end++;
	}
	if (*end || v > UINT64_MAX >> shift)
		return -1;
	*out = (uint64_t)v << shift;
	return 0;
}

static int parse_bool(const char *s, bool *out)
{
	if (!strcmp(s, "true") || !strcmp(s, "yes") || !strcmp(s, "on") ||
	    !strcmp(s, "1"))
		*out = true;
	else if (!strcmp(s, "false") || !strcmp(s, "no") || !strcmp(s, "off") ||
		 !strcmp(s, "0"))
		*out = false;
	else
		return -1;
	return 0;
}

static int parse_patterns(const char *s, struct ns_patterns *p,
			  char err[NS_ERR_LEN])
{
	struct ns_patterns tmp = { 0 };

	while (*s) {
		const char *comma = strchr(s, ',');
		const char *end = comma ? comma : s + strlen(s);
		const char *next = comma ? comma + 1 : end;
		size_t len;

		while (s < end && isspace((unsigned char)*s))
			s++;
		while (end > s && isspace((unsigned char)end[-1]))
			end--;
		len = (size_t)(end - s);
		if (!len || (comma && !*next)) {
			snprintf(err, NS_ERR_LEN, "empty entry in interface list");
			return -1;
		}
		if (len >= NS_PATTERN_LEN) {
			snprintf(err, NS_ERR_LEN, "interface name too long: %.*s",
				 NS_PATTERN_LEN, s);
			return -1;
		}
		if (tmp.count == NS_MAX_PATTERNS) {
			snprintf(err, NS_ERR_LEN, "more than %d interface entries",
				 NS_MAX_PATTERNS);
			return -1;
		}
		memcpy(tmp.item[tmp.count], s, len);
		tmp.item[tmp.count][len] = '\0';
		if (ns_pattern_is_literal(tmp.item[tmp.count]) && len > 15) {
			snprintf(err, NS_ERR_LEN,
				 "interface name longer than 15 characters: %s",
				 tmp.item[tmp.count]);
			return -1;
		}
		tmp.count++;
		s = next;
	}
	*p = tmp;
	return 0;
}

static int set_option(struct ns_config *c, const struct option_def *o,
		      const char *value, char err[NS_ERR_LEN])
{
	void *field = (char *)c + o->offset;
	uint64_t v;
	int i;

	switch (o->type) {
	case V_U32:
	case V_SIZE:
		if (parse_u64(value, o->type == V_SIZE, &v) || v < o->min ||
		    v > o->max) {
			snprintf(err, NS_ERR_LEN,
				 "invalid value \"%.64s\" for %s: expected %s from %llu to %llu",
				 value, o->key,
				 o->type == V_SIZE ?
					 "a size (optional suffix K, M or G)" :
					 "a number",
				 (unsigned long long)o->min,
				 (unsigned long long)o->max);
			return -1;
		}
		if (o->type == V_U32)
			*(uint32_t *)field = (uint32_t)v;
		else
			*(uint64_t *)field = v;
		return 0;
	case V_BOOL:
		if (parse_bool(value, field)) {
			snprintf(err, NS_ERR_LEN,
				 "invalid value \"%.64s\" for %s: expected true or false",
				 value, o->key);
			return -1;
		}
		return 0;
	case V_ENUM:
		for (i = 0; o->choices[i]; i++)
			if (!strcmp(value, o->choices[i])) {
				*(uint8_t *)field = (uint8_t)i;
				return 0;
			}
		snprintf(err, NS_ERR_LEN,
			 "invalid value \"%.64s\" for %s: expected %s, %s, %s%s%s",
			 value, o->key, o->choices[0], o->choices[1],
			 o->choices[2], o->choices[3] ? ", " : "",
			 o->choices[3] ? o->choices[3] : "");
		return -1;
	case V_PATTERNS:
		return parse_patterns(value, field, err);
	case V_PATH:
		if (value[0] != '/' || strlen(value) >= sizeof(c->directory)) {
			snprintf(err, NS_ERR_LEN,
				 "invalid value for %s: expected an absolute path shorter than %zu characters",
				 o->key, sizeof(c->directory));
			return -1;
		}
		strcpy(field, value);
		return 0;
	}
	return -1;
}

static int find_option(const char *section, const char *key)
{
	size_t i;

	for (i = 0; i < N_OPTIONS; i++)
		if (!strcmp(options[i].section, section) &&
		    !strcmp(options[i].key, key))
			return (int)i;
	return -1;
}

int ns_config_set(struct ns_config *c, const char *section, const char *key,
		  const char *value, char err[NS_ERR_LEN])
{
	int i = find_option(section, key);

	if (i < 0) {
		snprintf(err, NS_ERR_LEN, "unknown setting \"%.64s\" in section [%.32s]",
			 key, section);
		return -1;
	}
	return set_option(c, &options[i], value, err);
}

/* ---- File parsing ------------------------------------------------------ */

static char *trim(char *s)
{
	char *end;

	while (isspace((unsigned char)*s))
		s++;
	end = s + strlen(s);
	while (end > s && isspace((unsigned char)end[-1]))
		*--end = '\0';
	return s;
}

static bool known_section(const char *name)
{
	size_t i;

	for (i = 0; i < N_OPTIONS; i++)
		if (!strcmp(options[i].section, name))
			return true;
	return false;
}

static int parse_line(struct ns_config *c, char *line, char section[32],
		      bool seen[N_OPTIONS], char msg[NS_ERR_LEN])
{
	char *s = trim(line), *eq, *key;
	size_t len = strlen(s);
	int i;

	if (!len || *s == '#' || *s == ';')
		return 0;
	if (*s == '[') {
		if (s[len - 1] != ']' || len - 2 >= 32) {
			snprintf(msg, NS_ERR_LEN, "malformed section header");
			return -1;
		}
		s[len - 1] = '\0';
		s = trim(s + 1);
		if (!known_section(s)) {
			snprintf(msg, NS_ERR_LEN, "unknown section [%.32s]", s);
			return -1;
		}
		strcpy(section, s);
		return 0;
	}
	eq = strchr(s, '=');
	if (!eq) {
		snprintf(msg, NS_ERR_LEN, "expected \"key = value\"");
		return -1;
	}
	*eq = '\0';
	key = trim(s);
	if (!section[0]) {
		snprintf(msg, NS_ERR_LEN, "setting \"%.64s\" outside of a section",
			 key);
		return -1;
	}
	i = find_option(section, key);
	if (i >= 0 && seen[i]) {
		snprintf(msg, NS_ERR_LEN, "duplicate setting \"%s\"", key);
		return -1;
	}
	if (i >= 0)
		seen[i] = true;
	return ns_config_set(c, section, key, trim(eq + 1), msg);
}

int ns_config_load(struct ns_config *c, const char *path, char err[NS_ERR_LEN])
{
	char line[8192], msg[NS_ERR_LEN], section[32] = "";
	bool seen[N_OPTIONS] = { false };
	unsigned int number = 0;
	int ret = 0;
	FILE *f = fopen(path, "re");

	if (!f) {
		ret = errno == ENOENT ? -ENOENT : -1;
		snprintf(err, NS_ERR_LEN, "%.200s: %s", path, strerror(errno));
		return ret;
	}
	while (fgets(line, sizeof(line), f)) {
		number++;
		if (!strchr(line, '\n') && !feof(f)) {
			snprintf(msg, sizeof(msg), "line too long");
			ret = -1;
		} else {
			ret = parse_line(c, line, section, seen, msg);
		}
		if (ret) {
			snprintf(err, NS_ERR_LEN, "%.100s:%u: %.200s", path, number,
				 msg);
			break;
		}
	}
	if (!ret && ferror(f)) {
		snprintf(err, NS_ERR_LEN, "%.200s: read error", path);
		ret = -1;
	}
	fclose(f);
	return ret;
}

uint64_t ns_config_total_budget(const struct ns_config *c)
{
	return c->max_total_size ? c->max_total_size :
				   c->max_file_size * c->max_files;
}

int ns_config_validate(const struct ns_config *c, char err[NS_ERR_LEN])
{
	if (!c->rtnetlink && !c->ethtool) {
		snprintf(err, NS_ERR_LEN,
			 "at least one of the rtnetlink and ethtool backends must be enabled");
		return -1;
	}
	if (ns_config_total_budget(c) < c->max_file_size) {
		snprintf(err, NS_ERR_LEN,
			 "max_total_size must not be smaller than max_file_size");
		return -1;
	}
	return 0;
}

/* ---- Interface patterns ------------------------------------------------ */

bool ns_pattern_is_literal(const char *pattern)
{
	return !strpbrk(pattern, "*?[\\");
}

bool ns_patterns_match(const struct ns_patterns *p, const char *name)
{
	uint32_t i;

	for (i = 0; i < p->count; i++)
		if (!fnmatch(p->item[i], name, 0))
			return true;
	return false;
}
