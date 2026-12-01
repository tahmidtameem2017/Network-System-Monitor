#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <stddef.h>

#define MAX_FRAME 65536
#define MAX_PAYLOAD 65532

int read_health_file(const char *path, char *buffer, size_t size, size_t *bytes_read);

int read_full(int fd, void *buffer, size_t length);

int write_full(int fd, const void *buffer, size_t length);

int send_frame(int fd, const char *payload, size_t length);

int recv_frame(int fd, char *buffer, size_t size, size_t *payload_length);

#endif

