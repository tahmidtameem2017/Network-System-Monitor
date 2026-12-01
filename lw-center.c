#include "protocol.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/time.h>

static volatile sig_atomic_t timer_expired = 0;
static volatile sig_atomic_t stop_requested = 0;

static void handle_alarm_signal(int signal_number)
{
    (void)signal_number;
    timer_expired = 1;
}

static void handle_termination_signal(int signal_number)
{
    (void)signal_number;
    stop_requested = 1;
}

static double monotonic_seconds(void)
{
    struct timespec current_time;
    clock_gettime(CLOCK_MONOTONIC, &current_time);
    return (double)current_time.tv_sec + (double)current_time.tv_nsec / 1e9;
}

static void print_timestamp(void)
{
    time_t current_time = time(NULL);
    struct tm local_time;
    localtime_r(&current_time, &local_time);
    printf("[%02d:%02d:%02d] ",
           local_time.tm_hour, local_time.tm_min, local_time.tm_sec);
}

static int connect_client(const char *ip_address, int port_number)
{
    int socket_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (socket_fd < 0) return -1;

    struct timeval socket_timeout = { 1, 0 };
    setsockopt(socket_fd, SOL_SOCKET, SO_RCVTIMEO,
               &socket_timeout, sizeof socket_timeout);
    setsockopt(socket_fd, SOL_SOCKET, SO_SNDTIMEO,
               &socket_timeout, sizeof socket_timeout);

    struct sockaddr_in server_address;
    memset(&server_address, 0, sizeof server_address);
    server_address.sin_family = AF_INET;
    server_address.sin_port   = htons((unsigned short)port_number);

    int address_parse_result = inet_pton(AF_INET, ip_address,
                                         &server_address.sin_addr);
    if (address_parse_result != 1) { close(socket_fd); return -1; }

    int connect_result = connect(socket_fd,
                                 (struct sockaddr *)&server_address,
                                 sizeof server_address);
    if (connect_result != 0) { close(socket_fd); return -1; }

    return socket_fd;
}

static void print_payload_lines(const char *payload, size_t payload_length)
{
    size_t line_start = 0;
    while (line_start < payload_length) {
        size_t line_end = line_start;
        while (line_end < payload_length && payload[line_end] != '\n') {
            line_end++;
        }
        printf("  %.*s\n", (int)(line_end - line_start), payload + line_start);
        line_start = (line_end < payload_length) ? line_end + 1 : line_end;
    }
    fflush(stdout);
}

static void run_single_probe(const char *ip_address, int port_number,
                             unsigned long sequence_number)
{
    int socket_fd = connect_client(ip_address, port_number);
    if (socket_fd < 0) {
        print_timestamp();
        printf("client %s:%d seq=%lu CONNECT_FAILED\n",
               ip_address, port_number, sequence_number);
        fflush(stdout);
        return;
    }

    char request[64];
    int request_length = snprintf(request, sizeof request,
                                  "PROBE %lu\n", sequence_number);
    if (request_length <= 0 ||
        (size_t)request_length >= sizeof request) {
        close(socket_fd);
        return;
    }

    double start_time = monotonic_seconds();
    int send_result = send_frame(socket_fd, request, (size_t)request_length);
    if (send_result != 0) {
        print_timestamp();
        printf("client %s:%d seq=%lu SEND_FAILED\n",
               ip_address, port_number, sequence_number);
        fflush(stdout);
        close(socket_fd);
        return;
    }

    char response_buffer[MAX_PAYLOAD + 1];
    size_t response_length = 0;
    int receive_result = recv_frame(socket_fd, response_buffer,
                                    sizeof response_buffer, &response_length);
    if (receive_result != 0) {
        int saved_errno = errno;
        print_timestamp();
        if (saved_errno == EAGAIN || saved_errno == EWOULDBLOCK) {
            printf("client %s:%d seq=%lu TIMEOUT\n",
                   ip_address, port_number, sequence_number);
        } else {
            printf("client %s:%d seq=%lu RECV_FAILED: %s\n",
                   ip_address, port_number, sequence_number,
                   strerror(saved_errno));
        }
        fflush(stdout);
        close(socket_fd);
        return;
    }

    double round_trip_ms = (monotonic_seconds() - start_time) * 1000.0;
    close(socket_fd);

    print_timestamp();
    printf("client %s:%d seq=%lu rtt=%.1fms\n",
           ip_address, port_number, sequence_number, round_trip_ms);
    print_payload_lines(response_buffer, response_length);
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s <ip> <port> [interval_sec]\n", argv[0]);
        return 2;
    }

    const char *ip_address  = argv[1];
    int port_number         = atoi(argv[2]);
    int probe_interval      = (argc >= 4) ? atoi(argv[3]) : 2;

    if (port_number <= 0 || port_number > 65535) {
        fprintf(stderr, "lw-center: bad port %s\n", argv[2]);
        return 2;
    }
    if (probe_interval <= 0) probe_interval = 2;

    signal(SIGPIPE, SIG_IGN);

    struct sigaction signal_action;
    memset(&signal_action, 0, sizeof signal_action);
    sigemptyset(&signal_action.sa_mask);
    signal_action.sa_flags   = SA_RESTART;
    signal_action.sa_handler = handle_termination_signal;
    if (sigaction(SIGINT, &signal_action, NULL) != 0 ||
        sigaction(SIGTERM, &signal_action, NULL) != 0) {
        perror("sigaction");
        return 1;
    }
    signal_action.sa_handler = handle_alarm_signal;
    if (sigaction(SIGALRM, &signal_action, NULL) != 0) {
        perror("sigaction");
        return 1;
    }

    struct itimerval probe_timer;
    memset(&probe_timer, 0, sizeof probe_timer);
    probe_timer.it_interval.tv_sec = probe_interval;
    probe_timer.it_value.tv_sec    = 1;

    int timer_result = setitimer(ITIMER_REAL, &probe_timer, NULL);
    if (timer_result != 0) { perror("setitimer"); return 1; }

    print_timestamp();
    printf("lw-center: probing %s:%d every %ds\n",
           ip_address, port_number, probe_interval);
    fflush(stdout);

    unsigned long sequence_number = 0;
    while (!stop_requested) {
        pause();
        if (stop_requested) break;
        if (timer_expired) {
            timer_expired = 0;
            run_single_probe(ip_address, port_number, ++sequence_number);
        }
    }

    print_timestamp();
    printf("lw-center: exiting\n");
    return 0;
}
