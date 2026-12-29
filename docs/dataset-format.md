# Dataset format, schema version 1

JSON Lines: one JSON object per line, UTF-8, terminated by `\n`. There is one
record per monitored interface and sampling cycle. Keys may be added within a
schema version; consumers should ignore unknown keys. Removing a key or changing
its meaning increases `schema_version`.

`null` means missing, unknown or invalid. It never stands for zero, and zero
never stands for an unknown value. NaN and Infinity do not occur.

Counters are unsigned 64-bit integers written in full. **Parsers that store
numbers as IEEE doubles, such as JavaScript or `jq` before 1.7, lose precision
beyond 2^53.**

## Record

| Key | Type | Meaning |
| --- | --- | --- |
| `schema_version` | integer | 1 |
| `boot_id` | string or null | kernel boot ID; monotonic times compare only within one |
| `session_id` | string | random, new at each daemon start |
| `sequence` | integer | sampling cycle, from 1; equal for all interfaces of a cycle |
| `timestamp` | string | UTC, start of sampling this interface, RFC 3339 with ms |
| `monotonic_ns` | integer | the same moment on `CLOCK_MONOTONIC` |
| `interface` | object | see below |
| `interval_ms` | number or null | actual time covered by the deltas from which the metrics are derived |
| `collection_ms` | number | time spent on sampling this interface |
| `skipped_deadlines` | integer | deadlines skipped since the start because of overruns |
| `backends` | object | `standard` and `extended`: status and timing |
| `counters` | object | `standard` and `extended`: raw values |
| `deltas` | object | same keys as `counters` |
| `delta_flags` | object | deltas that need attention |
| `metrics_source` | string or null | `standard` or `extended` |
| `metrics_profile` | string or null | matching hardware profile; its metrics may still come from `standard` |
| `metrics_scope` | string or null | what the metrics cover, see below |
| `metrics` | object | derived metrics; always the same keys |
| `valid` | boolean | true when `validity` is `ok` |
| `validity` | string | see below |
| `errors` | array | `backend`, `errno`, `message`; empty if none |

### `interface`

`name`, `ifindex`, `type` (ARPHRD number), `kind` (rtnetlink kind such as `dsa`,
`vlan`, `bridge`, `bond`), `driver`, `physical`, `admin_up`, `operstate`
(RFC 2863), `carrier`, `speed_mbps`, `duplex` (`full` or `half`), `mtu` and, if
enabled, `mac`. Absent interfaces have only a `name`.

`physical` is true for Ethernet interfaces backed by a device, including DSA
switch ports and paravirtual adapters.

### `backends`

`status` is `ok`, `error`, `unsupported` (the interface has no such statistics)
or `disabled` (by configuration). With `ok`, `read_ms` is the duration of the
read and `interval_ms` the time since the previous successful read.

### `counters`

`standard` holds the generic kernel statistics (`struct rtnl_link_stats64`
names), `extended` the statistics under the names chosen by the driver. The two
are separate name spaces: equal names need not mean the same. Names that a
driver reports repeatedly get the suffix `#<index>`, missing ones become
`unnamed`.

### `deltas` and `delta_flags`

A delta is the increase since the previous successful sample, or `null` when it
is not reliable. The per-second rate of any counter is
`delta / (backends.<group>.interval_ms / 1000)`.

`delta_flags` lists counters whose state is not plain "ok":

| Flag | Delta | Meaning |
| --- | --- | --- |
| `wrap` | valid | one wraparound of a counter of known width was resolved |
| `may_alias` | lower bound | the counter is so narrow that it could have wrapped unnoticed |
| `ambiguous` | null | a decrease that can be neither wrap nor reset for certain, a decreasing gauge, or a return from a run of zeros |
| `reset` | null | the counter, or another one of the same device, was reset |
| `implausible` | null | more than the link speed permits |
| `read_error` | null | the raw value is an error marker, not a reading |
| `no_baseline` | null | no usable previous value of this counter |

For statistics without a known meaning, an increase is reported as delta even
though the statistic might be a gauge.

### `metrics_scope`

| Value | Metrics describe |
| --- | --- |
| `port` | all traffic of a switch port, from hardware counters |
| `host_path` | a switch port without hardware profile: **possibly only traffic to and from the host CPU**, not traffic forwarded by the switch |
| `interface` | traffic of the interface as seen by its driver |

### `validity`

| Value | Meaning |
| --- | --- |
| `ok` | all available backends delivered data, deltas exist |
| `no_baseline` | first sample after a start, recreation or schema change |
| `discontinuity` | a reset, glitch or implausible change was detected |
| `backend_error` | at least one backend failed; the other one may be usable |
| `interface_absent` | the interface does not exist |

Records that are not valid can still contain usable parts. Single metrics can be
`null` in valid records.

## Metrics

Names, formulas and units are listed in
[counter-semantics.md](counter-semantics.md).

## Example

Abridged and wrapped; real records are single lines with all counters.

```json
{"schema_version":1,"boot_id":"2f0c...","session_id":"91ab...","sequence":1234,
 "timestamp":"2026-12-23T12:00:00.000Z","monotonic_ns":1234567890123,
 "interface":{"name":"lan0","ifindex":5,"type":1,"kind":"dsa","driver":"dsa",
  "physical":true,"admin_up":true,"operstate":"up","carrier":true,
  "speed_mbps":100,"duplex":"full","mtu":1500},
 "interval_ms":1001,"collection_ms":3.1,"skipped_deadlines":0,
 "backends":{"standard":{"status":"ok","read_ms":0.2,"interval_ms":1000.2},
  "extended":{"status":"ok","read_ms":2.8,"interval_ms":1001}},
 "counters":{"standard":{"rx_bytes":73211},
  "extended":{"in_good_octets":1250000000,"in_broadcasts":12500}},
 "deltas":{"standard":{"rx_bytes":120},
  "extended":{"in_good_octets":250000,"in_broadcasts":3}},
 "delta_flags":{"standard":{},"extended":{}},
 "metrics_source":"extended","metrics_profile":"mv88e6xxx","metrics_scope":"port",
 "metrics":{"rx_bps":1998001.998002,"rx_utilization_pct":1.998002},
 "valid":true,"validity":"ok","errors":[]}
```
