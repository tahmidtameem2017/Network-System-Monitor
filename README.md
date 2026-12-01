# Network Health Monitor

This project watches the health of PCs on a LAN, like the computers in a lab.
A center machine asks each PC for a health report and measures how long the
reply takes. The client does not read the OS itself: a separate daemon
(`lw-collectd`) writes the numbers to `health.txt`, and the client sends that
file to the center.

Three programs:

| Program       | What it does                                                |
| ------------- | ----------------------------------------------------------- |
| `lw-collectd` | Reads `/proc` and `statvfs`, writes `health.txt`            |
| `lw-client`   | Waits for `PROBE` messages and replies with the health file |
| `lw-center`   | Sends probes on a timer and logs the replies                |

## Build and test

```sh
make          # build all three programs into build/
make test     # build, then run the test suite
make clean    # remove build/ and Python caches
make help     # list targets
```

`make test` runs `test.py`. It builds the three programs and then exercises
them: the client on its own, the center against a scripted peer, and finally
all three on loopback. The suite prints one line per check with the behaviour
it exercises and a one-sentence description, so the output shows what is being
tested rather than a single opaque assertion.

The checks are grouped into:

| Group       | What it covers                                                                                                                                                                                                  |
| ----------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| LW-CLIENT   | Valid probes echo the sequence and the exact health file; junk probes and bad files close the connection; argument validation                                                                                   |
| LW-CENTER   | A scripted peer returns known sample data so logged values can be checked exactly; RTT, sequence order, dead-port failure, argument validation                                                                  |
| LW-COLLECTD | The real collector writes exactly the nine documented lines in order, refreshes on the interval, accepts a custom disk path, leaves no temp files, shuts down cleanly, and validates its arguments                |
| END TO END  | All three programs on loopback; increasing sequence numbers; failure when the health file disappears                                                                                                              |

Every check prints `PASS` or `FAIL` with the expected and actual value on
failure, and the run ends with a `N checks: X passed, Y failed` summary.
Exit code 0 means every check passed. Some edge cases intentionally make the
programs print diagnostics (for example `Health file is empty`); those lines
are expected and are named in the check description.

You can also run the suite directly:

```sh
python3 test.py
```

There are no bash scripts. `test.py` uses only standard Python modules.

## Run it

Start the programs in this order, in three terminals:

```sh
# collector: writes /tmp/health/health.txt every 2 seconds
./build/lw-collectd /tmp/health 2

# client: listens on port 9000 and serves the health file
./build/lw-client 9000 /tmp/health/health.txt

# center: probes 127.0.0.1:9000 every 2 seconds
./build/lw-center 127.0.0.1 9000 2
```

For two machines, run the collector and client on machine B. Then run
`./build/lw-center <B-ip> 9000 2` on machine A. Port 9000 must be reachable;
the client already listens on all interfaces.

Command line:

```
lw-collectd  <output_dir> [interval_sec] [disk_path]   # defaults: 2, /
lw-client    <port> <health_file_path>
lw-center    <ip> <port> [interval_sec]                # default: 2
```

`SIGINT` and `SIGTERM` stop all three programs cleanly. Exit code 0 means a
clean shutdown, 1 means a setup or read failure, 2 means bad arguments, and
255 means bad collector arguments.

## Protocol

Every TCP message is a 4-byte big-endian length followed by that many bytes
of text. The maximum payload is 65,532 bytes.

```
CENTER -> CLIENT : "PROBE <seq>\n"
CLIENT -> CENTER : "REPLY <seq>\n" + health.txt contents
```

`<seq>` starts at 1 and goes up by one. Line endings are `\n`.

The client only accepts a probe if it starts with `PROBE `, ends with `\n`,
and has only digits in between. Anything else closes the connection, and no
error is sent back. If the health file is missing or too big, the client also
closes the connection, so the center logs `RECV_FAILED` or `TIMEOUT`.

The center opens a new connection for each probe and uses a 1-second timeout.
On failure it prints `CONNECT_FAILED`, `SEND_FAILED`, `TIMEOUT` or
`RECV_FAILED` and keeps running.

## Health file

`lw-collectd` writes the file : it writes a temp file, syncs it,
then renames it over `health.txt`. Readers never see a half-written file.

```
ts=<epoch seconds>
cpu_pct=<percent>
mem_total_kb=<kb>
mem_avail_kb=<kb>
mem_used_pct=<percent>
disk_total_kb=<kb>
disk_free_kb=<kb>
disk_used_pct=<percent>
tcp_open=<count>
```

`cpu_pct` comes from `/proc/stat`, memory from `/proc/meminfo`, disk from
`statvfs()`, and `tcp_open` counts established sockets in `/proc/net/tcp`
and `/proc/net/tcp6`.

## Who wrote what

Team maker: Mohammed Tahmid Reza.

| File                       | Part                                       | Author                |
| -------------------------- | ------------------------------------------ | --------------------- |
| `lw-collectd.c`            | Collector main loop                        | Mohammed Al Subaei    |
| `health.c`, `health.h`     | Reading `/proc` and disk, writing the file | Mohammed Al Subaei    |
| `lw-client.c`              | TCP server and probe handling              | Mohammed Ali Mohammed |
| `lw-center.c`              | Probe timer and logging                    | Mohammed Tahmid Reza  |
| `protocol.c`, `protocol.h` | Framing and read/write helpers             | Mohammed Ali Mohammed |
| `Makefile`                 | Build rules                                | Mohammed Tahmid Reza  |
| `test.py`                  | test                                       | Mohammed Tahmid Reza` |
| `README.md`                | Documentation                              | Mohammed Tahmid Reza  |

The programs do not need each other to be present. If the client is missing,
the center logs `CONNECT_FAILED`. If the collector is missing, the center logs
`RECV_FAILED`. If the center is missing, the other two keep running.

## LLM written file

- Testing python file test.py written with LLM (Deepseek V4.1 flash)

## Files

```
Makefile
README.md
protocol.h / protocol.c
health.h / health.c
lw-collectd.c
lw-client.c
lw-center.c
test.py
build/        # generated by make
```
