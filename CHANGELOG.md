# Changelog

## 0.1.0 (unreleased)

Initial implementation.

- Interface discovery, metadata and change tracking by rtnetlink.
- Generic statistics (`IFLA_STATS64`) and extended statistics (ethtool ioctl).
- Counter deltas with wraparound, reset, glitch and plausibility handling.
- Derived metrics, with a counter profile for mv88e6xxx DSA switch ports.
- Counter profiles for the Ocelot (VSC751x) and SparX-5 (VSC754x, VSC755x)
  switch families, not validated on hardware.
- JSON Lines output (dataset schema version 1) to standard output or rotating
  files with bounded storage.
- Configuration file, command line, benchmark mode and systemd unit.
