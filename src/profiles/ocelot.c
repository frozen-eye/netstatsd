/*
 * Counter profile for the Ocelot switch family: VSC7511 to VSC7514 and other
 * switches served by the same statistics code.
 *
 * Names and semantics follow drivers/net/ethernet/mscc/ocelot_stats.c. The
 * hardware counters have 32 bits, the driver accumulates them to 64 bits. After
 * a hardware reset it mistakes the decrease for a wrap and adds 2^32.
 */
#include "profiles.h"

#include <string.h>

#define CNT(name_, norm_, unit_, dir_, text_)                                \
	{ .raw = name_, .norm = NS_N_##norm_, .width = 64,                   \
	  .unit = NS_UNIT_##unit_, .direction = NS_DIR_##dir_,               \
	  .accum = NS_ACCUM_MONOTONIC, .semantics = text_ }
#define PRIO(prefix_, norm_, dir_, text_)                                    \
	CNT(prefix_ "0", norm_, FRAMES, dir_, text_ ", class 0"),            \
	CNT(prefix_ "1", norm_, FRAMES, dir_, text_ ", class 1"),            \
	CNT(prefix_ "2", norm_, FRAMES, dir_, text_ ", class 2"),            \
	CNT(prefix_ "3", norm_, FRAMES, dir_, text_ ", class 3"),            \
	CNT(prefix_ "4", norm_, FRAMES, dir_, text_ ", class 4"),            \
	CNT(prefix_ "5", norm_, FRAMES, dir_, text_ ", class 5"),            \
	CNT(prefix_ "6", norm_, FRAMES, dir_, text_ ", class 6"),            \
	CNT(prefix_ "7", norm_, FRAMES, dir_, text_ ", class 7")

static const struct ns_counter_desc descs[] = {
	/* DSA ports only. Software counters: traffic via the host CPU. */
	CNT("tx_packets", NONE, FRAMES, TX, "sent by the host CPU, not forwarded traffic"),
	CNT("tx_bytes", NONE, OCTETS, TX, "sent by the host CPU, not forwarded traffic"),
	CNT("rx_packets", NONE, FRAMES, RX, "delivered to the host CPU, not forwarded traffic"),
	CNT("rx_bytes", NONE, OCTETS, RX, "delivered to the host CPU, not forwarded traffic"),

	CNT("rx_octets", RX_OCTETS, OCTETS, RX, "received octets"),
	CNT("rx_unicast", RX_UCAST, FRAMES, RX, "unicast frames"),
	CNT("rx_multicast", RX_MCAST, FRAMES, RX, "multicast frames"),
	CNT("rx_broadcast", RX_BCAST, FRAMES, RX, "broadcast frames"),
	/* RMON (RFC 2819) error classes, mutually exclusive by definition. */
	CNT("rx_shorts", RX_ERRORS, FRAMES, RX, "undersize, valid FCS"),
	CNT("rx_fragments", RX_ERRORS, EVENTS, RX, "undersize, invalid FCS"),
	CNT("rx_jabbers", RX_ERRORS, FRAMES, RX, "oversize, invalid FCS"),
	CNT("rx_crc_align_errs", RX_ERRORS, FRAMES, RX, "FCS and alignment errors"),
	/* Overlap with the RMON classes is not established: not summed. */
	CNT("rx_sym_errs", NONE, EVENTS, RX, "symbol errors"),
	CNT("rx_frames_below_65_octets", HIST_64, FRAMES, RX, "64 octets"),
	CNT("rx_frames_65_to_127_octets", HIST_65_127, FRAMES, RX, "65 to 127 octets"),
	CNT("rx_frames_128_to_255_octets", HIST_128_255, FRAMES, RX, "128 to 255 octets"),
	CNT("rx_frames_256_to_511_octets", HIST_256_511, FRAMES, RX, "256 to 511 octets"),
	CNT("rx_frames_512_to_1023_octets", HIST_512_1023, FRAMES, RX, "512 to 1023 octets"),
	CNT("rx_frames_1024_to_1526_octets", HIST_1024_MAX, FRAMES, RX, "1024 to 1526 octets"),
	CNT("rx_frames_over_1526_octets", HIST_1024_MAX, FRAMES, RX, "1527 octets and more"),
	CNT("rx_pause", NONE, FRAMES, RX, "pause frames"),
	CNT("rx_control", NONE, FRAMES, RX, "MAC control frames"),
	CNT("rx_longs", RX_ERRORS, FRAMES, RX, "oversize, valid FCS"),
	CNT("rx_classified_drops", NONE, FRAMES, RX, "dropped by the classifier"),
	PRIO("rx_red_prio_", NONE, RX, "discarded by a policer"),
	PRIO("rx_yellow_prio_", NONE, RX, "received, marked yellow"),
	PRIO("rx_green_prio_", NONE, RX, "received, marked green"),

	CNT("tx_octets", TX_OCTETS, OCTETS, TX, "transmitted octets"),
	CNT("tx_unicast", TX_UCAST, FRAMES, TX, "unicast frames"),
	CNT("tx_multicast", TX_MCAST, FRAMES, TX, "multicast frames"),
	CNT("tx_broadcast", TX_BCAST, FRAMES, TX, "broadcast frames"),
	CNT("tx_collision", NONE, EVENTS, TX, "collisions"),
	CNT("tx_drops", TX_DISCARDS, FRAMES, TX, "dropped on transmission"),
	CNT("tx_pause", NONE, FRAMES, TX, "pause frames"),
	/* The histogram metrics are those of received frames. */
	CNT("tx_frames_below_65_octets", NONE, FRAMES, TX, "64 octets"),
	CNT("tx_frames_65_to_127_octets", NONE, FRAMES, TX, "65 to 127 octets"),
	CNT("tx_frames_128_255_octets", NONE, FRAMES, TX, "128 to 255 octets"),
	CNT("tx_frames_256_511_octets", NONE, FRAMES, TX, "256 to 511 octets"),
	CNT("tx_frames_512_1023_octets", NONE, FRAMES, TX, "512 to 1023 octets"),
	CNT("tx_frames_1024_1526_octets", NONE, FRAMES, TX, "1024 to 1526 octets"),
	CNT("tx_frames_over_1526_octets", NONE, FRAMES, TX, "1527 octets and more"),
	PRIO("tx_yellow_prio_", NONE, TX, "transmitted, marked yellow"),
	PRIO("tx_green_prio_", NONE, TX, "transmitted, marked green"),
	CNT("tx_aged", TX_DISCARDS, FRAMES, TX, "dropped due to frame aging"),

	CNT("drop_local", NONE, FRAMES, RX, "no destination port"),
	CNT("drop_tail", RX_DISCARDS, FRAMES, RX, "tail drop, lack of buffers"),
	PRIO("drop_yellow_prio_", RX_DISCARDS, RX, "queue system drop, marked yellow"),
	PRIO("drop_green_prio_", RX_DISCARDS, RX, "queue system drop, marked green"),
};

static bool match(const char *driver, const struct ns_schema *schema)
{
	return (!strcmp(driver, "ocelot-switch") || !strcmp(driver, "dsa")) &&
	       ns_schema_has(schema, "rx_octets") &&
	       ns_schema_has(schema, "rx_crc_align_errs") &&
	       ns_schema_has(schema, "rx_frames_below_65_octets") &&
	       ns_schema_has(schema, "drop_green_prio_7");
}

const struct ns_profile ns_profile_ocelot = {
	.name = "ocelot",
	.match = match,
	.desc = descs,
	.n_desc = sizeof(descs) / sizeof(descs[0]),
};
