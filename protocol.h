#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <stddef.h>

/* Normal messages (PROBE, ECHO request) fit here. */
#define SMALL_FRAME     65536
#define SMALL_PAYLOAD   (SMALL_FRAME - 4)

/* Bulk replies (1 MB sealed + 48 B overhead) need bigger frames. */
#define MAX_FRAME       (2 * 1024 * 1024)
#define MAX_PAYLOAD     (MAX_FRAME - 4)

int read_health_file(const char *path, char *buffer, size_t size, size_t *bytes_read);

int read_full(int fd, void *buffer, size_t length);

int write_full(int fd, const void *buffer, size_t length);

int send_frame(int fd, const char *payload, size_t length);

int recv_frame(int fd, char *buffer, size_t size, size_t *payload_length);

#endif

