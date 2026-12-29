/*
 * Counter profile for the SparX-5 switch family: VSC7546, VSC7549, VSC7552,
 * VSC7556 and VSC7558.
 *
 * Names and semantics follow
 * drivers/net/ethernet/microchip/sparx5/sparx5_ethtool.c. The driver
 * accumulates the 32-bit hardware counters to 64 bits.
 *
 * The extended statistics lack the counters of good octets and frames. The
 * driver feeds the standard statistics from them, so the metrics are derived
 * from there.
 */
#include "profiles.h"

#include <string.h>

#define CNT(name_, unit_, dir_, text_)                                       \
	{ .raw = name_, .norm = NS_N_NONE, .width = 64,                      \
	  .unit = NS_UNIT_##unit_, .direction = NS_DIR_##dir_,               \
	  .accum = NS_ACCUM_MONOTONIC, .semantics = text_ }
#define PRIO(prefix_, dir_, text_)                                           \
	CNT(prefix_ "0", FRAMES, dir_, text_ ", class 0"),                   \
	CNT(prefix_ "1", FRAMES, dir_, text_ ", class 1"),                   \
	CNT(prefix_ "2", FRAMES, dir_, text_ ", class 2"),                   \
	CNT(prefix_ "3", FRAMES, dir_, text_ ", class 3"),                   \
	CNT(prefix_ "4", FRAMES, dir_, text_ ", class 4"),                   \
	CNT(prefix_ "5", FRAMES, dir_, text_ ", class 5"),                   \
	CNT(prefix_ "6", FRAMES, dir_, text_ ", class 6"),                   \
	CNT(prefix_ "7", FRAMES, dir_, text_ ", class 7")

static const struct ns_counter_desc descs[] = {
	CNT("mm_rx_assembly_err_cnt", EVENTS, RX, "MAC merge: reassembly errors"),
	CNT("mm_rx_assembly_ok_cnt", FRAMES, RX, "MAC merge: reassembled frames"),
	CNT("mm_rx_merge_frag_cnt", EVENTS, RX, "MAC merge: fragments received"),
	CNT("mm_rx_smd_err_cnt", EVENTS, RX, "MAC merge: invalid start delimiter"),
	CNT("mm_tx_pfragment_cnt", EVENTS, TX, "MAC merge: fragments sent"),
	CNT("rx_bad_bytes_cnt", OCTETS, RX, "octets of bad frames"),
	CNT("pmac_rx_bad_bytes_cnt", OCTETS, RX, "octets of bad frames, preemptible MAC"),
	CNT("rx_in_bytes_cnt", OCTETS, RX, "octets received by the MAC"),
	CNT("rx_ipg_shrink_cnt", EVENTS, RX, "inter-packet gap too short"),
	CNT("rx_sync_lost_err_cnt", EVENTS, RX, "synchronization lost"),
	CNT("rx_tagged_frms_cnt", FRAMES, RX, "VLAN tagged frames"),
	CNT("rx_untagged_frms_cnt", FRAMES, RX, "untagged frames"),
	CNT("tx_out_bytes_cnt", OCTETS, TX, "octets sent by the MAC"),
	CNT("tx_tagged_frms_cnt", FRAMES, TX, "VLAN tagged frames"),
	CNT("tx_untagged_frms_cnt", FRAMES, TX, "untagged frames"),
	CNT("rx_hih_cksm_err_cnt", EVENTS, RX, "host header checksum errors"),
	CNT("pmac_rx_hih_cksm_err_cnt", EVENTS, RX, "host header checksum errors, preemptible MAC"),
	CNT("rx_xgmii_prot_err_cnt", EVENTS, RX, "XGMII protocol errors"),
	CNT("pmac_rx_xgmii_prot_err_cnt", EVENTS, RX, "XGMII protocol errors, preemptible MAC"),
	CNT("rx_port_policer_drop", FRAMES, RX, "discarded by the port policer"),
	PRIO("rx_fwd_green_p", RX, "forwarded, marked green"),
	PRIO("rx_fwd_yellow_p", RX, "forwarded, marked yellow"),
	PRIO("rx_port_drop_green_p", RX, "dropped on ingress, marked green"),
	PRIO("rx_port_drop_yellow_p", RX, "dropped on ingress, marked yellow"),
	PRIO("tx_port_green_p", TX, "transmitted, marked green"),
	PRIO("tx_port_yellow_p", TX, "transmitted, marked yellow"),
	CNT("rx_local_drop", FRAMES, RX, "local drops on ingress"),
	CNT("tx_local_drop", FRAMES, TX, "local drops on egress"),
};

static bool match(const char *driver, const struct ns_schema *schema)
{
	return !strcmp(driver, "sparx5-switch") &&
	       ns_schema_has(schema, "rx_in_bytes_cnt") &&
	       ns_schema_has(schema, "rx_port_policer_drop") &&
	       ns_schema_has(schema, "tx_local_drop");
}

const struct ns_profile ns_profile_sparx5 = {
	.name = "sparx5",
	.match = match,
	.desc = descs,
	.n_desc = sizeof(descs) / sizeof(descs[0]),
	.standard_metrics = true,
};
