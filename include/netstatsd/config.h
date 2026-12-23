#ifndef NETSTATSD_CONFIG_H
#define NETSTATSD_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NS_DEFAULT_CONFIG "/etc/netstatsd.conf"
#define NS_MAX_PATTERNS 128
#define NS_PATTERN_LEN 32
#define NS_ERR_LEN 320

struct ns_patterns {
	uint32_t count;
	char item[NS_MAX_PATTERNS][NS_PATTERN_LEN];
};

enum ns_iface_class { NS_CLASS_ANY, NS_CLASS_PHYSICAL, NS_CLASS_VIRTUAL };
enum ns_output_mode { NS_OUT_NONE, NS_OUT_STDOUT, NS_OUT_FILE };

struct ns_config {
	/* [collector] */
	uint32_t interval_ms;
	struct ns_patterns interfaces;	/* empty: automatic discovery */
	struct ns_patterns exclude;
	uint8_t iface_class;
	bool include_loopback;
	bool include_mac;
	bool plausibility_check;
	/* [backends] */
	bool rtnetlink;
	bool ethtool;
	bool profiles;
	/* [output] */
	uint8_t output_mode;
	char directory[256];
	uint64_t max_file_size;
	uint32_t max_files;
	uint64_t max_total_size;	/* 0: max_file_size * max_files */
	uint64_t min_free_space;
	uint32_t flush_interval_ms;
	/* [logging] */
	uint8_t log_level;
	uint32_t summary_interval_s;	/* 0: disabled */
};

void ns_config_defaults(struct ns_config *c);
/* Set one value. On failure returns -1 and describes the problem in err. */
int ns_config_set(struct ns_config *c, const char *section, const char *key,
		  const char *value, char err[NS_ERR_LEN]);
/* Returns 0, -ENOENT when the file does not exist, or -1 with err set. */
int ns_config_load(struct ns_config *c, const char *path, char err[NS_ERR_LEN]);
/* Check relations between settings. */
int ns_config_validate(const struct ns_config *c, char err[NS_ERR_LEN]);
uint64_t ns_config_total_budget(const struct ns_config *c);

bool ns_patterns_match(const struct ns_patterns *p, const char *name);
bool ns_pattern_is_literal(const char *pattern);

#endif
