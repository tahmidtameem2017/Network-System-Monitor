#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <stdint.h>
#include <ctype.h>
#include <arpa/inet.h>
#include <sys/socket.h>

#include "protocol.h"

volatile sig_atomic_t stop_requested = 0;


// Handle termination signals
void handle_signal(int sig)
{
    (void)sig;
    stop_requested = 1;
}


// Validate and convert the port number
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


// Check that the request is PROBE followed by a sequence number
static int valid_probe(const char *buffer, size_t length)
{
    const char prefix[] = "PROBE ";
    size_t prefix_length = sizeof(prefix) - 1;

    if (length <= prefix_length + 1 ||
        memcmp(buffer, prefix, prefix_length) != 0 ||
        buffer[length - 1] != '\n') {
        return 0;
    }

    for (size_t i = prefix_length; i < length - 1; i++) {
        if (!isdigit((unsigned char)buffer[i])) {
            return 0;
        }
    }

    return 1;
}


// Build the reply header and append health data
static int build_reply(const char *probe, size_t probe_length,
                       const char *health_data, size_t health_length,
                       char *reply, size_t reply_size,
                       size_t *reply_length)
{
    const char prefix[] = "PROBE ";
    const char response_prefix[] = "REPLY ";
    size_t sequence_length = probe_length - (sizeof(prefix) - 1) - 1;
    size_t header_length = sizeof(response_prefix) - 1 +
                           sequence_length + 1;

    if (probe_length <= sizeof(prefix) ||
        header_length + health_length > MAX_PAYLOAD ||
        header_length + health_length > reply_size) {
        errno = EMSGSIZE;
        return -1;
    }

    memcpy(reply, response_prefix, sizeof(response_prefix) - 1);

    memcpy(reply + sizeof(response_prefix) - 1,
           probe + sizeof(prefix) - 1,
           sequence_length);

    reply[header_length - 1] = '\n';

    memcpy(reply + header_length, health_data, health_length);

    *reply_length = header_length + health_length;

    return 0;
}


int main(int argc, char *argv[])
{
    int server_fd;
    int client_fd;
    int port;
    int opt = 1;

    struct sockaddr_in address;

    char buffer[MAX_FRAME + 1];
    char health_data[MAX_PAYLOAD + 1];
    char reply[MAX_FRAME + 1];

    size_t health_length;
    size_t reply_length;
    size_t received_length;

    // Check command-line arguments
    if (argc != 3) {
        fprintf(stderr, "Usage: %s <port> <health_file_path>\n",
                argv[0]);
        return 2;
    }

    if (parse_port(argv[1], &port) == -1) {
        fprintf(stderr, "Invalid port number\n");
        return 2;
    }

    // Register termination signals
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);

    if (sigaction(SIGINT, &sa, NULL) == -1 ||
        sigaction(SIGTERM, &sa, NULL) == -1) {
        perror("sigaction");
        return 1;
    }

    // Create TCP socket
    server_fd = socket(AF_INET, SOCK_STREAM, 0);

    if (server_fd == -1) {
        perror("socket");
        return 1;
    }

    // Allow reuse of the address
    if (setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR,
                   &opt, sizeof(opt)) == -1) {
        perror("setsockopt");
        close(server_fd);
        return 1;
    }

    // Configure server address
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons((uint16_t)port);

    // Bind socket
    if (bind(server_fd, (struct sockaddr *)&address,
             sizeof(address)) == -1) {
        perror("bind");
        close(server_fd);
        return 1;
    }

    // Listen for connections
    if (listen(server_fd, 5) == -1) {
        perror("listen");
        close(server_fd);
        return 1;
    }

    // One startup line
    printf("lw-client listening on port %d\n", port);
    fflush(stdout);

    // Main server loop
    while (!stop_requested) {

        client_fd = accept(server_fd, NULL, NULL);

        if (client_fd == -1) {
            if (errno == EINTR && stop_requested) {
                break;
            }

            if (errno == EINTR) {
                continue;
            }

            perror("accept");
            continue;
        }

        // Receive frames from the center
        while (!stop_requested) {

            if (recv_frame(client_fd, buffer, sizeof(buffer),
                           &received_length) == -1) {
                if (!stop_requested &&
                    errno != ECONNRESET && errno != EINTR) {
                    perror("recv_frame");
                }
                break;
            }

            // Validate PROBE message
            if (!valid_probe(buffer, received_length)) {
                fprintf(stderr, "Invalid PROBE message\n");
                break;
            }

            // Read the health file
            if (read_health_file(argv[2], health_data,
                                 sizeof(health_data),
                                 &health_length) == -1) {
                break;
            }

            // Build REPLY message
            if (build_reply(buffer, received_length,
                            health_data, health_length,
                            reply, sizeof(reply),
                            &reply_length) == -1) {
                perror("build_reply");
                break;
            }

            // Send the reply frame
            if (send_frame(client_fd, reply, reply_length) == -1) {
                perror("send_frame");
                break;
            }
        }

        if (close(client_fd) == -1) {
            perror("close client socket");
        }
    }

    // Shutdown
    if (close(server_fd) == -1) {
        perror("close server socket");
        return 1;
    }

    return 0;
}


