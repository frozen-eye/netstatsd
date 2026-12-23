#!/usr/bin/env python3
"""Run the daemon against the network interfaces of this host (read-only).

With --netns the checks that create and remove interfaces are run instead,
inside a new network namespace. The host configuration is never modified.
Exit status 77 means that the environment does not permit the test.
"""
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time

SKIP = 77
daemon = os.path.abspath(sys.argv[1])
# An empty file keeps an installed /etc/netstatsd.conf out of the picture.
config = tempfile.NamedTemporaryFile(prefix="netstatsd-test-", suffix=".conf")
if os.environ.get("NETSTATSD_EMULATOR"):
    # User-mode emulation does not implement the ethtool ioctl.
    config.write(b"[backends]\nethtool = false\n")
    config.flush()


def unique(pairs):
    keys = [k for k, _ in pairs]
    assert len(keys) == len(set(keys)), f"duplicate keys: {keys}"
    return dict(pairs)


def reject(token):
    raise AssertionError(f"invalid JSON number {token}")


def parse(text):
    assert text.endswith("\n")
    return [json.loads(line, object_pairs_hook=unique, parse_constant=reject)
            for line in text.splitlines()]


def command(*args):
    prefix = os.environ.get("NETSTATSD_EMULATOR", "").split()
    return [*prefix, daemon, "--config", config.name, *args]


def run(*args, status=0):
    p = subprocess.run(command(*args), capture_output=True, text=True,
                       timeout=60)
    assert p.returncode == status, (args, p.returncode, p.stderr)
    return p


def sysfs(iface, name):
    with open(f"/sys/class/net/{iface}/{name}") as f:
        return f.read().strip()


def host_tests():
    host = set(os.listdir("/sys/class/net")) - {"bonding_masters"}
    print("interfaces:", sorted(host))

    assert "--benchmark" in run("--help").stdout
    assert run("--version").stdout.startswith("netstatsd ")
    listing = run("--list-interfaces", "--interfaces", "*").stdout
    assert {line.split()[0] for line in listing.splitlines()[1:]} == host

    # Values lie between two independent readings of the same counters.
    names = ("rx_bytes", "tx_bytes", "rx_packets", "tx_packets")
    before = {i: {n: int(sysfs(i, f"statistics/{n}")) for n in names} for i in host}
    records = parse(run("--once", "--interfaces", "*").stdout)
    after = {i: {n: int(sysfs(i, f"statistics/{n}")) for n in names} for i in host}
    assert {r["interface"]["name"] for r in records} == host
    for r in records:
        i = r["interface"]["name"]
        assert r["interface"]["ifindex"] == int(sysfs(i, "ifindex"))
        assert r["interface"]["mtu"] == int(sysfs(i, "mtu"))
        assert not r["valid"] and r["validity"] == "no_baseline"
        assert r["deltas"] == {"standard": None, "extended": None}
        for n in names:
            assert before[i][n] <= r["counters"]["standard"][n] <= after[i][n]

    # Loopback traffic is accounted for exactly.
    p = subprocess.Popen(command("--stdout", "--interfaces", "lo",
                                 "--interval-ms", "200", "--cycles", "6"),
                         stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                         text=True)
    records = parse(p.communicate(timeout=60)[0])
    assert len(records) == 6 and p.returncode == 0
    assert [r["sequence"] for r in records] == list(range(1, 7))
    assert len({r["session_id"] for r in records}) == 1
    for a, b in zip(records, records[1:]):
        for n in names:
            assert (b["counters"]["standard"][n] - a["counters"]["standard"][n]
                    == b["deltas"]["standard"][n])
        assert b["valid"], b
        assert 100 < b["interval_ms"] < 2000, b["interval_ms"]
        rate = b["deltas"]["standard"]["rx_bytes"] * 8000 / b["interval_ms"]
        assert abs(b["metrics"]["rx_bps"] - rate) <= 1e-3 * rate + 0.01

    out = run("--benchmark", "--cycles", "3", "--interval-ms", "50").stdout
    assert "Completed cycles:          3" in out and "p50/p95/p99" in out

    for bad in (["--nonsense"], ["--interval-ms", "0"], ["extra"],
                ["--once", "--benchmark"], ["--max-file-size", "1X"],
                ["--config", "/nonexistent"]):
        assert run(*bad, status=2).stderr
    run("--once", "--interfaces", "nosuchif*", status=1)
    absent = run("--once", "--interfaces", "nosuchif0", status=1)
    assert parse(absent.stdout)[0]["validity"] == "interface_absent"

    # Command line overrides the file; SIGTERM flushes buffered records.
    with tempfile.TemporaryDirectory() as tmp:
        conf, data = f"{tmp}/c.conf", f"{tmp}/data"
        with open(conf, "w") as f:
            f.write("[collector]\ninterval_ms = 3600000\ninterfaces = lo\n"
                    "[output]\nmode = none\nflush_interval_ms = 3600000\n")
        p = subprocess.Popen(command("--config", conf, "--interval-ms", "100",
                                     "--output-dir", data),
                             stderr=subprocess.PIPE, text=True)
        time.sleep(1.5)
        assert os.path.getsize(f"{data}/netstatsd.jsonl") == 0
        p.send_signal(signal.SIGTERM)
        log = p.communicate(timeout=10)[1]
        assert p.returncode == 0 and "stopped by signal" in log, log
        with open(f"{data}/netstatsd.jsonl") as f:
            assert len(parse(f.read())) >= 3

    # A reader that stops reading must not prevent a clean shutdown.
    p = subprocess.Popen(command("--stdout", "--interval-ms", "10",
                                 "--interfaces", "lo"),
                         stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    time.sleep(1.5)
    p.send_signal(signal.SIGTERM)
    assert p.wait(timeout=10) == 0
    p.stdout.close()

    # Statistics are available without any privileges.
    if os.geteuid() == 0 and not os.environ.get("NETSTATSD_EMULATOR"):
        with tempfile.TemporaryDirectory() as tmp:
            os.chmod(tmp, 0o755)
            shutil.copy(daemon, f"{tmp}/netstatsd")
            p = subprocess.run([f"{tmp}/netstatsd", "--once", "--interfaces", "*",
                                "--config", "/dev/null"],
                               capture_output=True, text=True, user=65534,
                               group=65534, extra_groups=[], timeout=60)
        assert p.returncode == 0, p.stderr
        for r in parse(p.stdout):
            assert r["errors"] == [], r["errors"]
        print("unprivileged collection works")


def ip(*args):
    subprocess.run(["ip", *args], check=True, capture_output=True)


def create(name):
    """Create an interface of the first kind this kernel supports."""
    for kind in ("dummy", "ifb", "bridge"):
        if not subprocess.run(["ip", "link", "add", name, "type", kind],
                              capture_output=True).returncode:
            return kind
    return None


def netns_tests():
    if os.environ.get("NETSTATSD_IN_NETNS") != "1":
        if not shutil.which("unshare") or not shutil.which("ip"):
            print("unshare or ip not available")
            sys.exit(SKIP)
        if subprocess.run(["unshare", "-rn", "true"],
                          capture_output=True).returncode:
            print("network namespaces not permitted")
            sys.exit(SKIP)
        env = dict(os.environ, NETSTATSD_IN_NETNS="1")
        sys.exit(subprocess.run(["unshare", "-rn", sys.executable,
                                 *sys.argv], env=env).returncode)

    kind = create("nst0")
    if not kind:
        print("no virtual interface type available")
        sys.exit(SKIP)
    print("interface type:", kind)
    # A file, because nobody would drain a pipe during the steps below.
    data = tempfile.TemporaryFile("w+")
    p = subprocess.Popen(command("--stdout", "--interval-ms", "50",
                                 "--interfaces", "nst0,dyn*"),
                         stdout=data, stderr=subprocess.PIPE, text=True)
    try:
        time.sleep(0.7)
        ip("link", "set", "nst0", "mtu", "1400")
        ip("link", "set", "nst0", "up")
        time.sleep(0.4)
        ip("link", "add", "dyn1", "type", kind)
        time.sleep(0.4)
        ip("link", "del", "dyn1")
        ip("link", "del", "nst0")
        time.sleep(0.4)
        ip("link", "add", "nst0", "type", kind)
        time.sleep(0.4)
        # Between two samples and with the same index: only events tell.
        index = link_index("nst0")
        p.send_signal(signal.SIGSTOP)
        ip("link", "del", "nst0")
        ip("link", "add", "nst0", "index", index, "type", kind)
        p.send_signal(signal.SIGCONT)
        time.sleep(0.4)
        ip("link", "set", "nst0", "name", "renamed0")
        time.sleep(0.4)
    finally:
        p.send_signal(signal.SIGTERM)
        log = p.communicate(timeout=20)[1]
    assert p.returncode == 0, log
    data.seek(0)
    records = parse(data.read())
    nst = [r for r in records if r["interface"]["name"] == "nst0"]
    dyn = [r for r in records if r["interface"]["name"] == "dyn1"]
    assert {r["interface"].get("mtu") for r in nst} >= {1500, 1400}
    assert {r["interface"].get("admin_up") for r in nst} >= {True, False}
    assert dyn, log
    assert dyn[0]["validity"] == "no_baseline", dyn[0]
    assert any(r["valid"] for r in dyn)
    runs = [r["validity"] for i, r in enumerate(nst)
            if not i or nst[i - 1]["validity"] != r["validity"]]
    print("nst0:", runs)
    assert runs == ["no_baseline", "ok", "interface_absent", "no_baseline", "ok",
                    "no_baseline", "ok", "interface_absent"], log
    assert "recreated" in log


def link_index(name):
    out = subprocess.run(["ip", "-o", "link", "show", name], check=True,
                         capture_output=True, text=True).stdout
    return out.split(":")[0]


if "--netns" in sys.argv:
    netns_tests()
else:
    host_tests()
print("passed")
