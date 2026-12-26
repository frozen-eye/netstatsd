#include "check.h"

#include <errno.h>
#include <stdlib.h>
#include <unistd.h>

#include "netstatsd/benchmark.h"
#include "netstatsd/config.h"
#include "netstatsd/logging.h"
#include "netstatsd/scheduler.h"

static char err[NS_ERR_LEN];

static int load(struct ns_config *c, const char *text)
{
	char path[] = "netstatsd-test-XXXXXX";
	int fd = mkstemp(path), r;

	if (fd < 0 || write(fd, text, strlen(text)) != (ssize_t)strlen(text))
		abort();
	close(fd);
	ns_config_defaults(c);
	err[0] = '\0';
	r = ns_config_load(c, path, err);
	unlink(path);
	return r;
}

static void valid_file(void)
{
	struct ns_config c;

	CHECK(!load(&c, "# comment\n\n[collector]\ninterval_ms = 250\n"
			"interfaces = lan0, eth* ,br0\n"
			"interface_class=physical\n"
			"[backends]\nethtool = false\n"
			"[output]\n  mode = file  \nmax_file_size = 2M\n"
			"directory = /tmp/x\n[logging]\nlevel = debug"));
	CHECK_U64(c.interval_ms, 250);
	CHECK_U64(c.interfaces.count, 3);
	CHECK_STR(c.interfaces.item[1], "eth*");
	CHECK_U64(c.iface_class, NS_CLASS_PHYSICAL);
	CHECK(!c.ethtool && c.rtnetlink);
	CHECK_U64(c.output_mode, NS_OUT_FILE);
	CHECK_U64(c.max_file_size, 2 << 20);
	CHECK_U64(ns_config_total_budget(&c), 8 << 20);
	CHECK_U64(c.log_level, NS_LOG_DEBUG);
	CHECK(!ns_config_validate(&c, err));
}

static void malformed_files(void)
{
	static const struct { const char *text, *message; } bad[] = {
		{ "interval_ms = 5\n", "outside of a section" },
		{ "[collector\n", "malformed section" },
		{ "[nonsense]\n", "unknown section" },
		{ "[collector]\ninterval_ms\n", "expected \"key = value\"" },
		{ "[collector]\nfoo = 1\n", "unknown setting" },
		{ "[collector]\ninterval_ms = abc\n", "invalid value" },
		{ "[collector]\ninterval_ms = -5\n", "invalid value" },
		{ "[collector]\ninterval_ms = 1\n", "invalid value" },
		{ "[collector]\ninterval_ms = 99999999999999999999\n", "invalid value" },
		{ "[collector]\ninterval_ms =\n", "invalid value" },
		{ "[collector]\ninterval_ms = 100\ninterval_ms = 200\n", "duplicate" },
		{ "[collector]\ninterfaces = lan0,,lan1\n", "empty entry" },
		{ "[collector]\ninterfaces = lan0,\n", "empty entry" },
		{ "[collector]\ninterfaces = name-that-is-too-long\n", "longer than 15" },
		{ "[backends]\nethtool = maybe\n", "true or false" },
		{ "[output]\nmode = database\n", "expected none, stdout, file" },
		{ "[output]\ndirectory = relative/path\n", "absolute path" },
		{ "[output]\nmax_file_size = 8X\n", "invalid value" },
		{ "[output]\nmax_file_size = 8MB\n", "invalid value" },
		{ "[output]\nmax_file_size = 99999999999G\n", "invalid value" },
		{ "[output]\nmax_files = 0\n", "invalid value" },
	};
	struct ns_config c;
	size_t i;

	for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		CHECK(load(&c, bad[i].text) == -1);
		if (!strstr(err, bad[i].message)) {
			printf("  \"%s\" lacks \"%s\"\n", err, bad[i].message);
			check_failures++;
		}
	}
	load(&c, "[collector]\n\ninterval_ms = x\n");
	CHECK(strstr(err, ":3: ") != NULL);
	CHECK(ns_config_load(&c, "/nonexistent/file", err) == -ENOENT);
}

static void relations(void)
{
	struct ns_config c;

	ns_config_defaults(&c);
	CHECK(!ns_config_validate(&c, err));
	c.rtnetlink = c.ethtool = false;
	CHECK(ns_config_validate(&c, err) == -1);
	ns_config_defaults(&c);
	c.max_total_size = 1000;
	CHECK(ns_config_validate(&c, err) == -1);
}

static void schedule(void)
{
	struct ns_scheduler s;

	ns_sched_init(&s, 1000, 100);
	CHECK_U64(s.next_ns, 1000);
	CHECK_U64(ns_sched_advance(&s, 1010), 0);
	CHECK_U64(s.next_ns, 1100);
	/* Finishing exactly on the next deadline is still in time. */
	CHECK_U64(ns_sched_advance(&s, 1200), 0);
	CHECK_U64(s.next_ns, 1200);
	CHECK_U64(s.overruns, 0);
	/* Deadlines 1300, 1400 and 1500 have passed: no catch-up burst. */
	CHECK_U64(ns_sched_advance(&s, 1550), 3);
	CHECK_U64(s.next_ns, 1600);
	CHECK_U64(s.overruns, 1);
	CHECK_U64(s.skipped, 3);
	CHECK_U64(ns_sched_advance(&s, 1601), 0);
	CHECK_U64(s.next_ns, 1700);
}

static void percentiles(void)
{
	static const uint32_t v[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 };

	CHECK_U64(ns_percentile(v, 10, 50), 5);
	CHECK_U64(ns_percentile(v, 10, 95), 10);
	CHECK_U64(ns_percentile(v, 1, 99), 1);
	CHECK_U64(ns_percentile(v, 0, 50), 0);
}

static void rate_limit(void)
{
	struct ns_ratelimit rl = { 0 };
	uint32_t n = 99;

	CHECK(ns_ratelimit_ok(&rl, 5, &n));
	CHECK_U64(n, 0);
	CHECK(!ns_ratelimit_ok(&rl, 6, &n));
	CHECK(!ns_ratelimit_ok(&rl, 7, &n));
	CHECK(ns_ratelimit_ok(&rl, 6 + NS_RATELIMIT_NS, &n));
	CHECK_U64(n, 2);
}

int main(void)
{
	RUN(valid_file);
	RUN(malformed_files);
	RUN(relations);
	RUN(schedule);
	RUN(percentiles);
	RUN(rate_limit);
	return TEST_RESULT();
}
