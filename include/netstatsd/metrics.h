/* Derived metrics. Works on processed counter groups only. */
#ifndef NETSTATSD_METRICS_H
#define NETSTATSD_METRICS_H

#include "netstatsd/types.h"

enum ns_metric {
	NS_M_RX_BYTES_PER_S,
	NS_M_TX_BYTES_PER_S,
	NS_M_RX_BPS,
	NS_M_TX_BPS,
	NS_M_RX_PPS,
	NS_M_TX_PPS,
	NS_M_RX_BROADCAST_PPS,
	NS_M_TX_BROADCAST_PPS,
	NS_M_RX_MULTICAST_PPS,
	NS_M_TX_MULTICAST_PPS,
	NS_M_RX_BROADCAST_RATIO,
	NS_M_TX_BROADCAST_RATIO,
	NS_M_RX_MULTICAST_RATIO,
	NS_M_TX_MULTICAST_RATIO,
	NS_M_RX_AVG_FRAME_BYTES,
	NS_M_TX_AVG_FRAME_BYTES,
	NS_M_RX_ERRORS_PER_S,
	NS_M_TX_ERRORS_PER_S,
	NS_M_RX_ERROR_RATIO,
	NS_M_TX_ERROR_RATIO,
	NS_M_RX_DISCARDS_PER_S,
	NS_M_TX_DISCARDS_PER_S,
	NS_M_RX_UTILIZATION_PCT,
	NS_M_TX_UTILIZATION_PCT,
	NS_M_FRAMES_64_RATIO,
	NS_M_FRAMES_65_127_RATIO,
	NS_M_FRAMES_128_255_RATIO,
	NS_M_FRAMES_256_511_RATIO,
	NS_M_FRAMES_512_1023_RATIO,
	NS_M_FRAMES_1024_MAX_RATIO,
	NS_M_COUNT
};

struct ns_metrics {
	double value[NS_M_COUNT];
	bool valid[NS_M_COUNT];
};

/*
 * g may be NULL (all metrics invalid). speed_mbps is the link speed to relate
 * throughput to, or 0 when it is unknown or changed during the interval.
 */
void ns_metrics_compute(const struct ns_group *g, uint32_t speed_mbps,
			struct ns_metrics *out);
const char *ns_metric_name(enum ns_metric m);

#endif
