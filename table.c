/* LLM-WRITTEN FILE — marked in README under "LLM-written files". */
#include "table.h"

#include <stdio.h>
#include <time.h>

/* "%.1f" plus a unit, or "-" when the value has not been measured yet. */
static void fmt_d1(char *buf, size_t cap, int have, double v, const char *suffix)
{
    if (!have || v < 0.0) snprintf(buf, cap, "-");
    else                  snprintf(buf, cap, "%.1f%s", v, suffix);
}

/* KB from /proc, shown in K/M/G so the column stays narrow. */
static void fmt_kb(char *buf, size_t cap, int have, double kb)
{
    if (!have || kb < 0.0)          snprintf(buf, cap, "-");
    else if (kb >= 1024.0 * 1024.0) snprintf(buf, cap, "%.1fG", kb / (1024.0 * 1024.0));
    else if (kb >= 1024.0)          snprintf(buf, cap, "%.1fM", kb / 1024.0);
    else                            snprintf(buf, cap, "%.0fK", kb);
}

/* Remote wall clock (the sample's epoch timestamp) as HH:MM:SS. */
static void fmt_clock(char *buf, size_t cap, int have, double ts)
{
    if (!have || ts <= 0.0) { snprintf(buf, cap, "-"); return; }
    time_t t = (time_t)ts;
    struct tm tm;
    localtime_r(&t, &tm);
    snprintf(buf, cap, "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
}

/* Remote CLOCK_MONOTONIC seconds as a compact uptime. */
static void fmt_uptime(char *buf, size_t cap, int have, double seconds)
{
    if (!have || seconds < 0.0) { snprintf(buf, cap, "-"); return; }
    unsigned long t = (unsigned long)seconds;
    unsigned long d = t / 86400; t %= 86400;
    unsigned long h = t / 3600;  t %= 3600;
    unsigned long m = t / 60;    t %= 60;

    if (d)      snprintf(buf, cap, "%lud%02luh", d, h);
    else if (h) snprintf(buf, cap, "%luh%02lum", h, m);
    else if (m) snprintf(buf, cap, "%lum%02lus", m, t);
    else        snprintf(buf, cap, "%lus", t);
}

void table_print(const struct client_row *rows, int nrows)
{
    static int legend_printed = 0;

    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    logger_printf("\n[%04d-%02d-%02d %02d:%02d:%02d] clients: %d\n",
           tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
           tm.tm_hour, tm.tm_min, tm.tm_sec, nrows);

    if (!legend_printed) {
        logger_printf("  Legend: RTT=ECHO round trip   THR=BULK speed in Mbps   "
               "TCP=open TCP connections\n"
               "          TIME=remote clock (center time zone)   "
               "UPTIME=remote monotonic clock\n"
               "          CPU/MEM%%/DSK%%=percent used   "
               "AVAIL/MFREE/MTOTAL=memory   DFREE/DTOTAL=disk   (K/M/G)\n");
        legend_printed = 1;
    }

    logger_printf("\nNETWORK\n");
    logger_printf("%-21s %4s %4s %-13s %9s %8s %5s\n",
           "CLIENT", "SEQ", "MISS", "STATUS", "RTT", "THR", "TCP");

    for (int i = 0; i < nrows; i++) {
        const struct client_row *r = &rows[i];
        char endpoint[96];
        snprintf(endpoint, sizeof endpoint, "%s:%d", r->ip, r->port);

        char rtt[32], thr[32], tcp[16];
        fmt_d1(rtt, sizeof rtt, r->has_data, r->rtt_ms, "ms");
        fmt_d1(thr, sizeof thr, r->has_data, r->throughput_mbps, "M");
        if (r->has_data) snprintf(tcp, sizeof tcp, "%d", r->tcp_open);
        else             snprintf(tcp, sizeof tcp, "-");

        const char *status = "ok";
        if (r->flagged)          status = "DEAD (3 miss)";
        else if (!r->has_data)   status = "no reply yet";
        else if (r->misses > 0)  status = "miss";

        logger_printf("%-21s %4lu %4d %-13s %9s %8s %5s\n",
               endpoint, r->seq, r->misses, status, rtt, thr, tcp);
    }

    logger_printf("\nHOST\n");
    logger_printf("%-21s %8s %7s %6s %6s %6s %7s %6s %6s %7s\n",
           "CLIENT", "TIME", "UPTIME", "CPU", "MEM%",
           "AVAIL", "MFREE", "MTOTAL", "DSK%", "DFREE", "DTOTAL");

    for (int i = 0; i < nrows; i++) {
        const struct client_row *r = &rows[i];
        char endpoint[96];
        snprintf(endpoint, sizeof endpoint, "%s:%d", r->ip, r->port);

        char clockbuf[16], uptime[16];
        char cpu[16], mem[16], avail[16], mfree[16], mtotal[16];
        char dsk[16], dfree[16], dtotal[16];
        int has = r->has_data;

        fmt_clock(clockbuf, sizeof clockbuf, has, r->ts);
        fmt_uptime(uptime, sizeof uptime, has, r->mono_s);
        fmt_d1(cpu,    sizeof cpu,    has, r->cpu_pct,       "%");
        fmt_d1(mem,    sizeof mem,    has, r->mem_used_pct,  "%");
        fmt_kb(avail,  sizeof avail,  has, r->mem_avail_kb);
        fmt_kb(mfree,  sizeof mfree,  has, r->mem_free_kb);
        fmt_kb(mtotal, sizeof mtotal, has, r->mem_total_kb);
        fmt_d1(dsk,    sizeof dsk,    has, r->disk_used_pct, "%");
        fmt_kb(dfree,  sizeof dfree,  has, r->disk_free_kb);
        fmt_kb(dtotal, sizeof dtotal, has, r->disk_total_kb);

        logger_printf("%-21s %8s %7s %6s %6s %6s %6s %7s %6s %6s %7s\n",
               endpoint, clockbuf, uptime, cpu, mem,
               avail, mfree, mtotal, dsk, dfree, dtotal);
    }

    fflush(stdout);
}
