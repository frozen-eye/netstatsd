/* JSON Lines serialization. The format is specified in docs/dataset-format.md. */
#include "netstatsd/output.h"

#include <errno.h>
#include <linux/if.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "netstatsd/counters.h"
#include "netstatsd/profile.h"
#include "netstatsd/timeutil.h"

#define SCHEMA_VERSION 1

/* ---- Buffer primitives ------------------------------------------------- */

static bool grow(struct ns_buf *b, size_t extra)
{
	size_t cap = b->cap ? b->cap : 4096;
	char *p;

	if (b->failed)
		return false;
	if (b->len + extra <= b->cap)
		return true;
	while (cap < b->len + extra)
		cap *= 2;
	p = realloc(b->data, cap);
	if (!p) {
		b->failed = true;
		return false;
	}
	b->data = p;
	b->cap = cap;
	return true;
}

static void put(struct ns_buf *b, const char *s, size_t len)
{
	if (grow(b, len)) {
		memcpy(b->data + b->len, s, len);
		b->len += len;
	}
}

void ns_buf_free(struct ns_buf *b)
{
	free(b->data);
	memset(b, 0, sizeof(*b));
}

void ns_buf_puts(struct ns_buf *b, const char *s)
{
	put(b, s, strlen(s));
}

void ns_buf_u64(struct ns_buf *b, uint64_t v)
{
	char tmp[20];
	size_t i = sizeof(tmp);

	do {
		tmp[--i] = (char)('0' + v % 10);
		v /= 10;
	} while (v);
	put(b, tmp + i, sizeof(tmp) - i);
}

void ns_buf_double(struct ns_buf *b, double v, int decimals)
{
	char tmp[352];
	int n;

	if (!isfinite(v)) {
		ns_buf_puts(b, "null");
		return;
	}
	/* The process never calls setlocale(), so the separator is a dot. */
	n = snprintf(tmp, sizeof(tmp), "%.*f", decimals, v);
	if (n < 0 || (size_t)n >= sizeof(tmp)) {
		ns_buf_puts(b, "null");
		return;
	}
	if (strchr(tmp, '.')) {
		while (tmp[n - 1] == '0')
			n--;
		if (tmp[n - 1] == '.')
			n--;
	}
	put(b, tmp, (size_t)n);
}

/* Length of the valid UTF-8 sequence at s, 0 when there is none. */
static size_t utf8_len(const unsigned char *s)
{
	size_t n, i;

	if (s[0] < 0x80)
		return 1;
	if (s[0] >= 0xc2 && s[0] <= 0xdf)
		n = 2;
	else if (s[0] >= 0xe0 && s[0] <= 0xef)
		n = 3;
	else if (s[0] >= 0xf0 && s[0] <= 0xf4)
		n = 4;
	else
		return 0;
	for (i = 1; i < n; i++)
		if ((s[i] & 0xc0) != 0x80)
			return 0;
	/* Overlong forms, surrogates and values beyond U+10FFFF. */
	if ((s[0] == 0xe0 && s[1] < 0xa0) || (s[0] == 0xed && s[1] > 0x9f) ||
	    (s[0] == 0xf0 && s[1] < 0x90) || (s[0] == 0xf4 && s[1] > 0x8f))
		return 0;
	return n;
}

void ns_buf_json_string(struct ns_buf *b, const char *str)
{
	const unsigned char *s = (const unsigned char *)str;
	const unsigned char *run = s;

	ns_buf_puts(b, "\"");
	while (*s) {
		size_t n = utf8_len(s);
		char esc[8];

		if (n && *s >= 0x20 && *s != '"' && *s != '\\' && *s != 0x7f) {
			s += n;
			continue;
		}
		put(b, (const char *)run, (size_t)(s - run));
		if (*s == '"' || *s == '\\')
			snprintf(esc, sizeof(esc), "\\%c", *s);
		else
			snprintf(esc, sizeof(esc), "\\u%04x", *s);
		ns_buf_puts(b, esc);
		run = ++s;
	}
	put(b, (const char *)run, (size_t)(s - run));
	ns_buf_puts(b, "\"");
}

/* ---- Object helpers ---------------------------------------------------- */

/* A comma is needed unless an object or array has just been opened. */
static void sep(struct ns_buf *b)
{
	if (b->len && b->data[b->len - 1] != '{' && b->data[b->len - 1] != '[')
		put(b, ",", 1);
}

/* For literal keys that need no escaping. */
static void key(struct ns_buf *b, const char *name)
{
	sep(b);
	put(b, "\"", 1);
	ns_buf_puts(b, name);
	put(b, "\":", 2);
}

static void name_key(struct ns_buf *b, const char *name)
{
	sep(b);
	ns_buf_json_string(b, name);
	put(b, ":", 1);
}

static void kv_u64(struct ns_buf *b, const char *k, uint64_t v)
{
	key(b, k);
	ns_buf_u64(b, v);
}

static void kv_str(struct ns_buf *b, const char *k, const char *v)
{
	key(b, k);
	if (v && *v)
		ns_buf_json_string(b, v);
	else
		ns_buf_puts(b, "null");
}

static void kv_bool(struct ns_buf *b, const char *k, bool v)
{
	key(b, k);
	ns_buf_puts(b, v ? "true" : "false");
}

static void kv_ms(struct ns_buf *b, const char *k, uint64_t ns)
{
	key(b, k);
	ns_buf_double(b, (double)ns / 1e6, 3);
}

/* ---- Record ------------------------------------------------------------ */

static const char *operstate_name(uint8_t s)
{
	/* IF_OPER_*, RFC 2863 */
	static const char *const n[] = { "unknown", "notpresent", "down",
					 "lowerlayerdown", "testing", "dormant",
					 "up" };

	return s < sizeof(n) / sizeof(n[0]) ? n[s] : "unknown";
}

static void format_interface(struct ns_buf *b, const struct ns_iface *ifc,
			     bool include_mac)
{
	const struct ns_link *l = &ifc->link;
	int i;

	key(b, "interface");
	ns_buf_puts(b, "{");
	kv_str(b, "name", l->name);
	if (!ifc->present) {
		ns_buf_puts(b, "}");
		return;
	}
	kv_u64(b, "ifindex", (uint64_t)l->ifindex);
	kv_u64(b, "type", l->type);
	kv_str(b, "kind", l->kind);
	kv_str(b, "driver", l->driver);
	kv_bool(b, "physical", ifc->physical);
	kv_bool(b, "admin_up", l->flags & IFF_UP);
	kv_str(b, "operstate", operstate_name(l->operstate));
	key(b, "carrier");
	ns_buf_puts(b, l->carrier < 0 ? "null" : l->carrier ? "true" : "false");
	key(b, "speed_mbps");
	if (l->speed_mbps)
		ns_buf_u64(b, l->speed_mbps);
	else
		ns_buf_puts(b, "null");
	kv_str(b, "duplex",
	       l->duplex == NS_DUPLEX_FULL ? "full" :
	       l->duplex == NS_DUPLEX_HALF ? "half" : NULL);
	kv_u64(b, "mtu", l->mtu);
	if (include_mac && l->mac_len) {
		char mac[3 * sizeof(l->mac) + 1];

		for (i = 0; i < l->mac_len; i++)
			snprintf(mac + 3 * i, 4, "%02x:", l->mac[i]);
		mac[3 * l->mac_len - 1] = '\0';
		kv_str(b, "mac", mac);
	}
	ns_buf_puts(b, "}");
}

static void format_backend(struct ns_buf *b, const char *name,
			   const struct ns_group *g)
{
	key(b, name);
	ns_buf_puts(b, "{");
	kv_str(b, "status", ns_backend_status_name(g->status));
	if (g->status == NS_BACKEND_OK) {
		kv_ms(b, "read_ms", g->duration_ns);
		key(b, "interval_ms");
		if (g->has_delta)
			ns_buf_double(b, (double)g->elapsed_ns / 1e6, 3);
		else
			ns_buf_puts(b, "null");
	}
	ns_buf_puts(b, "}");
}

static void format_counters(struct ns_buf *b, const char *name,
			    const struct ns_group *g)
{
	uint32_t i;

	key(b, name);
	if (g->status != NS_BACKEND_OK) {
		ns_buf_puts(b, "null");
		return;
	}
	ns_buf_puts(b, "{");
	for (i = 0; i < g->schema.count; i++) {
		name_key(b, g->schema.names[i]);
		ns_buf_u64(b, g->cur[i]);
	}
	ns_buf_puts(b, "}");
}

static void format_deltas(struct ns_buf *b, const char *name,
			  const struct ns_group *g)
{
	uint32_t i;

	key(b, name);
	if (g->status != NS_BACKEND_OK || !g->has_delta) {
		ns_buf_puts(b, "null");
		return;
	}
	ns_buf_puts(b, "{");
	for (i = 0; i < g->schema.count; i++) {
		name_key(b, g->schema.names[i]);
		if (ns_delta_valid(g->state[i]))
			ns_buf_u64(b, g->delta[i]);
		else
			ns_buf_puts(b, "null");
	}
	ns_buf_puts(b, "}");
}

/* Only deviations from "ok" are listed. */
static void format_flags(struct ns_buf *b, const char *name,
			 const struct ns_group *g)
{
	uint32_t i;

	key(b, name);
	ns_buf_puts(b, "{");
	for (i = 0; g->status == NS_BACKEND_OK && i < g->schema.count; i++) {
		if (g->state[i] == NS_DELTA_OK ||
		    (g->state[i] == NS_DELTA_NO_BASELINE && !g->has_delta))
			continue;
		name_key(b, g->schema.names[i]);
		ns_buf_json_string(b, ns_delta_state_name(g->state[i]));
	}
	ns_buf_puts(b, "}");
}

static void format_metrics(struct ns_buf *b, const struct ns_iface *ifc)
{
	const struct ns_group *g = ifc->present ? ifc->metrics_group : NULL;
	bool extended = g == &ifc->extended;
	const struct ns_profile *profile = extended ? g->schema.profile : NULL;
	const char *scope = "interface";
	int i;

	/*
	 * Generic counters of a hardware switch port may cover nothing but the
	 * traffic exchanged with the host CPU.
	 */
	if (extended)
		scope = "port";
	else if (!strcmp(ifc->link.kind, "dsa"))
		scope = "host_path";
	kv_str(b, "metrics_source", !g ? NULL : extended ? "extended" : "standard");
	kv_str(b, "metrics_profile", profile ? profile->name : NULL);
	kv_str(b, "metrics_scope", g ? scope : NULL);

	key(b, "metrics");
	ns_buf_puts(b, "{");
	for (i = 0; i < NS_M_COUNT; i++) {
		key(b, ns_metric_name((enum ns_metric)i));
		if (ifc->metrics.valid[i])
			ns_buf_double(b, ifc->metrics.value[i], 6);
		else
			ns_buf_puts(b, "null");
	}
	ns_buf_puts(b, "}");
}

static void format_error(struct ns_buf *b, const char *backend,
			 const struct ns_group *g)
{
	if (g->status != NS_BACKEND_ERROR)
		return;
	sep(b);
	ns_buf_puts(b, "{");
	kv_str(b, "backend", backend);
	kv_u64(b, "errno", (uint64_t)-g->err);
	kv_str(b, "message", strerror(-g->err));
	ns_buf_puts(b, "}");
}

void ns_jsonl_format(struct ns_buf *b, const struct ns_record_meta *meta,
		     const struct ns_iface *ifc)
{
	const struct ns_group *s = &ifc->standard, *e = &ifc->extended;
	const struct ns_group *ref = ifc->metrics_group;
	char ts[NS_TIMESTAMP_LEN];

	/* interval_ms relates to the counters the metrics are derived from. */
	if (!ref || !ref->has_delta)
		ref = s->has_delta ? s : e;

	ns_format_utc(ifc->wall_ns, ts);
	ns_buf_puts(b, "{");
	kv_u64(b, "schema_version", SCHEMA_VERSION);
	kv_str(b, "boot_id", meta->boot_id);
	kv_str(b, "session_id", meta->session_id);
	kv_u64(b, "sequence", meta->sequence);
	kv_str(b, "timestamp", ts);
	kv_u64(b, "monotonic_ns", ifc->mono_ns);
	format_interface(b, ifc, meta->include_mac);
	key(b, "interval_ms");
	if (ref->has_delta)
		ns_buf_double(b, (double)ref->elapsed_ns / 1e6, 3);
	else
		ns_buf_puts(b, "null");
	kv_ms(b, "collection_ms", ifc->collection_ns);
	kv_u64(b, "skipped_deadlines", meta->skipped);

	key(b, "backends");
	ns_buf_puts(b, "{");
	format_backend(b, "standard", s);
	format_backend(b, "extended", e);
	ns_buf_puts(b, "}");
	key(b, "counters");
	ns_buf_puts(b, "{");
	format_counters(b, "standard", s);
	format_counters(b, "extended", e);
	ns_buf_puts(b, "}");
	key(b, "deltas");
	ns_buf_puts(b, "{");
	format_deltas(b, "standard", s);
	format_deltas(b, "extended", e);
	ns_buf_puts(b, "}");
	key(b, "delta_flags");
	ns_buf_puts(b, "{");
	format_flags(b, "standard", s);
	format_flags(b, "extended", e);
	ns_buf_puts(b, "}");
	format_metrics(b, ifc);

	kv_bool(b, "valid", ifc->validity == NS_VALID);
	kv_str(b, "validity", ns_validity_name(ifc->validity));
	key(b, "errors");
	ns_buf_puts(b, "[");
	format_error(b, "standard", s);
	format_error(b, "extended", e);
	ns_buf_puts(b, "]}\n");
}

/* ---- Output backend ---------------------------------------------------- */

struct jsonl {
	struct ns_buf buf;
	struct ns_sink sink;
};

static int jsonl_write(void *ctx, const struct ns_record_meta *meta,
		       const struct ns_iface *ifc, uint64_t now_ns)
{
	struct jsonl *j = ctx;

	j->buf.len = 0;
	j->buf.failed = false;
	ns_jsonl_format(&j->buf, meta, ifc);
	if (j->buf.failed)
		return 0;	/* out of memory: lose the record, not the daemon */
	return j->sink.write(j->sink.ctx, j->buf.data, j->buf.len, now_ns);
}

static uint64_t jsonl_tick(void *ctx, uint64_t now_ns)
{
	struct jsonl *j = ctx;

	return j->sink.tick(j->sink.ctx, now_ns);
}

static void jsonl_close(void *ctx, uint64_t now_ns)
{
	struct jsonl *j = ctx;

	j->sink.close(j->sink.ctx, now_ns);
	ns_buf_free(&j->buf);
	free(j);
}

int ns_jsonl_open(struct ns_output *out, const struct ns_sink *sink)
{
	struct jsonl *j = calloc(1, sizeof(*j));

	if (!j)
		return -ENOMEM;
	j->sink = *sink;
	*out = (struct ns_output){ j, jsonl_write, jsonl_tick, jsonl_close };
	return 0;
}
