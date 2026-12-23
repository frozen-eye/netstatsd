/*
 * Counter profile for ports of switches driven by the Linux DSA mv88e6xxx
 * driver.
 *
 * Widths are those of the hardware counter table in
 * drivers/net/dsa/mv88e6xxx/chip.c. The driver zero-extends narrow counters
 * and does not accumulate them, so they wrap at their hardware width.
 *
 * DSA user ports report the driver name "dsa" for every switch family, so the
 * profile is recognized by its characteristic set of statistic names.
 */
#include "profiles.h"

#include <string.h>

#define CNT(name_, norm_, width_, unit_, dir_, text_)                        \
	{ .raw = name_, .norm = NS_N_##norm_, .width = width_,               \
	  .unit = NS_UNIT_##unit_, .direction = NS_DIR_##dir_,               \
	  .accum = NS_ACCUM_MONOTONIC, .semantics = text_ }

static const struct ns_counter_desc descs[] = {
	/* Software counters of the DSA core: traffic via the host CPU only. */
	CNT("tx_packets", NONE, 64, FRAMES, TX, "sent by the host CPU, not forwarded traffic"),
	CNT("tx_bytes", NONE, 64, OCTETS, TX, "sent by the host CPU, not forwarded traffic"),
	CNT("rx_packets", NONE, 64, FRAMES, RX, "delivered to the host CPU, not forwarded traffic"),
	CNT("rx_bytes", NONE, 64, OCTETS, RX, "delivered to the host CPU, not forwarded traffic"),

	CNT("in_good_octets", RX_OCTETS, 64, OCTETS, RX, "octets of good frames, including FCS"),
	CNT("in_bad_octets", NONE, 32, OCTETS, RX, "octets of bad frames, including FCS"),
	CNT("in_unicast", RX_UCAST, 32, FRAMES, RX, "good unicast frames"),
	CNT("in_broadcasts", RX_BCAST, 32, FRAMES, RX, "good broadcast frames"),
	CNT("in_multicasts", RX_MCAST, 32, FRAMES, RX, "good multicast frames"),
	CNT("in_pause", NONE, 32, FRAMES, RX, "good flow control frames"),
	/* The five RMON (RFC 2819) error classes are mutually exclusive. */
	CNT("in_undersize", RX_ERRORS, 32, FRAMES, RX, "shorter than 64 octets, valid FCS"),
	CNT("in_fragments", RX_ERRORS, 32, EVENTS, RX, "shorter than 64 octets, invalid FCS"),
	CNT("in_oversize", RX_ERRORS, 32, FRAMES, RX, "longer than the maximum size, valid FCS"),
	CNT("in_jabber", RX_ERRORS, 32, FRAMES, RX, "longer than the maximum size, invalid FCS"),
	/* Overlap with the RMON classes is not established: not summed. */
	CNT("in_rx_error", NONE, 32, EVENTS, RX, "receive error signalled by the PHY"),
	CNT("in_fcs_error", RX_ERRORS, 32, FRAMES, RX, "valid size, invalid FCS"),
	CNT("out_octets", TX_OCTETS, 64, OCTETS, TX, "octets of transmitted frames, including FCS"),
	CNT("out_unicast", TX_UCAST, 32, FRAMES, TX, "unicast frames"),
	CNT("out_broadcasts", TX_BCAST, 32, FRAMES, TX, "broadcast frames"),
	CNT("out_multicasts", TX_MCAST, 32, FRAMES, TX, "multicast frames"),
	CNT("out_pause", NONE, 32, FRAMES, TX, "flow control frames"),
	CNT("excessive", NONE, 32, EVENTS, TX, "excessive collisions or deferral"),
	CNT("collisions", NONE, 32, EVENTS, TX, "collision events"),
	CNT("deferred", NONE, 32, EVENTS, TX, "transmissions delayed by a busy medium"),
	CNT("single", NONE, 32, EVENTS, TX, "frames sent after exactly one collision"),
	CNT("multiple", NONE, 32, EVENTS, TX, "frames sent after more than one collision"),
	CNT("out_fcs_error", TX_ERRORS, 32, FRAMES, TX, "transmitted with an invalid FCS"),
	CNT("late", NONE, 32, EVENTS, TX, "late collisions"),

	/* RX only or RX+TX, depending on switch family and kernel version. */
	CNT("hist_64bytes", HIST_64, 32, FRAMES, UNKNOWN, "64 octets"),
	CNT("hist_65_127bytes", HIST_65_127, 32, FRAMES, UNKNOWN, "65 to 127 octets"),
	CNT("hist_128_255bytes", HIST_128_255, 32, FRAMES, UNKNOWN, "128 to 255 octets"),
	CNT("hist_256_511bytes", HIST_256_511, 32, FRAMES, UNKNOWN, "256 to 511 octets"),
	CNT("hist_512_1023bytes", HIST_512_1023, 32, FRAMES, UNKNOWN, "512 to 1023 octets"),
	CNT("hist_1024_max_bytes", HIST_1024_MAX, 32, FRAMES, UNKNOWN, "1024 octets and more"),

	CNT("sw_in_discards", RX_DISCARDS, 32, FRAMES, RX, "discarded on ingress, lack of buffers"),
	CNT("sw_in_filtered", NONE, 16, FRAMES, RX, "filtered on ingress by policy"),
	CNT("sw_out_filtered", NONE, 16, FRAMES, TX, "filtered on egress by policy"),

	/* Software counters of the driver. */
	CNT("atu_member_violation", NONE, 64, EVENTS, RX, "address table member violations"),
	CNT("atu_miss_violation", NONE, 64, EVENTS, RX, "address table miss violations"),
	CNT("atu_full_violation", NONE, 64, EVENTS, RX, "address table full violations"),
	CNT("vtu_member_violation", NONE, 64, EVENTS, RX, "VLAN table member violations"),
	CNT("vtu_miss_violation", NONE, 64, EVENTS, RX, "VLAN table miss violations"),
};

static bool match(const char *driver, const struct ns_schema *schema)
{
	return !strcmp(driver, "dsa") &&
	       ns_schema_has(schema, "in_good_octets") &&
	       ns_schema_has(schema, "in_fcs_error") &&
	       ns_schema_has(schema, "out_octets") &&
	       ns_schema_has(schema, "hist_1024_max_bytes");
}

const struct ns_profile ns_profile_mv88e6xxx = {
	.name = "mv88e6xxx",
	.match = match,
	.desc = descs,
	.n_desc = sizeof(descs) / sizeof(descs[0]),
};
