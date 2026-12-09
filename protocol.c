#include "protocol.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

static int send_all(int fd, const char *data, size_t size, int flags)
{
    while (size > 0) {
        ssize_t sent = send(fd, data, size, flags | MSG_NOSIGNAL);
        if (sent == -1 && errno == EINTR) {
            continue;
        }
        if (sent <= 0) {
            if (sent == 0) {
                errno = EPIPE;
            }
            return -1;
        }
        data += sent;
        size -= (size_t)sent;
    }
    return 0;
}

/* Sends one line with its terminating newline. Returns 0 or -1. */
int send_line(int fd, const char *line)
{
    if (line == NULL || strchr(line, '\n') != NULL) {
        errno = EINVAL;
        return -1;
    }
    if (send_all(fd, line, strlen(line), MSG_MORE) == -1) {
        return -1;
    }
    return send_all(fd, "\n", 1, 0);
}

static ssize_t recv_retry(int fd, char *buffer, size_t size, int flags)
{
    ssize_t received;
    do {
        received = recv(fd, buffer, size, flags);
    } while (received == -1 && errno == EINTR);
    return received;
}

/* Returns 1 with a line to free, 0 at clean EOF, or -1 on error. */
int recv_line(int fd, char **line)
{
    if (line == NULL) {
        errno = EINVAL;
        return -1;
    }
    *line = NULL;

    char chunk[4096];
    char *buffer = NULL;
    size_t length = 0;
    size_t capacity = 0;

    for (;;) {
        /* Peek so bytes belonging to the next line stay in the socket. */
        ssize_t available = recv_retry(fd, chunk, sizeof chunk, MSG_PEEK);
        if (available == 0 && length == 0) {
            return 0;
        }
        if (available <= 0) {
            if (available == 0) {
                errno = EPROTO;
            }
            break;
        }

        const char *newline = memchr(chunk, '\n', (size_t)available);
        size_t count = newline == NULL ? (size_t)available : (size_t)(newline - chunk) + 1;
        if (count > SIZE_MAX - length) {
            errno = EOVERFLOW;
            break;
        }
        size_t needed = length + count;
        if (needed > capacity) {
            size_t new_capacity = capacity <= SIZE_MAX / 2 ? capacity * 2 : needed;
            if (new_capacity < needed) {
                new_capacity = needed;
            }
            char *grown = realloc(buffer, new_capacity);
            if (grown == NULL) {
                break;
            }
            buffer = grown;
            capacity = new_capacity;
        }

        ssize_t received = recv_retry(fd, buffer + length, count, 0);
        if (received <= 0) {
            if (received == 0) {
                errno = EPROTO;
            }
            break;
        }
        if (memchr(buffer + length, '\0', (size_t)received) != NULL) {
            errno = EPROTO;
            break;
        }
        length += (size_t)received;
        if (buffer[length - 1] == '\n') {
            buffer[length - 1] = '\0';
            *line = buffer;
            return 1;
        }
    }

    int saved_errno = errno;
    free(buffer);
    errno = saved_errno;
    return -1;
}
