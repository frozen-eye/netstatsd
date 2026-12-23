#include <errno.h>
#include <getopt.h>
#include <linux/if.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "netstatsd/benchmark.h"
#include "netstatsd/collector.h"
#include "netstatsd/config.h"
#include "netstatsd/logging.h"
#include "netstatsd/output.h"
#include "netstatsd/profile.h"
#include "netstatsd/scheduler.h"
#include "netstatsd/timeutil.h"

#define DEFAULT_BENCHMARK_CYCLES 10

enum mode { MODE_RUN, MODE_ONCE, MODE_LIST_INTERFACES, MODE_LIST_STATS,
	    MODE_BENCHMARK };

struct app {
	struct ns_config cfg;
	enum mode mode;
	uint32_t cycles;		/* 0: unlimited */
	sigset_t wait_mask;

	struct ns_link_source links;
	struct ns_ext_source ext;
	struct ns_collector col;
	struct ns_scheduler sched;
	struct ns_record_meta meta;
	struct ns_output out;
	struct ns_sink file_sink;	/* ctx is NULL unless writing files */
	uint64_t next_summary;
};

static volatile sig_atomic_t stop_signal;

static void on_signal(int sig)
{
	stop_signal = sig;
}

/* Signals are only delivered while waiting, see app.wait_mask. */
static void setup_signals(struct app *a)
{
	struct sigaction sa = { .sa_handler = on_signal };
	sigset_t block;

	sigemptyset(&sa.sa_mask);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	sa.sa_handler = SIG_IGN;
	sigaction(SIGPIPE, &sa, NULL);
	sigaction(SIGXFSZ, &sa, NULL);

	sigemptyset(&block);
	sigaddset(&block, SIGTERM);
	sigaddset(&block, SIGINT);
	sigprocmask(SIG_BLOCK, &block, &a->wait_mask);
	sigdelset(&a->wait_mask, SIGTERM);
	sigdelset(&a->wait_mask, SIGINT);
}

static bool stop_requested(void)
{
	sigset_t pending;

	if (stop_signal)
		return true;
	sigpending(&pending);
	return sigismember(&pending, SIGTERM) == 1 ||
	       sigismember(&pending, SIGINT) == 1;
}

static void wait_until(const struct app *a, uint64_t deadline)
{
	uint64_t now = ns_mono_ns();
	uint64_t delay = deadline > now ? deadline - now : 0;
	struct timespec ts = { .tv_sec = (time_t)(delay / NS_SEC),
			       .tv_nsec = (long)(delay % NS_SEC) };

	/* Also entered with a zero delay to let pending signals through. */
	ppoll(NULL, 0, &ts, &a->wait_mask);
}

static void read_id(const char *path, char out[NS_ID_LEN])
{
	FILE *f = fopen(path, "re");

	out[0] = '\0';
	if (!f)
		return;
	if (fgets(out, NS_ID_LEN, f))
		out[strcspn(out, "\n")] = '\0';
	fclose(f);
}

static void init_meta(struct app *a)
{
	read_id("/proc/sys/kernel/random/boot_id", a->meta.boot_id);
	read_id("/proc/sys/kernel/random/uuid", a->meta.session_id);
	if (!a->meta.session_id[0])
		snprintf(a->meta.session_id, NS_ID_LEN, "%llx-%lx",
			 (unsigned long long)ns_wall_ns(), (long)getpid());
	a->meta.include_mac = a->cfg.include_mac;
}

/* ---- Listing modes ----------------------------------------------------- */

static const char *operstate(uint8_t s)
{
	static const char *const n[] = { "unknown", "notpresent", "down",
					 "lowerdown", "testing", "dormant", "up" };

	return s < 7 ? n[s] : "unknown";
}

static void list_interfaces(const struct app *a)
{
	uint32_t i;

	printf("%-15s %7s %-9s %-5s %-10s %-7s %10s %-6s %6s %-12s", "NAME",
	       "IFINDEX", "KIND", "ADMIN", "OPERSTATE", "CARRIER", "SPEED",
	       "DUPLEX", "MTU", "DRIVER");
	printf("%s\n", a->cfg.include_mac ? " MAC" : "");
	for (i = 0; i < a->col.n_ifaces; i++) {
		const struct ns_iface *ifc = a->col.ifaces[i];
		const struct ns_link *l = &ifc->link;
		char speed[24] = "-";
		int j;

		if (!ifc->present) {
			printf("%-15s (not present)\n", l->name);
			continue;
		}
		if (l->speed_mbps)
			snprintf(speed, sizeof(speed), "%uMb/s",
				 (unsigned int)l->speed_mbps);
		printf("%-15s %7d %-9s %-5s %-10s %-7s %10s %-6s %6u %-12s",
		       l->name, l->ifindex,
		       l->kind[0] ? l->kind : ifc->physical ? "physical" : "-",
		       l->flags & IFF_UP ? "up" : "down", operstate(l->operstate),
		       l->carrier < 0 ? "-" : l->carrier ? "yes" : "no", speed,
		       l->duplex == NS_DUPLEX_FULL ? "full" :
		       l->duplex == NS_DUPLEX_HALF ? "half" : "-",
		       (unsigned int)l->mtu, l->driver[0] ? l->driver : "-");
		for (j = 0; a->cfg.include_mac && j < l->mac_len; j++)
			printf("%c%02x", j ? ':' : ' ', l->mac[j]);
		printf("\n");
	}
}

static void list_group(const char *title, const struct ns_group *g)
{
	uint32_t i;

	printf("  %s: ", title);
	if (g->status != NS_BACKEND_OK) {
		printf("%s%s%s\n", ns_backend_status_name(g->status),
		       g->status == NS_BACKEND_ERROR ? ", " : "",
		       g->status == NS_BACKEND_ERROR ? strerror(-g->err) : "");
		return;
	}
	printf("%u counters", (unsigned int)g->schema.count);
	if (g->schema.profile)
		printf(", profile %s", g->schema.profile->name);
	printf("\n");
	for (i = 0; i < g->schema.count; i++) {
		const struct ns_counter_desc *d = g->schema.desc[i];

		printf("    %-32s %20llu", g->schema.names[i],
		       (unsigned long long)g->cur[i]);
		if (d) {
			printf("  %-7s %-7s ", ns_direction_name(d->direction),
			       ns_unit_name(d->unit));
			if (d->width)
				printf("%2u-bit", d->width);
			else
				printf("width?");
			printf("  %s", d->semantics);
		}
		printf("\n");
	}
}

static void list_stats(const struct app *a)
{
	uint32_t i;

	for (i = 0; i < a->col.n_ifaces; i++) {
		const struct ns_iface *ifc = a->col.ifaces[i];

		printf("%s:%s\n", ifc->link.name,
		       ifc->present ? "" : " not present");
		if (!ifc->present)
			continue;
		list_group("standard", &ifc->standard);
		list_group("extended", &ifc->extended);
	}
}

/* ---- Sampling modes ---------------------------------------------------- */

static int open_output(struct app *a)
{
	const struct ns_config *cfg = &a->cfg;
	struct ns_sink sink;
	int err;

	if (cfg->output_mode == NS_OUT_NONE)
		return 0;
	if (cfg->output_mode == NS_OUT_STDOUT) {
		err = ns_stdout_open(&sink, &a->wait_mask, &stop_signal);
	} else {
		struct ns_file_options opt = {
			.directory = cfg->directory,
			.max_file_size = cfg->max_file_size,
			.max_files = cfg->max_files,
			.max_total_size = ns_config_total_budget(cfg),
			.min_free_space = cfg->min_free_space,
			.flush_interval_ms = cfg->flush_interval_ms,
		};

		err = ns_file_open(&sink, &opt, ns_mono_ns());
		if (err == -EBUSY)
			ns_log(NS_LOG_ERROR,
			       "%s is in use by another netstatsd process",
			       cfg->directory);
		else if (!err)
			a->file_sink = sink;
	}
	if (err)
		return err;
	err = ns_jsonl_open(&a->out, &sink);
	if (err)
		sink.close(sink.ctx, ns_mono_ns());
	return err;
}

static int write_records(struct app *a)
{
	uint32_t i;
	int err;

	a->meta.sequence = a->col.sequence;
	a->meta.skipped = a->sched.skipped;
	for (i = 0; a->out.write && i < a->col.n_ifaces; i++) {
		err = a->out.write(a->out.ctx, &a->meta, a->col.ifaces[i],
				   ns_mono_ns());
		if (err) {
			if (!stop_signal)
				ns_log(NS_LOG_ERROR, "output failed: %s",
				       strerror(-err));
			return err;
		}
	}
	return 0;
}

static void summary(struct app *a, uint64_t now)
{
	uint64_t period = a->cfg.summary_interval_s * NS_SEC;
	char storage[128] = "";

	if (!period || now < a->next_summary)
		return;
	a->next_summary = now + period;
	if (a->file_sink.ctx) {
		const struct ns_file_stats *f = ns_file_get_stats(&a->file_sink);

		snprintf(storage, sizeof(storage),
			 ", %llu records written, %llu dropped, %llu rotations",
			 (unsigned long long)f->records_written,
			 (unsigned long long)f->records_dropped,
			 (unsigned long long)f->rotations);
	}
	ns_log(NS_LOG_INFO,
	       "summary: %u interfaces, %llu cycles, %llu samples ok, %llu failed, %llu overruns, last cycle %.3f ms%s",
	       (unsigned int)a->col.n_ifaces, (unsigned long long)a->col.sequence,
	       (unsigned long long)a->col.samples_ok,
	       (unsigned long long)a->col.samples_failed,
	       (unsigned long long)a->sched.overruns,
	       (double)a->col.cycle_ns / 1e6, storage);
}

/* Serialize into memory only, to include its cost in the measurement. */
static void benchmark_format(struct app *a, struct ns_benchmark *b,
			     struct ns_buf *buf)
{
	uint64_t start = ns_mono_ns();
	uint32_t i;

	a->meta.sequence = a->col.sequence;
	for (i = 0; i < a->col.n_ifaces; i++) {
		buf->len = 0;
		buf->failed = false;
		ns_jsonl_format(buf, &a->meta, a->col.ifaces[i]);
		b->format_bytes += buf->len;
		b->format_records++;
	}
	b->format_ns += ns_mono_ns() - start;
}

static int run(struct app *a)
{
	bool benchmarking = a->mode == MODE_BENCHMARK;
	struct ns_ratelimit overrun_rl = { 0 };
	struct ns_benchmark bench;
	struct ns_buf buf = { 0 };
	uint32_t done = 0, suppressed;
	uint64_t now = ns_mono_ns();
	int err = 0;

	if (benchmarking) {
		if (ns_benchmark_init(&bench, a->cycles)) {
			ns_log(NS_LOG_ERROR, "out of memory");
			return 1;
		}
	} else if (open_output(a)) {
		ns_log(NS_LOG_ERROR, "cannot open the output");
		return 1;
	}
	ns_sched_init(&a->sched, now, a->cfg.interval_ms * NS_MSEC);
	a->next_summary = now + a->cfg.summary_interval_s * NS_SEC;

	while (!stop_requested() && (!a->cycles || done < a->cycles)) {
		uint64_t wake = a->sched.next_ns, start, missed;

		now = ns_mono_ns();
		if (now < wake) {
			if (a->out.tick) {
				uint64_t t = a->out.tick(a->out.ctx, now);

				if (t < wake)
					wake = t;
			}
			wait_until(a, wake);
			continue;
		}
		start = now;
		ns_collector_cycle(&a->col);
		done++;
		if (benchmarking) {
			ns_benchmark_add(&bench, a->col.cycle_ns);
			benchmark_format(a, &bench, &buf);
		} else {
			err = write_records(a);
			if (err)
				break;
		}
		now = ns_mono_ns();
		missed = ns_sched_advance(&a->sched, now);
		if (missed && ns_ratelimit_ok(&overrun_rl, now, &suppressed))
			ns_log(NS_LOG_WARNING,
			       "sampling overrun: collection took %.3f ms, output %.3f ms, %llu deadlines skipped (%u earlier messages suppressed)",
			       (double)a->col.cycle_ns / 1e6,
			       (double)(now - start - a->col.cycle_ns) / 1e6,
			       (unsigned long long)missed,
			       (unsigned int)suppressed);
		summary(a, now);
	}

	if (benchmarking) {
		ns_benchmark_report(&bench, &a->col, &a->sched, stdout);
		ns_benchmark_free(&bench);
		ns_buf_free(&buf);
	}
	if (a->out.close)
		a->out.close(a->out.ctx, ns_mono_ns());
	if (err && stop_requested())
		err = 0;
	return err ? 1 : 0;
}

/* One sampling pass for the modes that do not loop. */
static int single_pass(struct app *a)
{
	int err = 0;

	ns_collector_cycle(&a->col);
	if (!a->col.synced)
		return 1;
	if (!a->col.n_ifaces) {
		ns_log(NS_LOG_ERROR, "no matching interfaces");
		return 1;
	}
	if (a->mode == MODE_LIST_INTERFACES) {
		list_interfaces(a);
	} else if (a->mode == MODE_LIST_STATS) {
		list_stats(a);
	} else {
		/* A single sample would be pointless without any output. */
		if (a->cfg.output_mode == NS_OUT_NONE)
			a->cfg.output_mode = NS_OUT_STDOUT;
		if (open_output(a))
			return 1;
		err = write_records(a);
		if (a->file_sink.ctx) {
			/* Flush now to learn about storage problems. */
			a->out.tick(a->out.ctx,
				    ns_mono_ns() +
					    a->cfg.flush_interval_ms * NS_MSEC);
			if (ns_file_get_stats(&a->file_sink)->failing)
				err = -EIO;
		}
		a->out.close(a->out.ctx, ns_mono_ns());
		if (!a->col.samples_ok)
			err = -EIO;
	}
	if (fflush(stdout))
		err = -errno;
	return err ? 1 : 0;
}

/* ---- Command line ------------------------------------------------------ */

static void usage(FILE *out)
{
	fputs("Usage: netstatsd [OPTION]...\n"
	      "Collect network interface statistics (read-only).\n"
	      "\n"
	      "Modes (default: sample continuously in the foreground):\n"
	      "      --list-interfaces     list interfaces and their metadata\n"
	      "      --list-stats          list available statistics and their values\n"
	      "      --once                collect one sample and exit\n"
	      "      --benchmark           measure collection performance, store nothing\n"
	      "\n"
	      "Options:\n"
	      "      --config FILE         configuration file (default " NS_DEFAULT_CONFIG ")\n"
	      "      --interval-ms N       sampling interval in milliseconds\n"
	      "      --interfaces LIST     comma-separated names or patterns, e.g. lan*,eth0\n"
	      "      --stdout              write records to standard output\n"
	      "      --output-dir DIR      write records to rotating files in DIR\n"
	      "      --max-file-size SIZE  size limit per file, suffixes K, M, G\n"
	      "      --max-files N         number of files to keep, including the active one\n"
	      "      --cycles N            stop after N cycles (benchmark default: 10)\n"
	      "      --verbose             log debug messages\n"
	      "      --help                show this help\n"
	      "      --version             show the version\n"
	      "\n"
	      "Command-line settings override the configuration file.\n",
	      out);
}

enum { O_HELP = 256, O_VERSION, O_LIST_IF, O_LIST_STATS, O_ONCE, O_BENCH,
       O_INTERVAL, O_IFACES, O_STDOUT, O_DIR, O_FSIZE, O_FILES, O_CYCLES,
       O_VERBOSE, O_CONFIG };

static const struct option long_options[] = {
	{ "help", no_argument, NULL, O_HELP },
	{ "version", no_argument, NULL, O_VERSION },
	{ "list-interfaces", no_argument, NULL, O_LIST_IF },
	{ "list-stats", no_argument, NULL, O_LIST_STATS },
	{ "once", no_argument, NULL, O_ONCE },
	{ "benchmark", no_argument, NULL, O_BENCH },
	{ "interval-ms", required_argument, NULL, O_INTERVAL },
	{ "interfaces", required_argument, NULL, O_IFACES },
	{ "stdout", no_argument, NULL, O_STDOUT },
	{ "output-dir", required_argument, NULL, O_DIR },
	{ "max-file-size", required_argument, NULL, O_FSIZE },
	{ "max-files", required_argument, NULL, O_FILES },
	{ "cycles", required_argument, NULL, O_CYCLES },
	{ "verbose", no_argument, NULL, O_VERBOSE },
	{ "config", required_argument, NULL, O_CONFIG },
	{ NULL, 0, NULL, 0 },
};

static int usage_error(const char *msg)
{
	fprintf(stderr, "netstatsd: %s\nTry 'netstatsd --help'.\n", msg);
	return 2;
}

static int set_mode(struct app *a, enum mode mode)
{
	if (a->mode != MODE_RUN && a->mode != mode)
		return -1;
	a->mode = mode;
	return 0;
}

/* Returns -1 to continue, otherwise the exit status. */
static int parse_args(struct app *a, int argc, char **argv)
{
	const char *config = NULL;
	char err[NS_ERR_LEN];
	int opt, r;

	/* First pass: help, version and the configuration file. */
	while ((opt = getopt_long(argc, argv, "", long_options, NULL)) != -1) {
		switch (opt) {
		case O_HELP:
			usage(stdout);
			return 0;
		case O_VERSION:
			puts("netstatsd " NETSTATSD_VERSION);
			return 0;
		case O_CONFIG:
			config = optarg;
			break;
		case '?':
			return usage_error("invalid command line");
		default:
			break;
		}
	}
	if (optind < argc)
		return usage_error("unexpected argument");

	ns_config_defaults(&a->cfg);
	r = ns_config_load(&a->cfg, config ? config : NS_DEFAULT_CONFIG, err);
	/* Only the default file is optional. */
	if (r && (config || r != -ENOENT))
		return usage_error(err);

	/* Second pass: everything that overrides the file. */
	optind = 1;
	while ((opt = getopt_long(argc, argv, "", long_options, NULL)) != -1) {
		const char *section = NULL, *key = NULL, *value = optarg;

		r = 0;
		switch (opt) {
		case O_LIST_IF:
			r = set_mode(a, MODE_LIST_INTERFACES);
			break;
		case O_LIST_STATS:
			r = set_mode(a, MODE_LIST_STATS);
			break;
		case O_ONCE:
			r = set_mode(a, MODE_ONCE);
			break;
		case O_BENCH:
			r = set_mode(a, MODE_BENCHMARK);
			break;
		case O_INTERVAL:
			section = "collector", key = "interval_ms";
			break;
		case O_IFACES:
			section = "collector", key = "interfaces";
			break;
		case O_STDOUT:
			section = "output", key = "mode", value = "stdout";
			break;
		case O_DIR:
			a->cfg.output_mode = NS_OUT_FILE;
			section = "output", key = "directory";
			break;
		case O_FSIZE:
			section = "output", key = "max_file_size";
			break;
		case O_FILES:
			section = "output", key = "max_files";
			break;
		case O_VERBOSE:
			a->cfg.log_level = NS_LOG_DEBUG;
			break;
		case O_CYCLES: {
			char *end;
			unsigned long n = strtoul(optarg, &end, 10);

			if (*optarg < '0' || *optarg > '9' || *end || !n ||
			    n > 1000000)
				return usage_error("invalid value for --cycles: expected 1 to 1000000");
			a->cycles = (uint32_t)n;
			break;
		}
		default:
			break;
		}
		if (r)
			return usage_error("only one mode can be selected");
		if (key && ns_config_set(&a->cfg, section, key, value, err))
			return usage_error(err);
	}
	if (ns_config_validate(&a->cfg, err))
		return usage_error(err);
	if (a->mode == MODE_BENCHMARK && !a->cycles)
		a->cycles = DEFAULT_BENCHMARK_CYCLES;
	return -1;
}

int main(int argc, char **argv)
{
	/* Static: the interface lists make the configuration rather large. */
	static struct app a;
	bool daemon_mode;
	int status = parse_args(&a, argc, argv);
	int err;

	if (status >= 0)
		return status;
	daemon_mode = a.mode == MODE_RUN;
	/* One-shot modes are interactive: keep their output uncluttered. */
	if (!daemon_mode && a.cfg.log_level == NS_LOG_INFO)
		a.cfg.log_level = NS_LOG_WARNING;
	ns_log_init((enum ns_log_level)a.cfg.log_level);
	setup_signals(&a);
	init_meta(&a);

	err = ns_rtnetlink_open(&a.links);
	if (err) {
		ns_log(NS_LOG_ERROR, "cannot open rtnetlink: %s", strerror(-err));
		return 1;
	}
	err = ns_ethtool_open(&a.ext);
	if (!err)
		err = ns_collector_init(&a.col, &a.cfg, &a.links, &a.ext, NULL);
	if (err) {
		ns_log(NS_LOG_ERROR, "initialization failed: %s", strerror(-err));
		ns_ethtool_close(&a.ext);
		ns_rtnetlink_close(&a.links);
		return 1;
	}

	if (daemon_mode)
		ns_log(NS_LOG_INFO,
		       "netstatsd " NETSTATSD_VERSION " started: interval %u ms, backends%s%s, output %s",
		       (unsigned int)a.cfg.interval_ms,
		       a.cfg.rtnetlink ? " rtnetlink" : "",
		       a.cfg.ethtool ? " ethtool" : "",
		       a.cfg.output_mode == NS_OUT_FILE ? a.cfg.directory :
		       a.cfg.output_mode == NS_OUT_STDOUT ? "stdout" : "none");
	status = daemon_mode || a.mode == MODE_BENCHMARK ? run(&a) :
							   single_pass(&a);
	if (daemon_mode)
		ns_log(NS_LOG_INFO, "netstatsd stopped%s",
		       stop_signal ? " by signal" : "");

	ns_collector_free(&a.col);
	ns_ethtool_close(&a.ext);
	ns_rtnetlink_close(&a.links);
	return status;
}
