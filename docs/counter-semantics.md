# Counter semantics

## Sources

**Standard** counters are the members of `struct rtnl_link_stats64`, described in
the kernel's `if_link.h`. Their interface is 64 bits wide, but drivers may feed
them from narrower counters, for example `unsigned long` on 32-bit systems. The
width is therefore treated as unverified: a decrease is a reset, never a wrap.

**Extended** counters are whatever the driver reports to `ETHTOOL_GSTATS`. The
ioctl returns 64-bit values, which says nothing about the width of the counter.
They have no meaning to netstatsd unless a profile supplies it.

The two groups are never combined, and equal names do not imply equal meaning.

### Hardware switch ports

For DSA user ports, whether the standard counters include traffic forwarded
between ports in hardware depends on the driver. In mainline, mv88e6xxx does not
implement the respective callback, so that `rx_bytes` and friends cover **only
frames exchanged with the host CPU**. The metrics of such ports must come from
extended counters. Without a matching profile, `metrics_scope` is `host_path`.
The Ocelot and SparX-5 drivers do feed the standard counters from hardware, but
from a cache refreshed every 2 s and 1 s respectively.

## Processing rules

Let `prev` and `cur` be consecutive raw values and `max` the largest plausible
increment.

| Case | Result |
| --- | --- |
| value is 2^64 - 1, or exceeds the counter width | `read_error`; not used as baseline |
| `cur >= prev`, increment within `max` | valid |
| `cur >= prev`, increment beyond `max` | `implausible` |
| `cur < prev`, meaning unknown | `ambiguous`, for this counter only |
| `cur < prev`, 64-bit or unverified width | `reset` |
| `cur < prev`, narrower, `max` unknown or a full turn possible | `ambiguous` |
| `cur < prev`, narrower, increment modulo width within `max` | `wrap`, valid |
| `cur < prev`, narrower, otherwise | `reset` |

- A `reset` invalidates all deltas of the same backend and sample. Counters that
  have already passed their old value would otherwise look correct.
- A counter that drops to zero and later returns to at least its old value is
  not credited with the jump. Some drivers report zeros without an error when a
  hardware snapshot fails.
- A valid delta of a narrow counter is flagged `may_alias` when a full turn fits
  into the interval. That is the normal case for 16-bit frame counters at
  100 Mb/s and one second. A delta of zero is not flagged.

`max` follows from the link speed `S` in bit/s and the elapsed time `t`:
`1.1 x S x (t + 2 s)`, divided by 8 bits per octet, 672 bits per frame (minimum
frame, preamble and gap) or 168 bits per event. The two seconds allow for
drivers that publish cached statistics in steps. When the speed changed, the
higher one counts. The bound applies only to physical ports, not to paravirtual
adapters, whose nominal speed limits nothing. It can be switched off with
`plausibility_check = false`; narrow counters then cannot be unwrapped either.

What remains undetectable: a reset of a narrow counter that looks exactly like a
plausible wrap while no other counter reveals it, and a reset after which every
counter exceeds its previous value within one interval.

## Metric inputs

| Input | Standard | Profile mv88e6xxx | Profile ocelot |
| --- | --- | --- | --- |
| rx_octets | `rx_bytes` (usually without FCS) | `in_good_octets` (with FCS) | `rx_octets` |
| tx_octets | `tx_bytes` (usually without FCS) | `out_octets` (with FCS) | `tx_octets` |
| rx_frames | `rx_packets` | `in_unicast + in_broadcasts + in_multicasts` | `rx_unicast + rx_broadcast + rx_multicast` |
| tx_frames | `tx_packets` | `out_unicast + out_broadcasts + out_multicasts` | `tx_unicast + tx_broadcast + tx_multicast` |
| rx_broadcast | - | `in_broadcasts` | `rx_broadcast` |
| tx_broadcast | - | `out_broadcasts` | `tx_broadcast` |
| rx_multicast | `multicast` | `in_multicasts` | `rx_multicast` |
| tx_multicast | - | `out_multicasts` | `tx_multicast` |
| rx_errors | `rx_errors` | `in_undersize + in_fragments + in_oversize + in_jabber + in_fcs_error` | `rx_shorts + rx_fragments + rx_longs + rx_jabbers + rx_crc_align_errs` |
| tx_errors | `tx_errors` | `out_fcs_error` | - |
| rx_discards | `rx_dropped` | `sw_in_discards` | `drop_tail + drop_yellow_prio_* + drop_green_prio_*` |
| tx_discards | `tx_dropped` | - | `tx_drops + tx_aged` |
| hist_* | - | `hist_*` | `rx_frames_*_octets` |

The profile sparx5 uses the standard column.

The five error classes of mv88e6xxx and ocelot are mutually exclusive by their
RMON definition (RFC 2819). Whether `in_rx_error` or `rx_sym_errs` overlap with
them is not established, so they are not included. Values of different sources, and in
particular octets with and without FCS, should not be compared directly.

An interface has one source for all metrics: the extended counters if a profile
other than sparx5 matches, otherwise the standard ones. It does not change when a backend fails
temporarily.

## Formulas

`d(x)` is the valid delta of input `x`, `t` the elapsed time of its backend in
seconds. A metric is `null` when an input is missing or invalid, or a
denominator is zero.

| Metric | Unit | Formula |
| --- | --- | --- |
| `rx_bytes_per_s`, `tx_bytes_per_s` | octets/s | `d(octets) / t` |
| `rx_bps`, `tx_bps` | bit/s | `8 x d(octets) / t` |
| `rx_pps`, `tx_pps` | frames/s | `d(frames) / t` |
| `rx_broadcast_pps`, `tx_broadcast_pps` | frames/s | `d(broadcast) / t` |
| `rx_multicast_pps`, `tx_multicast_pps` | frames/s | `d(multicast) / t` |
| `*_broadcast_ratio` | 0 to 1 | `d(broadcast) / d(frames)` |
| `*_multicast_ratio` | 0 to 1 | `d(multicast) / d(frames)` |
| `*_avg_frame_bytes` | octets | `d(octets) / d(frames)` |
| `*_errors_per_s` | events/s | `d(errors) / t` |
| `*_error_ratio` | 0 to 1 | `d(errors) / (d(frames) + d(errors))` |
| `*_discards_per_s` | frames/s | `d(discards) / t` |
| `*_utilization_pct` | % | `100 x bps / speed` |
| `frames_*_ratio` | 0 to 1 | `d(hist_x) / sum of all d(hist)` |

Notes:

- `rx_multicast_ratio` is `null` for standard counters. The kernel documents
  that `multicast` may be counted at another point than `rx_packets`.
- Utilization is an estimate. It leaves out preamble and inter-frame gap (20
  octets per frame), so that a link saturated with minimum-size frames shows
  about 76%, or less if the octets exclude the FCS. It requires a known speed
  that did not change during the interval, and is given for physical ports and
  bonds only. On half-duplex links both directions share the medium.
- The direction covered by the mv88e6xxx size histogram depends on the switch
  family and the kernel version: received frames only, or both directions. The
  ratios are meaningful either way, but must not be taken for RX values.

## Profile mv88e6xxx

Selected when the driver is `dsa` and the characteristic statistic names are
present. The widths were taken from the counter table of the mainline kernel
driver (`drivers/net/dsa/mv88e6xxx/chip.c`), which does not extend narrow
counters:

- 64 bits: `in_good_octets`, `out_octets`
- 16 bits: `sw_in_filtered`, `sw_out_filtered`
- 32 bits: all other hardware counters
- 64 bits, in software: `rx_*`, `tx_*` (host CPU traffic), `atu_*`, `vtu_*`

A failed register read appears as 2^64 - 1 or as zero, a failed snapshot as zero
in all hardware counters; the ioctl succeeds in each case. The rules above
handle these.

## Profile ocelot

For VSC7511 to VSC7514. Selected when the driver is `ocelot-switch` (VSC7514,
switchdev) or `dsa` (VSC7512) and the characteristic statistic names are
present. Other switches served by the same kernel code match as well. Names and
semantics were taken from `drivers/net/ethernet/mscc/ocelot_stats.c`.

- All counters are 64 bits wide: the driver accumulates the 32-bit hardware
  counters. When the hardware is reset, the driver takes the decrease for a
  wrap and adds 2^32. The plausibility check catches this in most counters, but
  not if the old value was close to a wrap or the link is very fast.
- `rx_discards` covers drops in the queue system. Frames without a destination
  (`drop_local`) and policer drops (`rx_red_prio_*`) are intended behaviour and
  not included, whereas the driver adds them to the standard `rx_dropped`.
- The histogram metrics cover received frames only. `frames_1024_max_ratio`
  includes `rx_frames_over_1526_octets`.
- Not established by the driver source: whether `rx_octets` includes the FCS and
  the octets of bad frames.
- On switches with frame preemption, frames of the preemptible MAC are counted
  separately and are not part of `ethtool -S`.

## Profile sparx5

For VSC7546, VSC7549, VSC7552, VSC7556 and VSC7558. Selected when the driver is
`sparx5-switch` and the characteristic statistic names are present. Names and
semantics were taken from
`drivers/net/ethernet/microchip/sparx5/sparx5_ethtool.c`.

- All extended counters are 64 bits wide, accumulated by the driver as above.
- `ethtool -S` lacks the counters of good octets, unicast, broadcast, multicast
  and frame sizes. The kernel offers them only through ethtool netlink, which
  netstatsd does not use. Metrics therefore come from the standard counters,
  which this driver feeds from the port hardware: `metrics_source` is
  `standard`, `metrics_scope` is `port`. Broadcast, TX multicast and histogram
  metrics are `null`.
- The driver refreshes these standard counters once per second. At intervals of
  about one second or less, rates fluctuate; use several seconds.

`netstatsd --list-stats` shows the mapping in effect for each counter.
