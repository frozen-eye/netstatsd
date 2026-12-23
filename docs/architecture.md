# Architecture

One process, one thread, one loop:

```
             rtnetlink            ethtool ioctl
                 |                      |
          ns_link_source          ns_ext_source        backends/
                 \                      /
                  v                    v
 scheduler --->  collector (interface table, sampling)  core/collector.c
                       |
                       v
                 counter groups: deltas, validity       core/counters.c
                       |            ^
                       v            | widths, meaning
                 derived metrics    profiles            core/metrics.c, profiles/
                       |
                       v
                 ns_output: JSON Lines                  output/jsonl.c
                       |
                       v
                 ns_sink: stdout | rotating files       output/
```

| Component | Knows about | Does not know about |
| --- | --- | --- |
| Sources (`source.h`) | kernel interfaces | deltas, output |
| Collector (`collector.h`) | interfaces, sampling order | kernel interfaces, formats |
| Counters (`counters.h`) | widths, plausibility | where values come from |
| Metrics (`metrics.h`) | normalized inputs | counter names, drivers |
| Profiles (`profile.h`) | statistic names of one driver | everything else |
| Output (`output.h`) | samples | switch or controller types |

The interfaces are plain tables of function pointers. The tests use them to
substitute mock sources and a mock clock.

## Sampling

Deadlines are computed on `CLOCK_MONOTONIC` as start + n × interval. Interfaces
are polled one after the other, and a cycle never overlaps the next one. When a
cycle runs past its successor's deadline, the missed deadlines are counted
(`skipped_deadlines`) and skipped, never replayed.

For each interface and cycle:

1. `RTM_GETLINK` for that ifindex: metadata and generic statistics.
2. Link speed, duplex and driver by ethtool, only after a change notification, a
   carrier change, or 30 seconds.
3. Extended statistics. Their number is checked every time; the names are read
   again after a notification or 60 seconds.

Each backend has its own timestamp and elapsed time, so that a slow backend does
not distort the rates of the other one. Memory is allocated when interfaces or
statistics change, not per sample.

## Interface tracking

An interface is identified by name and ifindex. Change notifications are drained
at the start of each cycle. A deleted and recreated interface is recognized even
if both happened between two cycles and the ifindex was reused. If the kernel
reports lost notifications, all baselines are discarded, because a recreation
could have been missed. Renaming counts as removal plus creation.

Interfaces configured by exact name are reported in every cycle, as absent if
necessary. Those found by pattern or automatic discovery disappear from the
dataset when they are removed.

## Failures

A failing backend yields a record with an error and does not affect the other
backend, other interfaces, or the process. The last good sample stays the
baseline: the first delta after a recovery covers the whole gap, and so does its
interval. Log messages of recurring failures are limited to one per minute.

Storage failures are never fatal. See below.

## Storage

Records are collected in a 128 KiB buffer and written when it is full, at the
flush interval, and on shutdown. `fsync()` is not used.

- Files rotate at record boundaries, before the size limit is exceeded.
- File count and total budget are enforced before a rotated file is added, and
  at startup, by deleting the oldest rotated files. Only files named
  `netstatsd.jsonl[.N]` are ever touched.
- A partial write is rolled back and retried as a whole.
- With too little free space or any other error, writing is retried about every
  second. Records that no longer fit into the buffer are dropped and counted.
- An incomplete last record, for example after a power failure, is removed when
  the file is opened.
- The directory is locked, so that two processes cannot corrupt the files.

`/run/netstatsd` is created by the service unit for RAM-backed datasets. The
daemon itself keeps no other runtime state.

## Read-only guarantee

The only netlink request sent is `RTM_GETLINK`. The only ethtool commands issued
are `GDRVINFO`, `GLINKSETTINGS`, `GSSET_INFO`, `GSTRINGS` and `GSTATS`. The
kernel permits all of them without privileges.

Reading statistics is not free of side effects on timing, though: the driver may
have to fetch them over a slow management bus while holding a lock. See
[hardware-validation.md](hardware-validation.md).

## Adding things

- **Hardware profile**: add a file to `src/profiles/`, list it in `profiles.h`
  and `src/core/profile.c`. State only widths and semantics that were verified.
- **Output format**: implement `struct ns_output`; reuse the sinks.
- **Transport**: implement `struct ns_sink`.
- **Statistics source**: implement `struct ns_ext_source`. A third concurrent
  source needs another counter group in `struct ns_iface`.
