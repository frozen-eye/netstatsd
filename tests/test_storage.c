/* Rotating file sink, using real files in a temporary directory. */
#include "check.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "netstatsd/logging.h"
#include "netstatsd/output.h"

static char base[] = "/tmp/netstatsd-test-XXXXXX";
static char dir[64];
static struct ns_sink sink;
static uint64_t now = NS_SEC;

static struct ns_file_options options(void)
{
	return (struct ns_file_options){
		.directory = dir, .max_file_size = 1000, .max_files = 3,
		.max_total_size = 3000, .flush_interval_ms = 1000,
	};
}

static void fresh_dir(void)
{
	static int n;

	snprintf(dir, sizeof(dir), "%s/%d", base, n++);
}

static const char *path(const char *name)
{
	static char p[128];

	snprintf(p, sizeof(p), "%s/%s", dir, name);
	return p;
}

static long size_of(const char *name)
{
	struct stat st;

	return stat(path(name), &st) ? -1 : (long)st.st_size;
}

/* 100-byte records with a running number. */
static void put(int number)
{
	char r[101];

	snprintf(r, sizeof(r), "%-99d\n", number);
	CHECK(!sink.write(sink.ctx, r, 100, now));
}

static void flush(void)
{
	now += 2 * NS_SEC;
	sink.tick(sink.ctx, now);
}

/* Check that a file has only whole records, numbered consecutively. */
static void check_file(const char *name, int first, int count)
{
	FILE *f = fopen(path(name), "r");
	char line[256];
	int n = 0;

	CHECK(f != NULL);
	if (!f)
		return;
	while (fgets(line, sizeof(line), f)) {
		CHECK(strlen(line) == 100);
		CHECK_U64((uint64_t)atoi(line), (uint64_t)(first + n));
		n++;
	}
	CHECK_U64((uint64_t)n, (uint64_t)count);
	fclose(f);
}

static void buffering(void)
{
	struct ns_file_options o = options();

	fresh_dir();
	CHECK(!ns_file_open(&sink, &o, now));
	put(0);
	CHECK(sink.tick(sink.ctx, now) != NS_NO_DEADLINE);
	CHECK(size_of("netstatsd.jsonl") == 0);
	flush();
	CHECK(size_of("netstatsd.jsonl") == 100);
	CHECK(sink.tick(sink.ctx, now) == NS_NO_DEADLINE);
	put(1);
	sink.close(sink.ctx, now);	/* writes the rest */
	check_file("netstatsd.jsonl", 0, 2);
	/* A new run appends. */
	CHECK(!ns_file_open(&sink, &o, now));
	put(2);
	sink.close(sink.ctx, now);
	check_file("netstatsd.jsonl", 0, 3);
}

static void rotation(void)
{
	struct ns_file_options o = options();
	int i;

	fresh_dir();
	CHECK(!ns_file_open(&sink, &o, now));
	for (i = 0; i < 45; i++)
		put(i);
	CHECK_U64(ns_file_get_stats(&sink)->rotations, 4);
	CHECK_U64(ns_file_get_stats(&sink)->records_dropped, 0);
	sink.close(sink.ctx, now);
	check_file("netstatsd.jsonl", 40, 5);
	check_file("netstatsd.jsonl.1", 30, 10);
	check_file("netstatsd.jsonl.2", 20, 10);
	CHECK(size_of("netstatsd.jsonl.3") == -1);
}

static void single_file(void)
{
	struct ns_file_options o = options();
	int i;

	fresh_dir();
	o.max_files = 1;
	o.max_total_size = 1000;
	CHECK(!ns_file_open(&sink, &o, now));
	for (i = 0; i < 25; i++)
		put(i);
	sink.close(sink.ctx, now);
	check_file("netstatsd.jsonl", 20, 5);
	CHECK(size_of("netstatsd.jsonl.1") == -1);
}

static void storage_budget(void)
{
	struct ns_file_options o = options();
	int i;

	fresh_dir();
	o.max_files = 10;
	o.max_total_size = 2500;	/* tighter than the file count */
	CHECK(!ns_file_open(&sink, &o, now));
	for (i = 0; i < 95; i++) {
		put(i);
		flush();
		CHECK((size_of("netstatsd.jsonl") > 0 ? size_of("netstatsd.jsonl") : 0) +
			      (size_of("netstatsd.jsonl.1") > 0 ? 1000 : 0) +
			      (size_of("netstatsd.jsonl.2") > 0 ? 1000 : 0) <= 2500);
	}
	sink.close(sink.ctx, now);
	CHECK(size_of("netstatsd.jsonl.1") == 1000);
	CHECK(size_of("netstatsd.jsonl.2") == -1);
	/* Lowered limits apply to existing files; others are left alone. */
	close(open(path("netstatsd.jsonl.7"), O_CREAT | O_WRONLY, 0600));
	close(open(path("netstatsd.jsonl.old"), O_CREAT | O_WRONLY, 0600));
	o.max_files = 2;
	o.max_total_size = 2000;
	CHECK(!ns_file_open(&sink, &o, now));
	CHECK(size_of("netstatsd.jsonl.7") == -1);
	CHECK(size_of("netstatsd.jsonl.old") == 0);
	CHECK(size_of("netstatsd.jsonl.1") == 1000);
	sink.close(sink.ctx, now);
}

static void truncated_tail(void)
{
	struct ns_file_options o = options();
	int fd;

	fresh_dir();
	CHECK(!ns_file_open(&sink, &o, now));
	put(0);
	sink.close(sink.ctx, now);
	fd = open(path("netstatsd.jsonl"), O_WRONLY | O_APPEND);
	CHECK(write(fd, "{\"half", 6) == 6);
	close(fd);
	CHECK(!ns_file_open(&sink, &o, now));
	put(1);
	sink.close(sink.ctx, now);
	check_file("netstatsd.jsonl", 0, 2);
}

/* RLIMIT_FSIZE produces short writes followed by an error. */
static void partial_write_and_recovery(void)
{
	struct ns_file_options o = options();
	struct rlimit limit, small;

	fresh_dir();
	CHECK(!ns_file_open(&sink, &o, now));
	getrlimit(RLIMIT_FSIZE, &limit);
	small = limit;
	small.rlim_cur = 250;
	setrlimit(RLIMIT_FSIZE, &small);
	put(0);
	put(1);
	put(2);
	flush();
	CHECK(ns_file_get_stats(&sink)->failing);
	CHECK(size_of("netstatsd.jsonl") == 0);	/* rolled back */
	put(3);
	setrlimit(RLIMIT_FSIZE, &limit);
	flush();
	CHECK(!ns_file_get_stats(&sink)->failing);
	CHECK_U64(ns_file_get_stats(&sink)->records_dropped, 0);
	sink.close(sink.ctx, now);
	check_file("netstatsd.jsonl", 0, 4);
}

static void low_free_space(void)
{
	struct ns_file_options o = options();
	int i;

	fresh_dir();
	o.min_free_space = 1ull << 60;
	CHECK(!ns_file_open(&sink, &o, now));
	for (i = 0; i < 30; i++) {
		put(i);
		flush();
	}
	CHECK(ns_file_get_stats(&sink)->failing);
	CHECK(size_of("netstatsd.jsonl") == 0);
	/* Memory stays bounded too: the excess was dropped. */
	CHECK_U64(ns_file_get_stats(&sink)->records_dropped, 20);
	sink.close(sink.ctx, now);
}

static void directory_appears_later(void)
{
	struct ns_file_options o = options();
	char parent[64], keep[64];

	fresh_dir();
	strcpy(parent, dir);
	snprintf(keep, sizeof(keep), "%.40s/sub", parent);
	strcpy(dir, keep);
	CHECK(!ns_file_open(&sink, &o, now));	/* not fatal */
	CHECK(ns_file_get_stats(&sink)->failing);
	put(0);
	flush();
	CHECK(mkdir(parent, 0700) == 0);
	flush();
	CHECK(!ns_file_get_stats(&sink)->failing);
	check_file("netstatsd.jsonl", 0, 1);
	/* The active file is removed behind our back. */
	CHECK(unlink(path("netstatsd.jsonl")) == 0);
	put(1);
	flush();
	check_file("netstatsd.jsonl", 1, 1);
	sink.close(sink.ctx, now);
}

static void unsafe_and_busy_targets(void)
{
	struct ns_file_options o = options();
	struct ns_sink second;
	char target[64];

	fresh_dir();
	CHECK(!ns_file_open(&sink, &o, now));
	CHECK(ns_file_open(&second, &o, now) == -EBUSY);
	sink.close(sink.ctx, now);
	/* Never follow a symbolic link planted in the directory. */
	snprintf(target, sizeof(target), "%s/victim", base);
	close(open(target, O_CREAT | O_WRONLY, 0600));
	unlink(path("netstatsd.jsonl"));
	CHECK(symlink(target, path("netstatsd.jsonl")) == 0);
	CHECK(!ns_file_open(&sink, &o, now));
	put(0);
	flush();
	CHECK(ns_file_get_stats(&sink)->failing);
	sink.close(sink.ctx, now);
	unlink(path("netstatsd.jsonl"));
	{
		struct stat st;

		CHECK(!stat(target, &st) && st.st_size == 0);
	}
}

int main(void)
{
	pid_t pid;

	if (!mkdtemp(base))
		return 1;
	signal(SIGXFSZ, SIG_IGN);
	ns_log_init(NS_LOG_ERROR);
	RUN(buffering);
	RUN(rotation);
	RUN(single_file);
	RUN(storage_budget);
	RUN(truncated_tail);
	RUN(partial_write_and_recovery);
	RUN(low_free_space);
	RUN(directory_appears_later);
	RUN(unsafe_and_busy_targets);
	fflush(stdout);
	pid = fork();
	if (!pid) {
		execlp("rm", "rm", "-rf", base, (char *)NULL);
		_exit(127);
	}
	waitpid(pid, NULL, 0);
	return TEST_RESULT();
}
