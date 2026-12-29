# Hardware validation

**Status: not performed.** The procedure below has not been executed on physical
switch hardware. Everything stated about the mv88e6xxx, ocelot and sparx5
drivers elsewhere is derived from their source code. Record results in the table
at the end.

## Reference platform

TI AM3352 (ARM Cortex-A8, 1 GHz), 512 MB RAM, armhf, Debian 13, Linux 6.18.x,
Marvell 88E6097/88E6097F with the DSA driver mv88e6xxx, eight Fast Ethernet
ports `lan0` to `lan7`, eMMC. Any other platform can be validated alike.

Needed: the stripped armhf binary, `ethtool`, `iproute2`, `iperf3` or a traffic
generator, two hosts connected to two ports.

## 1. Discovery

```sh
uname -a; ethtool -i lan0
./netstatsd --list-interfaces
ip -d link
./netstatsd --list-stats --interfaces lan0 > stats.txt
ethtool -S lan0
```

- [ ] Names, state, speed and duplex agree with `ip` and `ethtool`.
- [ ] Every name of `ethtool -S` is listed, and the profile is `mv88e6xxx`.
- [ ] No hardware counter lacks a description. Report names that do.
- [ ] The same works as an unprivileged user.

## 2. Values and semantics

With idle ports, compare all counters with `ethtool -S` and `ip -s link` taken
immediately before and after `netstatsd --once`. Each value must lie in between.

Then send a known load between two ports **through the switch**, not to the CPU,
for example 100000 frames of 512 octets:

- [ ] `in_unicast` and `in_good_octets` increase by the number of frames and by
      frames x size. Verify that the size includes the FCS.
- [ ] `standard.rx_packets` does not increase (forwarded in hardware).
- [ ] The histogram class matches. Determine whether it counts RX only or RX+TX:
      send in one direction and compare both ports.
- [ ] Broadcast and multicast frames are counted in their classes.
- [ ] Oversized frames, and frames with a bad FCS if the generator can send
      them, increase exactly one error class each. Note `in_rx_error`.

For the profile ocelot, use `rx_unicast` and `rx_octets` instead, and also:

- [ ] Determine whether `rx_octets` includes the FCS and bad frames.
- [ ] A frame with a bad FCS increases `rx_crc_align_errs`, but neither
      `rx_unicast` nor another error class.
- [ ] Congestion increases either `drop_tail` or a `drop_*_prio_*` counter, not
      both.

For the profile sparx5, use the standard counters: `standard.rx_packets` must
increase by the number of frames forwarded in hardware.

## 3. Rates

Run `iperf3` through the switch at 10, 50 and 95 Mb/s:

- [ ] `rx_bps` of the ingress and `tx_bps` of the egress port agree with the
      layer 2 rate within 2%.
- [ ] No record shows `implausible` or `may_alias` other than for the 16-bit
      `sw_*_filtered` counters.
- [ ] A 32-bit counter wraparound is resolved: `out_unicast` at full rate with
      64-octet frames wraps after about 8 hours.

## 4. Link state and lifecycle

- [ ] Unplug and replug a cable: `carrier`, `operstate`, `speed_mbps`.
- [ ] Force 10 Mb/s and half duplex at the peer.
- [ ] A port that is down is still reported, without errors.
- [ ] Unbind and bind the switch driver: records turn `interface_absent`, then
      `no_baseline`, and no spike appears afterwards.

## 5. Cost

Each extended read involves one snapshot and some 30 register reads over
MDIO/SMI, each with busy polling under the driver's register lock. This is
expected to be the dominant cost, not the daemon itself. Time spent in the
kernel is included in the process CPU time only when the driver busy-waits.

```sh
./netstatsd --benchmark --cycles 300 --interfaces 'lan*'
./netstatsd --benchmark --cycles 300 --interfaces 'lan*' --config no-ethtool.conf
```

| Target | Limit | How |
| --- | --- | --- |
| CPU | < 2% of one core at 1 s | benchmark; also `top` for the MDIO worker and interrupts |
| RSS | < 5 MiB | benchmark, `VmHWM` in `/proc/PID/status` |
| Executable | < 200 KiB | `ls -l` after `strip` |
| Growth | none over 24 h | `VmRSS` hourly, `du` of the dataset directory |
| Overruns | none | benchmark, `skipped_deadlines` |

If the CPU target is missed, compare the two benchmark runs. Then increase the
interval or restrict the interfaces.

## 6. Regressions

Repeat each measurement with the daemon stopped, running at 1000 ms, and running
at 100 ms as a stress case:

- [ ] Forwarding throughput and loss between ports, all sizes from 64 to 1518.
- [ ] Round-trip time and jitter to the management address under load.
- [ ] STP: no topology changes in a stable ring; reconvergence time unchanged.
- [ ] LAG: failover time unchanged.
- [ ] Time from cable event to `ip monitor link` unchanged. PHY polling shares
      the MDIO bus with the statistics.

## 7. Storage

- [ ] Writes per day to the eMMC (`/sys/block/mmcblk0/stat`) at the intended
      settings, compared with the endurance of the device.
- [ ] Power cut while writing: the next start repairs the file and continues.
- [ ] Filesystem full: the daemon keeps running and recovers.

## Results

| Date | Platform, kernel | Version | Section | Result, notes |
| --- | --- | --- | --- | --- |
| | | | | |
