/*
 * struct rtnl_link_stats64 in member order. The interface is 64 bits wide, but
 * the backing counter may be narrower (for example unsigned long on 32-bit
 * systems), so the width is left unverified and no wraparound is assumed.
 */
#include "netstatsd/profile.h"

#define STD(name_, norm_, unit_, dir_, text_)                                \
	{ .raw = name_, .norm = NS_N_##norm_, .width = 0,                    \
	  .unit = NS_UNIT_##unit_, .direction = NS_DIR_##dir_,               \
	  .accum = NS_ACCUM_MONOTONIC, .semantics = text_ }

const struct ns_counter_desc ns_standard_desc[] = {
	STD("rx_packets", RX_FRAMES, FRAMES, RX, "good packets received by the interface"),
	STD("tx_packets", TX_FRAMES, FRAMES, TX, "packets successfully transmitted"),
	STD("rx_bytes", RX_OCTETS, OCTETS, RX, "good received bytes, normally without FCS"),
	STD("tx_bytes", TX_OCTETS, OCTETS, TX, "good transmitted bytes, normally without FCS"),
	STD("rx_errors", RX_ERRORS, EVENTS, RX, "total bad packets received"),
	STD("tx_errors", TX_ERRORS, EVENTS, TX, "total transmit problems"),
	STD("rx_dropped", RX_DISCARDS, UNKNOWN, RX, "received but not processed by the host"),
	STD("tx_dropped", TX_DISCARDS, UNKNOWN, TX, "dropped on their way to transmission"),
	STD("multicast", RX_MCAST_DEVICE, FRAMES, RX, "multicast packets, commonly counted at device level"),
	STD("collisions", NONE, EVENTS, TX, "collisions during transmission"),
	STD("rx_length_errors", NONE, EVENTS, RX, "dropped due to invalid length"),
	STD("rx_over_errors", NONE, EVENTS, RX, "receiver FIFO overflow events"),
	STD("rx_crc_errors", NONE, EVENTS, RX, "received with a CRC error"),
	STD("rx_frame_errors", NONE, EVENTS, RX, "frame alignment errors"),
	STD("rx_fifo_errors", NONE, EVENTS, RX, "receiver FIFO errors"),
	STD("rx_missed_errors", NONE, EVENTS, RX, "missed by the host, lack of buffers"),
	STD("tx_aborted_errors", NONE, EVENTS, TX, "aborted transmissions"),
	STD("tx_carrier_errors", NONE, EVENTS, TX, "carrier loss during transmission"),
	STD("tx_fifo_errors", NONE, EVENTS, TX, "transmit FIFO underrun or underflow"),
	STD("tx_heartbeat_errors", NONE, EVENTS, TX, "heartbeat (SQE test) errors"),
	STD("tx_window_errors", NONE, EVENTS, TX, "late collisions"),
	STD("rx_compressed", NONE, FRAMES, RX, "compressed packets received"),
	STD("tx_compressed", NONE, FRAMES, TX, "compressed packets transmitted"),
	STD("rx_nohandler", NONE, FRAMES, RX, "dropped on an inactive device"),
	STD("rx_otherhost_dropped", NONE, FRAMES, RX, "dropped, destination MAC mismatch"),
};
const uint32_t ns_standard_count =
	sizeof(ns_standard_desc) / sizeof(ns_standard_desc[0]);
