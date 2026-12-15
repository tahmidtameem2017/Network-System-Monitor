#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <arpa/inet.h>
#include <sys/socket.h>

#include "protocol.h"


// Read health information from a file
int read_health_file(const char *path, char *buffer,
                     size_t size, size_t *bytes_read)
{
    if (path == NULL || buffer == NULL ||
        bytes_read == NULL || size < 2) {
        errno = EINVAL;
        return -1;
    }

    FILE *file = fopen(path, "r");

    if (file == NULL) {
        perror("fopen");
        return -1;
    }

    size_t bytes = fread(buffer, 1, size - 1, file);

    if (ferror(file)) {
        perror("fread");
        fclose(file);
        return -1;
    }

    // Check whether the file is larger than the buffer
    if (bytes == size - 1 && fgetc(file) != EOF) {
        fprintf(stderr, "Health file is too large\n");
        fclose(file);
        errno = EMSGSIZE;
        return -1;
    }

    if (fclose(file) == EOF) {
        perror("fclose");
        return -1;
    }

    if (bytes == 0) {
        fprintf(stderr, "Health file is empty\n");
        errno = EINVAL;
        return -1;
    }

    buffer[bytes] = '\0';
    *bytes_read = bytes;

    return 0;
}


// Read exactly the requested number of bytes
int read_full(int fd, void *buffer, size_t length)
{
    size_t total = 0;
    char *ptr = buffer;

    while (total < length) {
        ssize_t n = recv(fd, ptr + total, length - total, 0);

        if (n == 0) {
            errno = ECONNRESET;
            return -1;
        }

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }

            return -1;
        }

        total += (size_t)n;
    }

    return 0;
}


// Write exactly the requested number of bytes
int write_full(int fd, const void *buffer, size_t length)
{
    size_t total = 0;
    const char *ptr = buffer;

    while (total < length) {
        ssize_t n = send(fd, ptr + total,
                         length - total, MSG_NOSIGNAL);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }

            return -1;
        }

        if (n == 0) {
            errno = EPIPE;
            return -1;
        }

        total += (size_t)n;
    }

    return 0;
}


// Send a frame: 4-byte length + payload
int send_frame(int fd, const char *payload, size_t length)
{
    if (length > MAX_PAYLOAD ||
        (payload == NULL && length > 0)) {
        errno = EMSGSIZE;
        return -1;
    }

    uint32_t network_length = htonl((uint32_t)length);

    if (write_full(fd, &network_length,
                   sizeof(network_length)) == -1) {
        return -1;
    }

    if (length > 0) {
        if (write_full(fd, payload, length) == -1) {
            return -1;
        }
    }

    return 0;
}


// Receive a frame: 4-byte length + payload
int recv_frame(int fd, char *buffer,
               size_t size, size_t *payload_length)
{
    if (buffer == NULL || payload_length == NULL ||
        size == 0) {
        errno = EINVAL;
        return -1;
    }

    uint32_t network_length;

    if (read_full(fd, &network_length,
                  sizeof(network_length)) == -1) {
        return -1;
    }

    uint32_t frame_length = ntohl(network_length);

    if (frame_length > MAX_PAYLOAD ||
        (size_t)frame_length >= size) {
        errno = EMSGSIZE;
        return -1;
    }

    if (frame_length > 0) {
        if (read_full(fd, buffer, frame_length) == -1) {
            return -1;
        }
    }

    buffer[frame_length] = '\0';
    *payload_length = frame_length;

    return 0;
}


