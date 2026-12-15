# Network Health Monitor — Phase 2

This project watches the health of PCs on a LAN, like the computers in a lab.
A center machine asks many PCs for health reports, shows them in a live table,
measures round-trip time and throughput, and flags a machine as dead after
three consecutive failed probes. The client does not read the OS itself: a
separate daemon (`lw-collectd`) writes the numbers to `health.txt`, and the
client sends that file to the center.

Phase 2 adds:

- **Many clients** — the center probes up to 64 endpoints per tick.
- **Live table** — a `NETWORK` table and a `HOST` table with every health stat
  (time, uptime, CPU, memory, disk, open TCP connections).
- **Miss-3 detection** — three consecutive failed probes flag a client
  `DEAD (3 miss)`; one success clears the flag.
- **Speed test** — every third tick: `ECHO 64` for RTT and `BULK 1 MB` for
  throughput.
- **Sealed replies** — every client reply is encrypted with libsodium
  `crypto_box_seal` to the center's public key.

Three programs:

| Program       | What it does                                                          |
| ------------- | --------------------------------------------------------------------- |
| `lw-collectd` | Reads `/proc` and `statvfs`, writes `health.txt` atomically            |
| `lw-client`   | Answers `PROBE`/`ECHO`/`BULK` with sealed replies                      |
| `lw-center`   | Threaded multi-client prober, live table, speed test, miss-3 flagging  |

## Build and test

Requires libsodium and pthreads (`sudo apt install libsodium-dev` on
Debian/Ubuntu, `brew install libsodium` on macOS).

```sh
make          # build all three programs into build/
make clean    # remove build/ and key intermediates
make help     # list targets
```

`keys.h` contains committed demo keys. Run `./keygen.sh` only if you want to
generate a new key pair.

`make test` runs `test.py`, which is the Phase 1 test suite and is not updated
for Phase 2, so some checks fail. Use `./demo.sh` for the Phase 2 run: it
starts two clients, shows sealed replies and the speed test, and kills one
client to show the `DEAD (3 miss)` flag.

## Run it

Single machine, two clients:

```sh
# two collectors, each writing its own health.txt
./build/lw-collectd /tmp/health1 2
./build/lw-collectd /tmp/health2 2

# two clients on ports 9000 and 9001
./build/lw-client 9000 /tmp/health1/health.txt
./build/lw-client 9001 /tmp/health2/health.txt

# one threaded center probing both
./build/lw-center -i 2 -c 127.0.0.1:9000 -c 127.0.0.1:9001
```

Kill one client and it becomes `DEAD (3 miss)` after three failed probes. The
center also writes everything it prints to `log_<timestamp>.txt` in the
directory it was started from.

For two machines, run the collectors and clients on machine B, then run the
center on machine A with `-c <B-ip>:9000 -c <B-ip>:9001`. Ports 9000 and 9001
must be reachable; `lw-client` listens on all interfaces.

Command line:

```
lw-collectd  <output_dir> [interval_sec] [disk_path]       # defaults: 2, /
lw-client    <port> <health_file_path>
lw-center    [-i interval_sec] -c ip:port [-c ip:port ...]
lw-center    [-i interval_sec] -f clients.txt
lw-center    <ip> <port> [interval_sec]                    # Phase 1 compatibility
```

`-f clients.txt` reads one `ip:port` per line; lines starting with `#` are
ignored.

`SIGINT` and `SIGTERM` stop all three programs cleanly. Exit code 0 means a
clean shutdown, 1 means a setup or read failure, 2 means bad arguments, and
255 means bad collector arguments.

## Protocol

Every TCP message is a 4-byte big-endian length followed by that many bytes.
The maximum frame is 2 MB (normal traffic stays under 64 KB), and sealed
replies are 48 bytes larger than the plaintext.

```
CENTER -> CLIENT : "PROBE <seq>\n"                         (plaintext)
CLIENT -> CENTER : SEAL("REPLY <seq>\n" + health.txt)      (sealed)

CENTER -> CLIENT : "ECHO <seq> 64\n" + 64 bytes            (plaintext)
CLIENT -> CENTER : SEAL(same payload)                      (sealed)

CENTER -> CLIENT : "BULK <seq> 1048576\n"                  (plaintext)
CLIENT -> CENTER : SEAL("BULK <seq> 1048576\n" + 1 MB)     (sealed)
```

`<seq>` starts at 1 and goes up by one each tick. Replies are sealed with
`crypto_box_seal` to the center's public key in `keys.h`. The center opens a
new connection for each probe with 1-second timeouts and counts a failure as
a miss. The client rejects malformed requests and closes the connection.

## Health file

`lw-collectd` writes the file safely: it writes a temp file, syncs it, then
renames it over `health.txt`. Readers never see a half-written file.

```
ts=<epoch seconds>
mono_s=<CLOCK_MONOTONIC seconds>
cpu_pct=<percent>
mem_total_kb=<kb>
mem_avail_kb=<kb>
mem_free_kb=<kb>
mem_used_pct=<percent>
disk_total_kb=<kb>
disk_free_kb=<kb>
disk_used_pct=<percent>
tcp_open=<count>
```

`ts` is the wall-clock sample time and `mono_s` is `CLOCK_MONOTONIC` (uptime).
`cpu_pct` comes from `/proc/stat`, memory from `/proc/meminfo`, disk from
`statvfs()`, and `tcp_open` counts established sockets in `/proc/net/tcp` and
`/proc/net/tcp6`.

## Who wrote what

Team leader: Mohammed Tahmid Reza.

| File                       | Part                                       | Author                |
| -------------------------- | ------------------------------------------ | --------------------- |
| `lw-collectd.c`            | Collector main loop                        | Mohammed Al Subaei    |
| `health.c`, `health.h`     | Reading `/proc` and disk, writing the file | Mohammed Al Subaei    |
| `lw-client.c`              | TCP server, sealed replies, ECHO/BULK      | Mohammed Ali Mohammed |
| `crypto.c`, `crypto.h`     | libsodium seal/open wrapper                | Mohammed Ali Mohammed |
| `keys.h`, `keygen.sh`      | Demo center key pair                       | Mohammed Ali Mohammed |
| `lw-center.c`              | Threads, multi-client probing, miss-3      | Mohammed Tahmid Reza  |
| `table.c`, `table.h`       | Live table renderer                        | Mohammed Tahmid Reza  |
| `protocol.c`, `protocol.h` | Framing and read/write helpers             | Mohammed Ali Mohammed |
| `Makefile`, `demo.sh`      | Build and demo                             | Mohammed Tahmid Reza  |
| `test.py`                  | Phase 1 test suite                         | Mohammed Tahmid Reza  |
| `README.md`                | Documentation                              | Mohammed Tahmid Reza  |

The programs do not need each other to be present. If the client is missing,
the center counts misses and flags it `DEAD (3 miss)` after three probes. If
the collector is missing, the client replies with no health file and the
center counts a miss. If the center is missing, the other two keep running.

## LLM-written files

- `keygen.sh` — full file.
- `table.c`, `table.h` — full files.
- `test.py` — full file (Phase 1 test suite, Deepseek V4.1 flash).

## Files

```
Makefile
README.md
protocol.h / protocol.c
crypto.h / crypto.c
keys.h
keygen.sh
table.h / table.c
health.h / health.c
lw-collectd.c
lw-client.c
lw-center.c
demo.sh
test.py
build/        # generated by make
```
