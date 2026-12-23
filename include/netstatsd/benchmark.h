#ifndef NETSTATSD_BENCHMARK_H
#define NETSTATSD_BENCHMARK_H

#include <stdio.h>

#include "netstatsd/collector.h"
#include "netstatsd/scheduler.h"

struct ns_benchmark {
	uint32_t *cycle_us;
	uint32_t cap, count;
	uint64_t wall_start, cpu_start;
	uint64_t format_ns, format_bytes, format_records;
};

int ns_benchmark_init(struct ns_benchmark *b, uint32_t cycles);
void ns_benchmark_add(struct ns_benchmark *b, uint64_t cycle_ns);
void ns_benchmark_report(struct ns_benchmark *b, const struct ns_collector *c,
			 const struct ns_scheduler *s, FILE *out);
void ns_benchmark_free(struct ns_benchmark *b);
/* Nearest-rank percentile of a sorted array. */
uint32_t ns_percentile(const uint32_t *sorted, uint32_t n, uint32_t pct);

#endif
