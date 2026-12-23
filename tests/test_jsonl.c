#include "check.h"

#include <errno.h>
#include <stdlib.h>

#include "netstatsd/counters.h"
#include "netstatsd/output.h"
#include "netstatsd/timeutil.h"

static struct ns_buf b;

static const char *text(void)
{
	static char out[65536];

	snprintf(out, sizeof(out), "%.*s", (int)b.len, b.data ? b.data : "");
	b.len = 0;
	return out;
}

/* ---- A strict little JSON validator ------------------------------------ */

static const char *value(const char *s);

static const char *string(const char *s)
{
	if (*s++ != '"')
		return NULL;
	while (*s != '"') {
		if ((unsigned char)*s < 0x20)
			return NULL;
		if (*s == '\\') {
			s++;
			if (*s == 'u') {
				if (strspn(s + 1, "0123456789abcdef") < 4)
					return NULL;
				s += 4;
			} else if (*s != '"' && *s != '\\') {
				return NULL;
			}
		}
		s++;
	}
	return s + 1;
}

static const char *container(const char *s, char close, bool keys)
{
	s++;
	if (*s == close)
		return s + 1;
	for (;;) {
		if (keys) {
			s = string(s);
			if (!s || *s++ != ':')
				return NULL;
		}
		s = value(s);
		if (!s)
			return NULL;
		if (*s == close)
			return s + 1;
		if (*s++ != ',')
			return NULL;
	}
}

static const char *value(const char *s)
{
	size_t n;

	if (*s == '{')
		return container(s, '}', true);
	if (*s == '[')
		return container(s, ']', false);
	if (*s == '"')
		return string(s);
	if (!strncmp(s, "true", 4) || !strncmp(s, "null", 4))
		return s + 4;
	if (!strncmp(s, "false", 5))
		return s + 5;
	n = strspn(s, "-0123456789.");
	return n ? s + n : NULL;
}

static bool valid_line(const char *s)
{
	s = value(s);
	return s && !strcmp(s, "\n");
}

/* ---- Tests ------------------------------------------------------------- */

static void integers(void)
{
	ns_buf_u64(&b, 0);
	CHECK_STR(text(), "0");
	ns_buf_u64(&b, 9007199254740993ull);	/* 2^53 + 1 */
	CHECK_STR(text(), "9007199254740993");
	ns_buf_u64(&b, UINT64_MAX);
	CHECK_STR(text(), "18446744073709551615");
}

static void doubles(void)
{
	ns_buf_double(&b, 1998002.0, 6);
	CHECK_STR(text(), "1998002");
	ns_buf_double(&b, 1.5, 6);
	CHECK_STR(text(), "1.5");
	ns_buf_double(&b, 100, 0);
	CHECK_STR(text(), "100");
	ns_buf_double(&b, 0, 3);
	CHECK_STR(text(), "0");
	ns_buf_double(&b, (double)NAN, 3);
	CHECK_STR(text(), "null");
	ns_buf_double(&b, (double)INFINITY, 3);
	CHECK_STR(text(), "null");
}

static void strings(void)
{
	ns_buf_json_string(&b, "a\"b\\c\n\x01\x7f");
	CHECK_STR(text(), "\"a\\\"b\\\\c\\u000a\\u0001\\u007f\"");
	ns_buf_json_string(&b, "gr\xc3\xbc\xc3\x9f");
	CHECK_STR(text(), "\"gr\xc3\xbc\xc3\x9f\"");
	/* stray, truncated, overlong and surrogate sequences */
	ns_buf_json_string(&b, "\xff|\xc3");
	CHECK_STR(text(), "\"\\u00ff|\\u00c3\"");
	ns_buf_json_string(&b, "\xc0\xaf");
	CHECK_STR(text(), "\"\\u00c0\\u00af\"");
	ns_buf_json_string(&b, "\xed\xa0\x80");
	CHECK_STR(text(), "\"\\u00ed\\u00a0\\u0080\"");
	ns_buf_json_string(&b, "");
	CHECK_STR(text(), "\"\"");
}

static void timestamps(void)
{
	char ts[NS_TIMESTAMP_LEN];

	ns_format_utc(1798027200007000000ull, ts);
	CHECK_STR(ts, "2026-12-23T12:00:00.007Z");
}

static void records(void)
{
	struct ns_record_meta meta = { .boot_id = "boot", .session_id = "sess",
				       .sequence = 7 };
	struct ns_iface *i = calloc(1, sizeof(*i));
	const char *s;

	if (!i)
		abort();
	strcpy(i->link.name, "we\"ird\xff");
	i->validity = NS_INVALID_ABSENT;
	i->standard.status = i->extended.status = NS_BACKEND_ERROR;
	i->standard.err = i->extended.err = -ENODEV;
	ns_jsonl_format(&b, &meta, i);
	s = text();
	CHECK(valid_line(s));
	CHECK(strstr(s, "\"name\":\"we\\\"ird\\u00ff\"") != NULL);
	CHECK(strstr(s, "\"valid\":false,\"validity\":\"interface_absent\"") != NULL);
	CHECK(strstr(s, "\"errno\":19") != NULL);
	CHECK(strstr(s, "\"counters\":{\"standard\":null,\"extended\":null}") != NULL);

	i->present = true;
	i->link.ifindex = 3;
	i->link.mac_len = 2;
	i->link.mac[0] = 0xab;
	i->standard.err = 0;
	i->standard.status = NS_BACKEND_UNSUPPORTED;
	i->extended.status = NS_BACKEND_OK;
	CHECK(!ns_schema_reserve(&i->extended.schema, 2));
	strcpy(i->extended.schema.names[0], "big");
	strcpy(i->extended.schema.names[1], "q\"x");
	CHECK(!ns_group_reserve(&i->extended));
	i->extended.t_cur = NS_SEC;
	i->extended.cur[0] = 1;
	i->extended.cur[1] = 9;
	ns_group_process(&i->extended, 0);
	i->extended.t_cur = 2 * NS_SEC;
	i->extended.cur[0] = UINT64_MAX - 1;
	i->extended.cur[1] = 8;
	ns_group_process(&i->extended, 0);
	ns_jsonl_format(&b, &meta, i);
	s = text();
	CHECK(valid_line(s));
	CHECK(strstr(s, "\"extended\":{\"big\":18446744073709551614,\"q\\\"x\":8}") != NULL);
	CHECK(strstr(s, "\"extended\":{\"big\":18446744073709551613,\"q\\\"x\":null}") != NULL);
	CHECK(strstr(s, "\"extended\":{\"q\\\"x\":\"ambiguous\"}") != NULL);
	CHECK(strstr(s, "\"interval_ms\":1000,") != NULL);
	CHECK(strstr(s, "\"mac\"") == NULL);
	CHECK(strstr(s, "nan") == NULL && strstr(s, "inf") == NULL);

	meta.include_mac = true;
	ns_jsonl_format(&b, &meta, i);
	CHECK(strstr(text(), "\"mac\":\"ab:00\"") != NULL);
	ns_group_free(&i->extended);
	ns_schema_free(&i->extended.schema);
	free(i);
}

int main(void)
{
	RUN(integers);
	RUN(doubles);
	RUN(strings);
	RUN(timestamps);
	RUN(records);
	ns_buf_free(&b);
	return TEST_RESULT();
}
