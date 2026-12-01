#!/usr/bin/env python3
"""Behavioural test suite for the Network System Monitor.

Every check prints the name of the behaviour being tested and a short
description, so the output reads like a test report:

  * protocol checks against the real lw-client
  * center checks against a scripted fake client and a dead port
  * collector checks against the real lw-collectd writing health.txt
  * end-to-end checks with all three programs on loopback

Run:
    python3 test.py

Exit code 0 means every check passed. Some edge cases deliberately make the
programs print diagnostics (for example "Health file is empty"); those lines
are expected and are called out in the check description.
"""

import contextlib
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import traceback
from pathlib import Path

ROOT = Path(__file__).resolve().parent
BUILD = ROOT / "build"

# A normal, complete reading. The numbers are arbitrary but chosen so the
# percentages are exactly representable after %.2f formatting.
SAMPLE_TEXT = (
    "ts=1701234567\n"
    "cpu_pct=12.50\n"
    "mem_total_kb=8123456\n"
    "mem_avail_kb=4123456\n"
    "mem_used_pct=49.24\n"
    "disk_total_kb=100000000\n"
    "disk_free_kb=40000000\n"
    "disk_used_pct=60.00\n"
    "tcp_open=17\n"
)
SAMPLE_LINES = SAMPLE_TEXT.rstrip("\n").split("\n")
SAMPLE_KEYS = [line.split("=", 1)[0] for line in SAMPLE_LINES]


# ---------------------------------------------------------------------------
# helpers
# ---------------------------------------------------------------------------

def equal(actual, expected, what):
    if actual != expected:
        raise AssertionError(
            f"{what}\n       expected: {expected!r}\n       actual:   {actual!r}"
        )


def close_to(actual, expected, tolerance, what):
    if abs(actual - expected) > tolerance:
        raise AssertionError(
            f"{what}\n       expected: {expected!r} (tolerance {tolerance})\n"
            f"       actual:   {actual!r}"
        )


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def can_connect(port):
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=0.2):
            return True
    except OSError:
        return False


def wait_for(description, check, timeout=5.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if check():
            return
        time.sleep(0.05)
    raise AssertionError(f"timed out waiting for {description}")


def write_text(path, text):
    Path(path).write_text(text, encoding="utf-8")


def start(program, *arguments):
    return subprocess.Popen(
        [str(BUILD / program), *[str(argument) for argument in arguments]],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )


def stop(process):
    if process is None:
        return None, ""
    if process.poll() is None:
        process.terminate()
    try:
        output, _ = process.communicate(timeout=5)
    except subprocess.TimeoutExpired:
        process.kill()
        output, _ = process.communicate()
    return process.returncode, output


def run_program(program, *arguments):
    return subprocess.run(
        [str(BUILD / program), *[str(argument) for argument in arguments]],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        timeout=10,
    )


def recv_exact(sock, length):
    data = b""
    while len(data) < length:
        chunk = sock.recv(length - len(data))
        if not chunk:
            return None
        data += chunk
    return data


def exchange(port, payload, timeout=2.0):
    """Send one framed request and read one framed reply.

    Returns the reply payload, b"" if the peer closed without replying, or
    None if the read timed out.
    """
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=timeout) as sock:
            sock.settimeout(timeout)
            sock.sendall(struct.pack("!I", len(payload)) + payload)
            header = recv_exact(sock, 4)
            if header is None:
                return b""
            (length,) = struct.unpack("!I", header)
            if length > 70000:
                return ("unexpected-frame", length)
            body = recv_exact(sock, length)
            return b"" if body is None else body
    except socket.timeout:
        return None


@contextlib.contextmanager
def workdir(prefix):
    directory = tempfile.mkdtemp(prefix=prefix, dir=ROOT)
    try:
        yield Path(directory)
    finally:
        shutil.rmtree(directory, ignore_errors=True)


# ---------------------------------------------------------------------------
# tiny reporting framework
# ---------------------------------------------------------------------------

class Suite:
    def __init__(self):
        self.total = 0
        self.failures = []

    def section(self, title, note=None):
        print()
        print("=" * 78)
        print(title)
        if note:
            print(note)
        print("=" * 78)

    def check(self, name, description):
        suite = self

        class Check:
            def __enter__(self):
                suite.total += 1
                self.number = suite.total
                print()
                print(f"[{self.number:2d}] {name}")
                print(f"     {description}")
                return self

            def __exit__(self, exc_type, exc, tb):
                if exc_type is None:
                    print("     PASS")
                    return False
                if issubclass(exc_type, Exception):
                    print(f"     FAIL: {exc}")
                    suite.failures.append(f"{name}: {exc}")
                    return True
                return False

        return Check()

    def summary(self):
        failed = len(self.failures)
        print()
        print("-" * 78)
        print(f"{self.total} checks: {self.total - failed} passed, {failed} failed")
        if failed:
            print()
            print("Failed checks:")
            for failure in self.failures:
                print(f"  * {failure}")
        print("-" * 78)
        return failed


# ---------------------------------------------------------------------------
# protocol checks against the real lw-client
# ---------------------------------------------------------------------------

def client_tests(suite):
    suite.section(
        "LW-CLIENT: framed probes and health file handling (sample data, usual, edge cases)",
        "A valid probe must return REPLY <seq> + the file; malformed probes and bad files"
        "\nmake the client close the connection without a reply (the README contract).",
    )

    with workdir("test-client-") as directory:
        health_file = directory / "health.txt"
        write_text(health_file, SAMPLE_TEXT)

        port = free_port()
        client = start("lw-client", port, health_file)
        try:
            wait_for(f"lw-client listening on port {port}", lambda: can_connect(port))

            with suite.check(
                "valid probe returns REPLY plus the exact health file",
                "PROBE 1 must produce the 4-byte frame 'REPLY 1\\n' followed by SAMPLE_TEXT.",
            ):
                expected = b"REPLY 1\n" + SAMPLE_TEXT.encode()
                equal(exchange(port, b"PROBE 1\n", 2.0), expected, "reply frame")

            with suite.check(
                "the sequence number is echoed unchanged",
                "PROBE 42 must come back as REPLY 42, not REPLY 1 or a renumbered value.",
            ):
                equal(exchange(port, b"PROBE 42\n", 2.0),
                      b"REPLY 42\n" + SAMPLE_TEXT.encode(), "reply frame")

            with suite.check(
                "a probe with trailing junk is rejected",
                "'PROBE 1\\nextra' must close the connection with no reply.",
            ):
                equal(exchange(port, b"PROBE 1\nextra", 1.5), b"", "reply (peer closed)")

            with suite.check(
                "a probe with a non-digit sequence is rejected",
                "'PROBE 12x\\n' is not a number and must close the connection with no reply.",
            ):
                equal(exchange(port, b"PROBE 12x\n", 1.5), b"", "reply (peer closed)")

            with suite.check(
                "a probe with no sequence is rejected",
                "'PROBE \\n' has an empty sequence and must close the connection with no reply.",
            ):
                equal(exchange(port, b"PROBE \n", 1.5), b"", "reply (peer closed)")

            with suite.check(
                "a wrong verb is rejected",
                "'GET 1\\n' is not a probe and must close the connection with no reply.",
            ):
                equal(exchange(port, b"GET 1\n", 1.5), b"", "reply (peer closed)")

            with suite.check(
                "a missing health file produces no reply",
                "The client must fail the probe (expected diagnostic: fopen) instead of guessing data.",
            ):
                health_file.unlink()
                equal(exchange(port, b"PROBE 7\n", 2.0), b"", "reply (peer closed)")

            with suite.check(
                "an empty health file produces no reply",
                "Zero bytes is not a health report (expected diagnostic: Health file is empty).",
            ):
                write_text(health_file, "")
                equal(exchange(port, b"PROBE 8\n", 2.0), b"", "reply (peer closed)")

            with suite.check(
                "an oversized health file produces no reply",
                "A file above MAX_PAYLOAD cannot fit a frame (expected diagnostic: too large).",
            ):
                write_text(health_file, "x" * 70000)
                equal(exchange(port, b"PROBE 9\n", 2.0), b"", "reply (peer closed)")

            with suite.check(
                "the client recovers after file errors",
                "Once a valid health.txt is back, the next probe must succeed again.",
            ):
                write_text(health_file, SAMPLE_TEXT)
                equal(exchange(port, b"PROBE 10\n", 2.0),
                      b"REPLY 10\n" + SAMPLE_TEXT.encode(), "reply frame")

            code, output = stop(client)
            client = None

            with suite.check(
                "the client logs each malformed probe and exits cleanly",
                "Four invalid probes must produce four diagnostics; SIGTERM gives exit code 0.",
            ):
                equal(code, 0, "exit code")
                equal(output.count("Invalid PROBE message"), 4, "invalid-probe diagnostic count")

            with suite.check(
                "the client logs the health file problems",
                "Missing, empty and oversized files must each be reported on stderr.",
            ):
                require("Health file is empty" in output, f"missing empty-file diagnostic:\n{output}")
                require("too large" in output.lower(), f"missing oversized-file diagnostic:\n{output}")
                require("No such file" in output or "fopen" in output,
                        f"missing missing-file diagnostic:\n{output}")
        finally:
            stop(client)

    suite.section(
        "LW-CLIENT: command line validation (edge cases)",
        "Bad arguments must stop the program immediately with exit code 2.",
    )

    with suite.check(
        "lw-client with no arguments exits 2",
        "Usage errors are reported before any socket is opened.",
    ):
        equal(run_program("lw-client").returncode, 2, "exit code")

    with suite.check(
        "lw-client with an out-of-range port exits 2",
        "Port 99999 is outside 1..65535, so it must be rejected as usage.",
    ):
        equal(run_program("lw-client", 99999, "health.txt").returncode, 2, "exit code")


# ---------------------------------------------------------------------------
# center checks
# ---------------------------------------------------------------------------

class FakeClient(threading.Thread):
    """A scripted TCP peer that answers every probe with SAMPLE_TEXT."""

    def __init__(self):
        super().__init__(daemon=True)
        self.received = []
        self.error = None
        self.listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(5)
        self.port = self.listener.getsockname()[1]
        self.stopping = False

    def run(self):
        while not self.stopping:
            try:
                connection, _ = self.listener.accept()
            except OSError:
                return
            try:
                with connection:
                    connection.settimeout(2.0)
                    header = recv_exact(connection, 4)
                    if header is None:
                        continue
                    (length,) = struct.unpack("!I", header)
                    payload = recv_exact(connection, length)
                    if payload is None:
                        continue
                    self.received.append(payload)
                    match = re.fullmatch(rb"PROBE (\d+)\n", payload)
                    sequence = match.group(1) if match else b"1"
                    response = b"REPLY " + sequence + b"\n" + SAMPLE_TEXT.encode()
                    connection.sendall(struct.pack("!I", len(response)) + response)
            except OSError as error:
                self.error = error

    def close(self):
        self.stopping = True
        self.listener.close()


def center_tests(suite):
    suite.section(
        "LW-CENTER: probe timer, RTT logging and payload printing",
        "A scripted peer returns known sample data so the logged values can be checked exactly.",
    )

    fake = FakeClient()
    fake.start()
    center = None
    try:
        center = start("lw-center", "127.0.0.1", fake.port, 1)
        time.sleep(2.2)
        code, output = stop(center)
        center = None

        with suite.check(
            "the center prints the sample health values it received",
            "Each line of SAMPLE_TEXT must appear indented under the reply, byte for byte.",
        ):
            equal(code, 0, "exit code")
            for line in SAMPLE_LINES:
                require(f"  {line}" in output, f"missing payload line {line!r} in:\n{output}")

        with suite.check(
            "the center reports an RTT and an increasing sequence",
            "seq=1 and seq=2 must both appear, each with an 'rtt=<number>ms' field.",
        ):
            for sequence in (1, 2):
                require(f"seq={sequence} " in output, f"missing seq={sequence} in:\n{output}")
            require(re.search(r"rtt=\d+\.\dms", output) is not None,
                    f"missing rtt=...ms in:\n{output}")
            require("FAILED" not in output and "TIMEOUT" not in output,
                    f"unexpected failure line in:\n{output}")
    finally:
        stop(center)
        fake.close()
        fake.join(timeout=2)

    with suite.check(
        "the scripted peer saw well-formed PROBE frames",
        "The center must send 'PROBE <n>\\n' inside a 4-byte length frame, not raw bytes.",
    ):
        require(fake.received, f"no frames received (error: {fake.error})")
        for payload in fake.received:
            require(re.fullmatch(rb"PROBE \d+\n", payload) is not None,
                    f"malformed probe payload: {payload!r}")

    with suite.check(
        "a dead port logs CONNECT_FAILED and keeps the center alive",
        "Probing a closed port must not crash the center; SIGTERM still exits 0.",
    ):
        port = free_port()
        center = start("lw-center", "127.0.0.1", port, 1)
        try:
            time.sleep(1.6)
            code, output = stop(center)
            center = None
        finally:
            stop(center)
        equal(code, 0, "exit code")
        require("CONNECT_FAILED" in output, f"missing CONNECT_FAILED in:\n{output}")
        require("rtt=" not in output, f"unexpected rtt in:\n{output}")

    with suite.check(
        "lw-center with a bad port exits 2",
        "A port outside 1..65535 is a usage error, not a probe failure.",
    ):
        equal(run_program("lw-center", "127.0.0.1", 70000).returncode, 2, "exit code")


# ---------------------------------------------------------------------------
# end-to-end checks
# ---------------------------------------------------------------------------

def validate_collector_file(health_file):
    text = health_file.read_text(encoding="utf-8")
    lines = text.rstrip("\n").split("\n")
    keys = [line.split("=", 1)[0] for line in lines if "=" in line]
    equal(keys, SAMPLE_KEYS, "health file keys in order")

    values = {}
    for line in lines:
        key, value = line.split("=", 1)
        values[key] = value

    for key in ("ts", "mem_total_kb", "mem_avail_kb", "disk_total_kb", "disk_free_kb", "tcp_open"):
        require(re.fullmatch(r"-?\d+", values[key]) is not None,
                f"{key} is not an integer: {values[key]!r}")
    for key in ("cpu_pct", "mem_used_pct", "disk_used_pct"):
        require(re.fullmatch(r"-?\d+\.\d{2}", values[key]) is not None,
                f"{key} is not a 2-decimal percentage: {values[key]!r}")
        close_to(float(values[key]), float(values[key]), 1e-9, "percentage parses")
        require(0.0 <= float(values[key]) <= 100.0, f"{key} out of range: {values[key]}")

    require(abs(float(values["ts"]) - time.time()) < 120, "ts is not a current epoch time")
    require(float(values["mem_total_kb"]) > 0, "mem_total_kb must be positive")
    require(float(values["disk_total_kb"]) > 0, "disk_total_kb must be positive")
    require(int(values["tcp_open"]) >= 0, "tcp_open must not be negative")


# ---------------------------------------------------------------------------
# collector checks
# ---------------------------------------------------------------------------

def collectd_tests(suite):
    suite.section(
        "LW-COLLECTD: health file writing, refresh timer and argument validation",
        "Runs the real collector in a temporary directory and inspects what it writes.",
    )

    with workdir("test-collectd-") as directory:
        health_file = directory / "health.txt"
        collectd = None
        try:
            collectd = start("lw-collectd", directory, 1)
            wait_for("lw-collectd to write health.txt",
                     lambda: health_file.exists() and health_file.stat().st_size > 0)

            with suite.check(
                "writes a complete, plausible health file",
                "Nine keys in the documented order; percentages 0..100; counters non-negative; ts current.",
            ):
                validate_collector_file(health_file)

            with suite.check(
                "the file has exactly the nine documented lines",
                "No blank line, no trailing junk, and no extra keys beyond the documented set.",
            ):
                lines = health_file.read_text().rstrip("\n").split("\n")
                equal(len(lines), 9, "line count")
                equal([line.split("=", 1)[0] for line in lines], SAMPLE_KEYS, "key order")

            with suite.check(
                "refreshes the file on the interval",
                "With interval 1 the collector must rewrite health.txt with a newer timestamp.",
            ):
                first_ts = float(re.search(r"^ts=(-?\d+)$", health_file.read_text(), re.M).group(1))
                wait_for(
                    "the timestamp to advance",
                    lambda: health_file.exists()
                    and float(re.search(r"^ts=(-?\d+)$", health_file.read_text(), re.M).group(1)) > first_ts,
                    timeout=5.0,
                )

            code, _ = stop(collectd)
            collectd = None

            with suite.check(
                "a clean SIGTERM shutdown exits 0",
                "The signal handler must leave the main loop and return success.",
            ):
                equal(code, 0, "exit code")
        finally:
            stop(collectd)

        with suite.check(
            "leaves no temporary files behind",
            "After shutdown only health.txt remains in the output directory.",
        ):
            names = sorted(entry.name for entry in directory.iterdir())
            require(all(name == "health.txt" for name in names),
                    f"unexpected leftover files: {names}")

    with suite.check(
        "accepts a custom disk_path argument",
        "A third argument selects the filesystem to report; the file must still be valid.",
    ):
        with workdir("test-collectd-disk-") as directory:
            collectd = start("lw-collectd", directory, 1, "/")
            try:
                health_file = directory / "health.txt"
                wait_for("lw-collectd to write health.txt",
                         lambda: health_file.exists() and health_file.stat().st_size > 0)
                validate_collector_file(health_file)
            finally:
                stop(collectd)

    with suite.check(
        "rejects a non-directory output path",
        "A path that does not exist must exit 255 (the collector's usage failure code).",
    ):
        equal(run_program("lw-collectd", ROOT / "no-such-directory", 1).returncode, 255, "exit code")

    with suite.check(
        "rejects an out-of-range interval",
        "Interval 0 is below the documented minimum of 1 second and must exit 255.",
    ):
        equal(run_program("lw-collectd", ROOT, 0).returncode, 255, "exit code")

    with suite.check(
        "rejects a non-numeric interval",
        "Interval 'soon' is not a number, so the collector must exit 255 before collecting.",
    ):
        equal(run_program("lw-collectd", ROOT, "soon").returncode, 255, "exit code")

    with suite.check(
        "rejects an interval above the maximum",
        "3601 is above the documented maximum of 3600 seconds and must exit 255.",
    ):
        equal(run_program("lw-collectd", ROOT, 3601).returncode, 255, "exit code")

    with suite.check(
        "rejects too many arguments",
        "More than three arguments after the program name is usage, so it must exit 255.",
    ):
        equal(run_program("lw-collectd", ROOT, 1, "/", "extra").returncode, 255, "exit code")


def end_to_end_tests(suite):
    suite.section(
        "END TO END: all three programs on loopback",
        "This is the usual deployment path: collector writes, client serves, center probes.",
    )

    with workdir("test-e2e-") as directory:
        health_file = directory / "health.txt"
        collectd = client = center = None
        try:
            collectd = start("lw-collectd", directory, 1)
            wait_for("lw-collectd to write health.txt",
                     lambda: health_file.exists() and health_file.stat().st_size > 0)

            port = free_port()
            client = start("lw-client", port, health_file)
            wait_for(f"lw-client listening on port {port}", lambda: can_connect(port))

            center = start("lw-center", "127.0.0.1", port, 1)
            time.sleep(4.0)
            code, output = stop(center)
            center = None

            with suite.check(
                "the center receives live replies with data and RTT",
                "Exit 0, no CONNECT/SEND/RECV/TIMEOUT failures, and every health key in the reply.",
            ):
                equal(code, 0, f"exit code (output:\n{output})")
                require("REPLY " in output, f"no REPLY in:\n{output}")
                for failure in ("CONNECT_FAILED", "SEND_FAILED", "TIMEOUT", "RECV_FAILED"):
                    require(failure not in output, f"center reported {failure}:\n{output}")
                for key in SAMPLE_KEYS:
                    require(f"  {key}=" in output, f"reply is missing {key}:\n{output}")

            with suite.check(
                "probe sequence numbers increase by one",
                "The center numbers probes 1, 2, 3, ... and keeps going on the timer.",
            ):
                sequences = [int(value) for value in re.findall(r"seq=(\d+) ", output)]
                require(len(sequences) >= 2, f"expected at least 2 probes, got {sequences}")
                equal(sequences, list(range(1, len(sequences) + 1)), "sequence numbers")

            with suite.check(
                "the values in the reply are sane",
                "Percentages stay within 0..100, memory/disk totals are positive, ts is recent.",
            ):
                values = {}
                for match in re.finditer(r"^\s{2}([a-z_]+)=(\S+)$", output, re.M):
                    values.setdefault(match.group(1), match.group(2))
                equal(sorted(values), sorted(SAMPLE_KEYS), "reply keys")
                for key in ("cpu_pct", "mem_used_pct", "disk_used_pct"):
                    require(0.0 <= float(values[key]) <= 100.0, f"{key} out of range")
                require(float(values["mem_total_kb"]) > 0, "mem_total_kb must be positive")
                require(float(values["disk_total_kb"]) > 0, "disk_total_kb must be positive")
                require(abs(float(values["ts"]) - time.time()) < 120, "ts is not current")

            # Stop the collector so the health file stays missing for this case.
            stop(collectd)
            collectd = None
            health_file.unlink()

            with suite.check(
                "the center reports a failure when the client has no health file",
                "With health.txt gone, probes fail (RECV_FAILED or TIMEOUT) but the center keeps running.",
            ):
                missing_port = free_port()
                client = start("lw-client", missing_port, health_file)
                wait_for(f"lw-client listening on port {missing_port}",
                         lambda: can_connect(missing_port))
                center = start("lw-center", "127.0.0.1", missing_port, 1)
                time.sleep(2.2)
                code, output = stop(center)
                center = None
                equal(code, 0, "exit code")
                require("RECV_FAILED" in output or "TIMEOUT" in output,
                        f"expected RECV_FAILED/TIMEOUT in:\n{output}")
                require("rtt=" not in output, f"unexpected rtt in:\n{output}")
        finally:
            stop(center)
            stop(client)
            stop(collectd)


# ---------------------------------------------------------------------------
# entry point
# ---------------------------------------------------------------------------

def build():
    print("Network System Monitor test suite")
    print("Building the three programs with make all...")
    result = subprocess.run(
        ["make", "-C", str(ROOT), "all"],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    if result.returncode != 0:
        print(result.stdout)
        print("FAIL: build failed")
        return False
    return True


def main():
    if not build():
        return 1

    suite = Suite()
    try:
        client_tests(suite)
        center_tests(suite)
        collectd_tests(suite)
        end_to_end_tests(suite)
    except Exception:
        traceback.print_exc()
        suite.failures.append("test suite aborted with an unexpected exception")
    return 1 if suite.summary() else 0


if __name__ == "__main__":
    sys.exit(main())
