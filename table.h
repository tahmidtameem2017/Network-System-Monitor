/* LLM-WRITTEN FILE — marked in README under "LLM-written files". */
#ifndef TABLE_H
#define TABLE_H

#include <time.h>

struct client_row {
    char     ip[64];
    int      port;
    unsigned long seq;

    int      misses;             /* consecutive failed probes */
    int      flagged;            /* 1 once misses >= 3 */
    int      has_data;           /* 1 if we have any successful probe */
    time_t   last_ok;

    double   rtt_ms;             /* last echo RTT, <0 = n/a */
    double   throughput_mbps;    /* last bulk throughput, <0 = n/a */

    /* Raw health snapshot from the last successful probe. */
    double   ts;                 /* remote wall clock, epoch seconds */
    double   mono_s;             /* remote CLOCK_MONOTONIC (uptime) */
    double   cpu_pct;
    double   mem_total_kb;
    double   mem_avail_kb;
    double   mem_free_kb;
    double   mem_used_pct;
    double   disk_total_kb;
    double   disk_free_kb;
    double   disk_used_pct;
    int      tcp_open;
};

void table_print(const struct client_row *rows, int nrows);

/* Center log, implemented in lw-center.c: writes to the terminal and to
 * log_<start timestamp>.txt in the current directory. */
int logger_open(void);                 /* 0 ok, -1 failed (errno set) */
void logger_printf(const char *fmt, ...);
void logger_error(const char *fmt, ...); /* like logger_printf, to stderr */
void logger_close(void);
const char *logger_path(void);         /* log filename, "" if not open */

#endif
