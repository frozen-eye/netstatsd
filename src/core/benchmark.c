#include "netstatsd/benchmark.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>

#include "netstatsd/timeutil.h"

int ns_benchmark_init(struct ns_benchmark *b, uint32_t cycles)
{
	memset(b, 0, sizeof(*b));
	b->cycle_us = calloc(cycles, sizeof(*b->cycle_us));
	if (!b->cycle_us)
		return -ENOMEM;
	b->cap = cycles;
	b->wall_start = ns_mono_ns();
	b->cpu_start = ns_cpu_ns();
	return 0;
}

void ns_benchmark_add(struct ns_benchmark *b, uint64_t cycle_ns)
{
	uint64_t us = cycle_ns / 1000;

	if (b->count < b->cap)
		b->cycle_us[b->count++] = us > UINT32_MAX ? UINT32_MAX : (uint32_t)us;
}

static int cmp_u32(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;

	return (x > y) - (x < y);
}

uint32_t ns_percentile(const uint32_t *sorted, uint32_t n, uint32_t pct)
{
	uint64_t rank = ((uint64_t)n * pct + 99) / 100;

	if (!n)
		return 0;
	return sorted[rank ? rank - 1 : 0];
}

static void print_group(FILE *out, const char *iface, const char *backend,
			const struct ns_group *g)
{
	if (!g->n_ok && !g->n_fail)
		return;
	fprintf(out, "  %-16s %-10s %8u %8llu %8llu %10.3f %10.3f %10.3f\n",
		iface, backend, (unsigned int)g->schema.count,
		(unsigned long long)g->n_ok, (unsigned long long)g->n_fail,
		(double)g->dur_min / 1e6,
		g->n_ok ? (double)g->dur_sum / 1e6 / (double)g->n_ok : 0.0,
		(double)g->dur_max / 1e6);
}

void ns_benchmark_report(struct ns_benchmark *b, const struct ns_collector *c,
			 const struct ns_scheduler *s, FILE *out)
{
	double wall = (double)(ns_mono_ns() - b->wall_start) / 1e9;
	double cpu = (double)(ns_cpu_ns() - b->cpu_start) / 1e9;
	struct rusage ru = { 0 };
	uint64_t sum = 0;
	uint32_t i;

	getrusage(RUSAGE_SELF, &ru);
	for (i = 0; i < b->count; i++)
		sum += b->cycle_us[i];
	qsort(b->cycle_us, b->count, sizeof(*b->cycle_us), cmp_u32);

	fprintf(out, "Monitored interfaces:      %u\n", (unsigned int)c->n_ifaces);
	fprintf(out, "Discovered counters:       %llu\n",
		(unsigned long long)ns_collector_counters(c));
	fprintf(out, "Completed cycles:          %u\n", (unsigned int)b->count);
	fprintf(out, "Successful samples:        %llu\n",
		(unsigned long long)c->samples_ok);
	fprintf(out, "Failed samples:            %llu\n",
		(unsigned long long)c->samples_failed);
	if (b->count) {
		fprintf(out, "Cycle duration min:        %.3f ms\n",
			b->cycle_us[0] / 1e3);
		fprintf(out, "Cycle duration average:    %.3f ms\n",
			(double)sum / b->count / 1e3);
		fprintf(out, "Cycle duration max:        %.3f ms\n",
			b->cycle_us[b->count - 1] / 1e3);
		fprintf(out, "Cycle duration p50/p95/p99: %.3f / %.3f / %.3f ms\n",
			ns_percentile(b->cycle_us, b->count, 50) / 1e3,
			ns_percentile(b->cycle_us, b->count, 95) / 1e3,
			ns_percentile(b->cycle_us, b->count, 99) / 1e3);
	}
	fprintf(out, "Deadline overruns:         %llu (%llu deadlines skipped)\n",
		(unsigned long long)s->overruns, (unsigned long long)s->skipped);
	if (b->format_records)
		fprintf(out, "JSON serialization:        %.3f ms, %llu bytes per record (discarded)\n",
			(double)b->format_ns / 1e6 / (double)b->format_records,
			(unsigned long long)(b->format_bytes / b->format_records));
	fprintf(out, "Process CPU time:          %.3f s (%.2f%% of one core over %.1f s)\n",
		cpu, wall > 0 ? cpu / wall * 100 : 0.0, wall);
	fprintf(out, "Peak resident memory:      %ld KiB\n", ru.ru_maxrss);

	fprintf(out, "\nRead duration per interface and backend (ms):\n");
	fprintf(out, "  %-16s %-10s %8s %8s %8s %10s %10s %10s\n", "interface",
		"backend", "counters", "ok", "failed", "min", "average", "max");
	for (i = 0; i < c->n_ifaces; i++) {
		const struct ns_iface *ifc = c->ifaces[i];

		print_group(out, ifc->link.name, c->links->name, &ifc->standard);
		print_group(out, ifc->link.name, c->ext->name, &ifc->extended);
	}
}

void ns_benchmark_free(struct ns_benchmark *b)
{
	free(b->cycle_us);
	b->cycle_us = NULL;
}
