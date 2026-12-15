#include "protocol.h"
#include "crypto.h"
/* Only the center may compile the secret half of keys.h into its binary. */
#define CENTER_HAS_SECRET 1
#include "keys.h"
#include "table.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <stdarg.h>
#include <time.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/select.h>
#include <pthread.h>

#define MAX_CLIENTS      64
#define SPEED_EVERY      3      /* run speed test every 3rd tick */

static volatile sig_atomic_t tick = 0;
static volatile sig_atomic_t stop = 0;
static void on_alrm(int s) { (void)s; tick = 1; }
static void on_sig(int s)  { (void)s; stop = 1; }

static struct client_row rows[MAX_CLIENTS];
static int nclients = 0;
static pthread_mutex_t stdout_lock = PTHREAD_MUTEX_INITIALIZER;

/* --- Center log -------------------------------------------------------
 * Declarations are in table.h (so table.c can call logger_printf).
 * logger_open() creates log_<start timestamp>.txt in the current
 * directory; logger_printf/logger_error write to the terminal and the
 * log file, flushing both so the log is always up to date. */
static FILE *log_fp = NULL;
static char log_path[64];
static pthread_mutex_t logger_lock = PTHREAD_MUTEX_INITIALIZER;

int logger_open(void)
{
    time_t now = time(NULL);
    struct tm tm;
    char stamp[32];

    if (localtime_r(&now, &tm) == NULL ||
        strftime(stamp, sizeof stamp, "%Y-%m-%d_%H-%M-%S", &tm) == 0) {
        errno = EINVAL;
        return -1;
    }

    /* "wx" never overwrites: a second run in the same second gets _2, _3... */
    for (int attempt = 1; attempt <= 999; attempt++) {
        if (attempt == 1)
            snprintf(log_path, sizeof log_path, "log_%s.txt", stamp);
        else
            snprintf(log_path, sizeof log_path, "log_%s_%d.txt", stamp, attempt);
        log_fp = fopen(log_path, "wx");
        if (log_fp != NULL) return 0;
        if (errno != EEXIST) break;
    }
    log_path[0] = '\0';
    return -1;
}

void logger_printf(const char *fmt, ...)
{
    va_list ap;

    pthread_mutex_lock(&logger_lock);
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    if (log_fp != NULL) {
        va_start(ap, fmt);
        vfprintf(log_fp, fmt, ap);
        va_end(ap);
        fflush(log_fp);
    }
    fflush(stdout);
    pthread_mutex_unlock(&logger_lock);
}

void logger_error(const char *fmt, ...)
{
    va_list ap;

    pthread_mutex_lock(&logger_lock);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    if (log_fp != NULL) {
        va_start(ap, fmt);
        vfprintf(log_fp, fmt, ap);
        va_end(ap);
        fflush(log_fp);
    }
    pthread_mutex_unlock(&logger_lock);
}

void logger_close(void)
{
    pthread_mutex_lock(&logger_lock);
    if (log_fp != NULL) {
        fclose(log_fp);
        log_fp = NULL;
    }
    pthread_mutex_unlock(&logger_lock);
}

const char *logger_path(void)
{
    return log_path;
}

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

/* Connect with a bounded wait, then restore blocking mode. */
static int connect_client(const char *ip, int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct timeval tv = { 1, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port   = htons((unsigned short)port);

    if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1) {
        close(fd);
        return -1;
    }

    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        close(fd);
        return -1;
    }

    int rc = connect(fd, (struct sockaddr *)&addr, sizeof addr);
    if (rc != 0) {
        if (errno != EINPROGRESS) { close(fd); return -1; }

        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(fd, &wfds);
        struct timeval wait = { 1, 0 };
        rc = select(fd + 1, NULL, &wfds, NULL, &wait);
        if (rc <= 0) { close(fd); return -1; }

        int so_error = 0;
        socklen_t slen = sizeof so_error;
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_error, &slen) != 0 ||
            so_error != 0) {
            close(fd);
            return -1;
        }
    }

    if (fcntl(fd, F_SETFL, flags) < 0) { close(fd); return -1; }
    return fd;
}

/* Parse the sealed REPLY payload. Returns 0 on success. */
static int parse_health(const char *plain, size_t plen, struct client_row *r)
{
    char copy[SMALL_PAYLOAD + 1];
    if (plen > SMALL_PAYLOAD) return -1;
    memcpy(copy, plain, plen);
    copy[plen] = '\0';

    char *save = NULL;
    char *line = strtok_r(copy, "\n", &save);     /* REPLY <seq> */
    unsigned long reply_seq = 0;
    if (!line || sscanf(line, "REPLY %lu", &reply_seq) != 1 ||
        reply_seq != r->seq) {
        return -1;
    }
    line = strtok_r(NULL, "\n", &save);

    int seen = 0;
    while (line) {
        double dv;
        int iv;
        if      (sscanf(line, "ts=%lf",            &dv) == 1) { r->ts           = dv; seen++; }
        else if (sscanf(line, "mono_s=%lf",        &dv) == 1) { r->mono_s       = dv; seen++; }
        else if (sscanf(line, "cpu_pct=%lf",       &dv) == 1) { r->cpu_pct      = dv; seen++; }
        else if (sscanf(line, "mem_total_kb=%lf",  &dv) == 1) { r->mem_total_kb = dv; seen++; }
        else if (sscanf(line, "mem_avail_kb=%lf",  &dv) == 1) { r->mem_avail_kb = dv; seen++; }
        else if (sscanf(line, "mem_free_kb=%lf",   &dv) == 1) { r->mem_free_kb  = dv; seen++; }
        else if (sscanf(line, "mem_used_pct=%lf",  &dv) == 1) { r->mem_used_pct = dv; seen++; }
        else if (sscanf(line, "disk_total_kb=%lf", &dv) == 1) { r->disk_total_kb= dv; seen++; }
        else if (sscanf(line, "disk_free_kb=%lf",  &dv) == 1) { r->disk_free_kb = dv; seen++; }
        else if (sscanf(line, "disk_used_pct=%lf", &dv) == 1) { r->disk_used_pct= dv; seen++; }
        else if (sscanf(line, "tcp_open=%d",       &iv) == 1) { r->tcp_open     = iv; seen++; }
        line = strtok_r(NULL, "\n", &save);
    }

    /* Require the nine Phase 1 health keys; mono_s/mem_free_kb are optional. */
    if (seen < 9) return -1;

    r->has_data = 1;
    r->last_ok  = time(NULL);
    return 0;
}

/* Perform one ECHO and one BULK measurement on an open connection. */
static void speed_test(int fd, struct client_row *r)
{
    /* --- ECHO (64 bytes) --- */
    char echo[128];
    int e = snprintf(echo, sizeof echo, "ECHO %lu 64\n", r->seq);
    if (e < 0 || (size_t)e + 64 > sizeof echo) return;
    for (int i = 0; i < 64; i++) echo[e + i] = 'x';
    size_t echo_total = (size_t)e + 64;

    double t0 = now_s();
    if (send_frame(fd, echo, echo_total) != 0) return;

    char sealed[SMALL_FRAME + SEAL_OVERHEAD];
    size_t sealed_len = 0;
    if (recv_frame(fd, sealed, sizeof sealed, &sealed_len) != 0) return;
    double rtt = (now_s() - t0) * 1000.0;

    char plain[SMALL_FRAME];
    long plen = crypto_open((const unsigned char *)sealed, sealed_len,
                            (unsigned char *)plain, sizeof plain,
                            CENTER_PUBLIC_KEY, CENTER_SECRET_KEY);
    if (plen < 0) return;
    r->rtt_ms = rtt;

    /* --- BULK (1 MB) --- */
    char bulk_req[64];
    int b = snprintf(bulk_req, sizeof bulk_req, "BULK %lu %d\n",
                     r->seq, 1 << 20);
    if (b <= 0 || (size_t)b >= sizeof bulk_req) return;

    t0 = now_s();
    if (send_frame(fd, bulk_req, (size_t)b) != 0) return;

    char *big = malloc(MAX_FRAME);
    char *big_plain = malloc(MAX_FRAME);
    if (!big || !big_plain) { free(big); free(big_plain); return; }

    size_t big_len = 0;
    if (recv_frame(fd, big, MAX_FRAME, &big_len) != 0) {
        free(big);
        free(big_plain);
        return;
    }
    double transfer_s = now_s() - t0;

    long bplen = crypto_open((const unsigned char *)big, big_len,
                             (unsigned char *)big_plain, MAX_FRAME,
                             CENTER_PUBLIC_KEY, CENTER_SECRET_KEY);
    free(big);
    free(big_plain);
    if (bplen < 0 || transfer_s <= 0.0) return;

    double bits = (double)(1 << 20) * 8.0;
    r->throughput_mbps = bits / (transfer_s * 1e6);

    pthread_mutex_lock(&stdout_lock);
    logger_printf("  [speed] %s:%d  ECHO %.1fms  BULK %.2f MiB in %.1fms = %.1f Mbps\n",
           r->ip, r->port, r->rtt_ms,
           (double)(1 << 20) / (1024.0 * 1024.0),
           transfer_s * 1000.0, r->throughput_mbps);
    pthread_mutex_unlock(&stdout_lock);
}

struct probe_arg { struct client_row *row; int do_speed; };

static void *probe_worker(void *arg)
{
    struct probe_arg *pa = arg;
    struct client_row *r = pa->row;

    int fd = connect_client(r->ip, r->port);
    if (fd < 0) return NULL;

    char req[64];
    int n = snprintf(req, sizeof req, "PROBE %lu\n", r->seq);
    if (n <= 0 || (size_t)n >= sizeof req ||
        send_frame(fd, req, (size_t)n) != 0) {
        close(fd);
        return NULL;
    }

    char sealed[SMALL_FRAME + SEAL_OVERHEAD];
    size_t sealed_len = 0;
    if (recv_frame(fd, sealed, sizeof sealed, &sealed_len) != 0) {
        close(fd);
        return NULL;
    }

    char plain[SMALL_FRAME];
    long plen = crypto_open((const unsigned char *)sealed, sealed_len,
                            (unsigned char *)plain, sizeof plain,
                            CENTER_PUBLIC_KEY, CENTER_SECRET_KEY);
    if (plen < 0 || parse_health(plain, (size_t)plen, r) != 0) {
        close(fd);
        return NULL;
    }

    r->misses = 0;
    r->flagged = 0;

    if (pa->do_speed) speed_test(fd, r);

    close(fd);
    return NULL;
}

static int parse_endpoint(const char *s, struct client_row *r)
{
    const char *colon = strrchr(s, ':');
    if (!colon) return -1;
    size_t ip_len = (size_t)(colon - s);
    if (ip_len == 0 || ip_len >= sizeof r->ip) return -1;
    memcpy(r->ip, s, ip_len);
    r->ip[ip_len] = '\0';
    r->port = atoi(colon + 1);
    if (r->port <= 0 || r->port > 65535) return -1;

    r->seq = 0;
    r->misses = 0;
    r->flagged = 0;
    r->has_data = 0;
    r->last_ok = 0;
    r->rtt_ms = -1;
    r->throughput_mbps = -1;
    r->ts = 0;
    r->mono_s = 0;
    r->cpu_pct = 0;
    r->mem_total_kb = 0;
    r->mem_avail_kb = 0;
    r->mem_free_kb = 0;
    r->mem_used_pct = 0;
    r->disk_total_kb = 0;
    r->disk_free_kb = 0;
    r->disk_used_pct = 0;
    r->tcp_open = 0;
    return 0;
}

static int load_clients_file(const char *file)
{
    FILE *f = fopen(file, "r");
    if (!f) { logger_error("fopen: %s\n", strerror(errno)); return -1; }

    char buf[256];
    while (fgets(buf, sizeof buf, f)) {
        char *nl = strchr(buf, '\n');
        if (nl) *nl = '\0';
        if (buf[0] == '\0' || buf[0] == '#') continue;
        if (nclients >= MAX_CLIENTS) break;
        if (parse_endpoint(buf, &rows[nclients]) != 0) {
            logger_error("bad line: %s\n", buf);
            continue;
        }
        nclients++;
    }
    fclose(f);
    return 0;
}

static void usage(const char *prog)
{
    logger_error(
            "usage: %s [-i interval_sec] -c ip:port [-c ip:port ...]\n"
            "       %s [-i interval_sec] -f clients.txt\n"
            "       %s <ip> <port> [interval_sec]   (Phase 1 form)\n",
            prog, prog, prog);
}

int main(int argc, char **argv)
{
    int interval = 2;
    int rc = 2;
    const char *file = NULL;

    /* Log first, so even argument errors are saved to log_<timestamp>.txt. */
    if (logger_open() != 0) {
        fprintf(stderr, "lw-center: cannot create log file 'log_<timestamp>.txt': %s\n",
                strerror(errno));
        return 1;
    }

    /* Phase 1 compatibility: lw-center <ip> <port> [interval]. */
    if (argc >= 3 && argv[1][0] != '-') {
        char endpoint[256];
        snprintf(endpoint, sizeof endpoint, "%s:%s", argv[1], argv[2]);
        if (parse_endpoint(endpoint, &rows[0]) != 0) {
            logger_error("bad endpoint %s:%s\n", argv[1], argv[2]);
            goto done;
        }
        nclients = 1;
        if (argc >= 4) interval = atoi(argv[3]);
    } else {
        for (int i = 1; i < argc; i++) {
            if (strcmp(argv[i], "-i") == 0 && i + 1 < argc) {
                interval = atoi(argv[++i]);
            } else if (strcmp(argv[i], "-c") == 0 && i + 1 < argc) {
                if (nclients >= MAX_CLIENTS) {
                    logger_error("too many clients\n");
                    goto done;
                }
                if (parse_endpoint(argv[++i], &rows[nclients]) != 0) {
                    logger_error("bad endpoint %s\n", argv[i]);
                    goto done;
                }
                nclients++;
            } else if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) {
                file = argv[++i];
            } else {
                usage(argv[0]);
                goto done;
            }
        }
    }

    if (file && load_clients_file(file) != 0) { rc = 1; goto done; }
    if (nclients == 0) { logger_error("no clients specified\n"); goto done; }
    if (interval <= 0) interval = 2;

    if (crypto_setup() != 0) {
        logger_error("crypto_setup failed\n");
        rc = 1;
        goto done;
    }

    signal(SIGPIPE, SIG_IGN);

    /* Block SIGALRM except inside sigsuspend(), so a tick cannot be lost. */
    sigset_t alarm_set;
    sigemptyset(&alarm_set);
    sigaddset(&alarm_set, SIGALRM);
    sigprocmask(SIG_BLOCK, &alarm_set, NULL);

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = on_sig;
    if (sigaction(SIGINT, &sa, NULL) != 0 ||
        sigaction(SIGTERM, &sa, NULL) != 0) {
        logger_error("sigaction: %s\n", strerror(errno));
        rc = 1;
        goto done;
    }
    sa.sa_handler = on_alrm;
    if (sigaction(SIGALRM, &sa, NULL) != 0) {
        logger_error("sigaction: %s\n", strerror(errno));
        rc = 1;
        goto done;
    }

    struct itimerval it;
    memset(&it, 0, sizeof it);
    it.it_interval.tv_sec = interval;
    it.it_value.tv_sec    = 1;
    if (setitimer(ITIMER_REAL, &it, NULL) != 0) {
        logger_error("setitimer: %s\n", strerror(errno));
        rc = 1;
        goto done;
    }

    logger_printf("lw-center: logging to %s\n", logger_path());
    logger_printf("lw-center: probing %d clients every %ds, speed every %d ticks\n",
           nclients, interval, SPEED_EVERY);

    unsigned long seq = 0;
    while (!stop) {
        while (!tick && !stop) {
            sigset_t empty;
            sigemptyset(&empty);
            sigsuspend(&empty);
        }
        if (stop) break;

        tick = 0;
        seq++;
        int do_speed = (seq % SPEED_EVERY == 0);
        time_t tick_start = time(NULL);

        struct probe_arg args[MAX_CLIENTS];
        pthread_t tids[MAX_CLIENTS];
        int started[MAX_CLIENTS];

        for (int i = 0; i < nclients; i++) {
            rows[i].seq = seq;
            args[i].row = &rows[i];
            args[i].do_speed = do_speed;
            started[i] = (pthread_create(&tids[i], NULL,
                                         probe_worker, &args[i]) == 0);
        }
        for (int i = 0; i < nclients; i++) {
            if (started[i]) pthread_join(tids[i], NULL);
        }

        /* Update miss streaks after all workers are done (no shared state). */
        for (int i = 0; i < nclients; i++) {
            if (rows[i].has_data && rows[i].last_ok >= tick_start) {
                rows[i].misses = 0;
                rows[i].flagged = 0;
            } else {
                rows[i].misses++;
                if (rows[i].misses >= 3) rows[i].flagged = 1;
            }
        }

        pthread_mutex_lock(&stdout_lock);
        table_print(rows, nclients);
        pthread_mutex_unlock(&stdout_lock);
    }

    logger_printf("lw-center: exiting\n");
    rc = 0;

done:
    logger_close();
    return rc;
}
