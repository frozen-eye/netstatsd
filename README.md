# netstatsd

A small, read-only Linux daemon that samples network interface statistics,
driver-specific hardware counters and link state, and turns them into a
documented JSON Lines dataset. It is meant for managed switches, industrial and
embedded devices, appliances and servers alike, and does not depend on any
particular hardware.

- Generic statistics by rtnetlink, extended statistics by the ethtool ioctl.
- Safe counter deltas: wraparound, resets, failed hardware reads and recreated
  interfaces never show up as traffic.
- Derived metrics (rates, ratios, utilization) with explicit validity.
- Bounded storage with rotation, suitable for flash-based systems.
- One process, one thread, no dependencies beyond the C library, no privileges.

It never changes network configuration, captures packets, or accesses hardware
registers itself. See [docs/architecture.md](docs/architecture.md).

## Build

Requirements: a C11 compiler (GCC or Clang), CMake 3.16 or later, Linux UAPI
headers 4.6 or later. Python 3 is used by the integration tests only.

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure -j4
```

The default build type is `Release`; use `-DCMAKE_BUILD_TYPE=Debug` for
debugging. Further options:

| Option | Effect |
| --- | --- |
| `-DNETSTATSD_ASAN=ON` | AddressSanitizer |
| `-DNETSTATSD_UBSAN=ON` | UndefinedBehaviorSanitizer |
| `-DNETSTATSD_WERROR=ON` | treat warnings as errors |
| `-DBUILD_TESTING=OFF` | do not build the tests |

### Cross-compilation

Toolchain files for Debian/Ubuntu cross compilers are provided:

```sh
sudo apt install gcc-arm-linux-gnueabihf      # or gcc-aarch64-linux-gnu
cmake -S . -B build-armhf -DCMAKE_TOOLCHAIN_FILE=cmake/arm-linux-gnueabihf.cmake
cmake --build build-armhf
arm-linux-gnueabihf-strip build-armhf/netstatsd
```

The C library of the build system must not be newer than that of the target.
Build with a toolchain or sysroot (`-DCMAKE_SYSROOT=...`) of the target's
release, or link statically with `-DCMAKE_EXE_LINKER_FLAGS=-static`.

To run the tests under QEMU user-mode emulation (`qemu-user-static`), add:

```sh
-DCMAKE_CROSSCOMPILING_EMULATOR="/usr/bin/qemu-arm-static;-L;/usr/arm-linux-gnueabihf"
```

QEMU user mode does not implement the ethtool ioctl, so the extended statistics
backend is not covered that way.

## Usage

```sh
netstatsd --list-interfaces                 # what is there
netstatsd --list-stats --interfaces lan0    # counters, values, known semantics
netstatsd --once                            # one sample as JSON Lines
netstatsd --stdout --interfaces 'lan*'      # continuous sampling
netstatsd --output-dir /var/lib/netstatsd --max-file-size 8M --max-files 4
netstatsd --benchmark --cycles 60           # cost of collection, stores nothing
```

`netstatsd --help` lists all options. Without an output option or a
configuration file, data is collected but not stored. Settings are read from
`/etc/netstatsd.conf` when it exists; the commented
[config/netstatsd.conf](config/netstatsd.conf) documents all of them. The
command line takes precedence over the file.

Exit status: 0 on success, 1 on a runtime failure, 2 for an invalid command
line or configuration.

### Data volume

A record has roughly 2.5 to 4 KB, depending on the number of driver statistics.
Eight ports at the default interval of one second thus produce about 2 GB per
day, and the default limit of 4 × 8 MB retains less than half an hour. Choose
interval, limits and interfaces accordingly, in particular on flash storage, or
write to a RAM-backed directory such as `/run/netstatsd`.

## Installation as a service

`cmake --install build` installs the binary, and the unit and configuration as
examples only. Nothing is enabled or started. To activate the service:

```sh
sudo cp systemd/netstatsd.service /etc/systemd/system/
sudo cp config/netstatsd.conf /etc/           # then set mode = file
sudo systemctl daemon-reload
sudo systemctl enable --now netstatsd
```

The unit expects `/usr/sbin/netstatsd`; configure with
`-DCMAKE_INSTALL_PREFIX=/usr` or adjust `ExecStart=`. It runs as a transient
unprivileged user without capabilities. For another output directory add a
drop-in with `ReadWritePaths=`, and make the directory writable for a static
`User=`. On a read-only root filesystem without a writable `/var/lib`, clear
`StateDirectory=` in a drop-in and use `/run/netstatsd`.

## Documentation

- [Architecture](docs/architecture.md)
- [Dataset format](docs/dataset-format.md)
- [Counter semantics and metric formulas](docs/counter-semantics.md)
- [Hardware validation procedure](docs/hardware-validation.md)

## Status

Version 0.1. Hardware validation on a physical switch has **not** been performed
yet; see [docs/hardware-validation.md](docs/hardware-validation.md) for the
procedure and what is outstanding. No license has been chosen yet.
