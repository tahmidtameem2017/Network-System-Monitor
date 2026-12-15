#include "protocol.h"
#include "crypto.h"
#include "keys.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <stdint.h>
#include <ctype.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/socket.h>

static volatile sig_atomic_t stop = 0;
static void on_sig(int s) { (void)s; stop = 1; }

/* Validate and convert the port number. */
static int parse_port(const char *text, int *port)
{
    char *end;
    long value;

    errno = 0;
    value = strtol(text, &end, 10);
    if (errno != 0 || *text == '\0' || *end != '\0' ||
        value < 1 || value > 65535) {
        return -1;
    }
    *port = (int)value;
    return 0;
}

/* Seal `plaintext` with the center's public key and send as one frame. */
static int send_sealed(int fd, const void *plaintext, size_t plaintext_len,
                       unsigned char *seal_buf, size_t seal_cap)
{
    if (plaintext_len + SEAL_OVERHEAD > seal_cap) return -1;

    int rc = crypto_seal(plaintext, plaintext_len, seal_buf, seal_cap,
                         CENTER_PUBLIC_KEY);
    if (rc != 0) return -1;

    size_t sealed_len = plaintext_len + crypto_box_SEALBYTES;
    return send_frame(fd, (const char *)seal_buf, sealed_len);
}

/* Strictly parse "PROBE <seq>\n". */
static int parse_probe(const char *req, size_t len, unsigned long *seq)
{
    int consumed = 0;
    if (sscanf(req, "PROBE %lu%n", seq, &consumed) != 1) return 0;
    return consumed > 0 && (size_t)consumed + 1 == len &&
           req[consumed] == '\n';
}

/* Strictly parse "ECHO <seq> <n>\n" and check the payload length. */
static int parse_echo(const char *req, size_t len, unsigned long *seq,
                      size_t *nbytes)
{
    int consumed = 0;
    if (sscanf(req, "ECHO %lu %zu%n", seq, nbytes, &consumed) != 2) return 0;
    if (consumed <= 0 || (size_t)consumed + 1 > len) return 0;
    if (req[consumed] != '\n') return 0;
    return len - (size_t)consumed - 1 == *nbytes;
}

/* Strictly parse "BULK <seq> <n>\n". */
static int parse_bulk(const char *req, size_t len, unsigned long *seq,
                      size_t *nbytes)
{
    int consumed = 0;
    if (sscanf(req, "BULK %lu %zu%n", seq, nbytes, &consumed) != 2) return 0;
    return consumed > 0 && (size_t)consumed + 1 == len &&
           req[consumed] == '\n';
}

static int handle_probe(int fd, const char *health_path, unsigned long seq,
                        unsigned char *seal_buf, size_t seal_cap)
{
    char plain[SMALL_PAYLOAD];
    int hdr = snprintf(plain, sizeof plain, "REPLY %lu\n", seq);
    if (hdr < 0) return -1;
    size_t used = (size_t)hdr;

    FILE *f = fopen(health_path, "r");
    if (!f) {
        const char *msg = "error=no_health_file\n";
        size_t m = strlen(msg);
        if (used + m > sizeof plain) m = sizeof plain - used;
        memcpy(plain + used, msg, m);
        used += m;
        return send_sealed(fd, plain, used, seal_buf, seal_cap);
    }

    char chunk[512];
    size_t got;
    while ((got = fread(chunk, 1, sizeof chunk, f)) > 0) {
        if (used + got > sizeof plain) break;   /* truncate */
        memcpy(plain + used, chunk, got);
        used += got;
    }
    fclose(f);
    return send_sealed(fd, plain, used, seal_buf, seal_cap);
}

static int handle_echo(int fd, const char *payload, size_t payload_len,
                       unsigned char *seal_buf, size_t seal_cap)
{
    /* Payload is already "ECHO <seq> <n>\n<n bytes>". Echo back verbatim. */
    return send_sealed(fd, payload, payload_len, seal_buf, seal_cap);
}

static int handle_bulk(int fd, unsigned long seq, size_t nbytes,
                       unsigned char *plain_bulk, size_t plain_cap,
                       unsigned char *seal_buf, size_t seal_cap)
{
    if (nbytes > plain_cap) return -1;

    int hdr = snprintf((char *)plain_bulk, 64, "BULK %lu %zu\n", seq, nbytes);
    if (hdr < 0) return -1;

    size_t total = (size_t)hdr + nbytes;
    if (total > plain_cap) return -1;

    /* Fill with zeros — encryption is the point, not the data. */
    memset(plain_bulk + hdr, 0, nbytes);

    return send_sealed(fd, plain_bulk, total, seal_buf, seal_cap);
}

static int serve_one(int cfd, const char *health_path, char *req,
                     size_t req_cap, unsigned char *seal_buf, size_t seal_cap,
                     unsigned char *plain_bulk, size_t plain_cap)
{
    for (;;) {
        size_t req_len = 0;
        if (recv_frame(cfd, req, req_cap, &req_len) != 0) return 0;

        unsigned long seq = 0;
        size_t nbytes = 0;

        if (parse_probe(req, req_len, &seq)) {
            if (handle_probe(cfd, health_path, seq, seal_buf, seal_cap) != 0)
                return 0;
        } else if (parse_echo(req, req_len, &seq, &nbytes)) {
            if (handle_echo(cfd, req, req_len, seal_buf, seal_cap) != 0)
                return 0;
        } else if (parse_bulk(req, req_len, &seq, &nbytes)) {
            if (handle_bulk(cfd, seq, nbytes, plain_bulk, plain_cap,
                            seal_buf, seal_cap) != 0)
                return 0;
        } else {
            const char *err = "ERROR bad_request\n";
            unsigned char sbuf[128 + crypto_box_SEALBYTES];
            if (crypto_seal((const unsigned char *)err, strlen(err), sbuf,
                            sizeof sbuf, CENTER_PUBLIC_KEY) == 0) {
                send_frame(cfd, (const char *)sbuf,
                           strlen(err) + crypto_box_SEALBYTES);
            }
            return 0;
        }
    }
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s <port> <health_path>\n", argv[0]);
        return 2;
    }

    int port;
    if (parse_port(argv[1], &port) != 0) {
        fprintf(stderr, "Invalid port number\n");
        return 2;
    }
    const char *health_path = argv[2];

    if (crypto_setup() != 0) { fprintf(stderr, "crypto_setup failed\n"); return 1; }

    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT,  on_sig);
    signal(SIGTERM, on_sig);

    /* Bulk buffers live on the heap: 2 MB each is too much for the stack. */
    unsigned char *seal_buf   = malloc(MAX_PAYLOAD);
    unsigned char *plain_bulk = malloc(MAX_PAYLOAD);
    char          *req        = malloc(MAX_PAYLOAD + 1);
    if (!seal_buf || !plain_bulk || !req) {
        fprintf(stderr, "malloc failed\n");
        free(seal_buf);
        free(plain_bulk);
        free(req);
        return 1;
    }

    int sfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sfd < 0) { perror("socket"); return 1; }
    int one = 1;
    setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port        = htons((unsigned short)port);

    if (bind(sfd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        perror("bind");
        close(sfd);
        return 1;
    }
    if (listen(sfd, 16) != 0) {
        perror("listen");
        close(sfd);
        return 1;
    }

    printf("lw-client listening on port %d, health=%s, crypto=sealed\n",
           port, health_path);
    fflush(stdout);

    while (!stop) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(sfd, &rfds);
        struct timeval tv = { 1, 0 };
        int ready = select(sfd + 1, &rfds, NULL, NULL, &tv);
        if (ready < 0) {
            if (errno == EINTR) continue;
            perror("select");
            break;
        }
        if (ready == 0) continue;

        struct sockaddr_in ca;
        socklen_t cl = sizeof ca;
        int cfd = accept(sfd, (struct sockaddr *)&ca, &cl);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            perror("accept");
            break;
        }

        char ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &ca.sin_addr, ip, sizeof ip);
        printf("lw-client: center %s:%d connected\n", ip, ntohs(ca.sin_port));
        fflush(stdout);

        serve_one(cfd, health_path, req, MAX_PAYLOAD + 1,
                  seal_buf, MAX_PAYLOAD, plain_bulk, MAX_PAYLOAD);
        close(cfd);
        printf("lw-client: center disconnected\n");
        fflush(stdout);
    }

    free(seal_buf);
    free(plain_bulk);
    free(req);
    close(sfd);
    return 0;
}

