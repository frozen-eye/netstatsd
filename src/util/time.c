#include "netstatsd/timeutil.h"

#include <stdio.h>
#include <time.h>

static uint64_t read_clock(clockid_t id)
{
	struct timespec ts;

	if (clock_gettime(id, &ts))
		return 0;
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

uint64_t ns_mono_ns(void)
{
	return read_clock(CLOCK_MONOTONIC);
}

uint64_t ns_wall_ns(void)
{
	return read_clock(CLOCK_REALTIME);
}

uint64_t ns_cpu_ns(void)
{
	return read_clock(CLOCK_PROCESS_CPUTIME_ID);
}

void ns_format_utc(uint64_t wall_ns, char out[NS_TIMESTAMP_LEN])
{
	time_t sec = (time_t)(wall_ns / 1000000000ull);
	unsigned int ms = (unsigned int)(wall_ns / 1000000ull % 1000);
	struct tm tm;

	if (!gmtime_r(&sec, &tm)) {
		out[0] = '\0';
		return;
	}
	snprintf(out, NS_TIMESTAMP_LEN, "%04d-%02d-%02dT%02d:%02d:%02d.%03uZ",
		 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
		 tm.tm_min, tm.tm_sec, ms);
}
