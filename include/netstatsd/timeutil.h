#ifndef NETSTATSD_TIMEUTIL_H
#define NETSTATSD_TIMEUTIL_H

#include <stddef.h>
#include <stdint.h>

#define NS_TIMESTAMP_LEN 80

uint64_t ns_mono_ns(void);
uint64_t ns_wall_ns(void);
uint64_t ns_cpu_ns(void);
/* RFC 3339 UTC timestamp with milliseconds. */
void ns_format_utc(uint64_t wall_ns, char out[NS_TIMESTAMP_LEN]);

#endif
