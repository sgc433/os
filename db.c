#include "db.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int read_all(int fd, char *buffer, size_t size)
{
    while (size > 0) {
        ssize_t count = read(fd, buffer, size);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            if (count == 0) {
                errno = EIO;
            }
            return -1;
        }
        buffer += count;
        size -= (size_t)count;
    }
    return 0;
}

static int write_text(int fd, const char *buffer)
{
    size_t size = strlen(buffer);
    while (size > 0) {
        ssize_t count = write(fd, buffer, size);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            if (count == 0) {
                errno = EIO;
            }
            return -1;
        }
        buffer += count;
        size -= (size_t)count;
    }
    return 0;
}

static int write_line(int fd, const char *prefix, const char *text)
{
    if (write_text(fd, prefix) == -1 || write_text(fd, text) == -1) {
        return -1;
    }
    return write_text(fd, "\n");
}

static int read_field(int fd, char *buffer, size_t size, char delimiter)
{
    for (size_t i = 0; i < size; i++) {
        if (read_all(fd, &buffer[i], 1) == -1) {
            return -1;
        }
        if (buffer[i] == delimiter) {
            buffer[i] = '\0';
            return 0;
        }
        if (buffer[i] == '\n' || buffer[i] == '\0') {
            break;
        }
    }
    errno = EINVAL;
    return -1;
}

Database *db_open(const char *path)
{
    int fd = open(path, O_RDWR);
    if (fd == -1 && errno == ENOENT) {
        fd = open(path, O_RDWR | O_CREAT | O_EXCL, 0666);
        if (fd == -1 && errno == EEXIST) {
            fd = open(path, O_RDWR);
        } else if (fd != -1 && (write_text(fd, "INDEX\nDATA\n") == -1 ||
                                lseek(fd, 0, SEEK_SET) == -1)) {
            int saved_errno = errno;
            close(fd);
            unlink(path);
            errno = saved_errno;
            return NULL;
        }
    }
    if (fd == -1) {
        return NULL;
    }

    Database *db = calloc(1, sizeof *db);
    if (db == NULL) {
        close(fd);
        return NULL;
    }
    db->fd = fd;

    char line[64];
    while (read_field(fd, line, sizeof line, '\n') == 0) {
        if (strcmp(line, "INDEX") == 0) {
            continue;
        }
        if (strcmp(line, "DATA") == 0) {
            db->path = malloc(strlen(path) + 1);
            if (db->path == NULL) {
                break;
            }
            strcpy(db->path, path);
            db->data_start = (int)lseek(fd, 0, SEEK_CUR);
            return db;
        }

        char *value = strchr(line, ' ');
        if (value == NULL) {
            errno = EINVAL;
            break;
        }
        value++;

        int *offsets = realloc(db->offsets,
                               ((size_t)db->slot_count + 1) * sizeof *offsets);
        if (offsets == NULL) {
            break;
        }

        db->offsets = offsets;
        db->offsets[db->slot_count] = strcmp(value, "-") == 0
            ? -1
            : (int)strtol(value, NULL, 10);
        db->slot_count++;
    }

    int saved_errno = errno;
    db_close(db);
    errno = saved_errno;
    return NULL;
}

int db_close(Database *db)
{
    if (db == NULL) {
        errno = EINVAL;
        return -1;
    }

    int fd = db->fd;
    free(db->offsets);
    free(db->path);
    free(db);

    return close(fd);
}

char *db_read(Database *db, int number)
{
    if (db == NULL || number < 1) {
        errno = EINVAL;
        return NULL;
    }
    int offset = number <= db->slot_count ? db->offsets[number - 1] : -1;
    if (offset == -1) {
        errno = ENOENT;
        return NULL;
    }

    if (db->data_start < 0 || offset > INT_MAX - db->data_start) {
        errno = EOVERFLOW;
        return NULL;
    }
    int position = db->data_start + offset;
    if (lseek(db->fd, position, SEEK_SET) == -1) {
        return NULL;
    }

    char digits[64];
    if (read_field(db->fd, digits, sizeof digits, ':') == -1) {
        return NULL;
    }
    char *end;
    errno = 0;
    long length = strtol(digits, &end, 10);
    if (digits[0] < '0' || digits[0] > '9' || *end != '\0' ||
        length > INT_MAX || errno == ERANGE) {
        errno = EINVAL;
        return NULL;
    }

    size_t size = (size_t)length + 1;
    char *text = malloc(size);
    if (text == NULL) {
        return NULL;
    }

    if (read_all(db->fd, text, size) == 0) {
        if (text[length] == '\n') {
            text[length] = '\0';
            return text;
        }
        errno = EINVAL;
    }
    free(text);
    return NULL;
}

static int db_save_record(Database *db, int number, const char *text)
{
    struct stat info;
    if (fstat(db->fd, &info) == -1) {
        return -1;
    }

    int count = number > db->slot_count ? number : db->slot_count;
    char **records = calloc((size_t)count, sizeof *records);
    int *offsets = calloc((size_t)count, sizeof *offsets);
    char *temp_path = malloc(strlen(db->path) + sizeof ".tmp");
    if (records == NULL || offsets == NULL || temp_path == NULL) {
        free(records);
        free(offsets);
        free(temp_path);
        errno = ENOMEM;
        return -1;
    }
    strcpy(temp_path, db->path);
    strcat(temp_path, ".tmp");

    int fd = open(temp_path, O_RDWR | O_CREAT | O_EXCL, 0600);
    int result = fd == -1 ? -1 : write_text(fd, "INDEX\n");
    int data_size = 0;

    for (int i = 0; i < count && result == 0; i++) {
        const char *entry = NULL;
        if (i == number - 1) {
            entry = text;
        } else if (i >= db->slot_count) {
            entry = "";
        } else if (db->offsets[i] != -1) {
            records[i] = db_read(db, i + 1);
            if (records[i] == NULL) {
                result = -1;
                break;
            }
            entry = records[i];
        }

        char line[64];
        if (entry == NULL) {
            offsets[i] = -1;
            snprintf(line, sizeof line, "%d -\n", i + 1);
        } else {
            int length = snprintf(NULL, 0, "%zu:%s\n", strlen(entry), entry);
            if (length < 0 || length > INT_MAX - data_size) {
                errno = EOVERFLOW;
                result = -1;
                break;
            }
            offsets[i] = data_size;
            data_size += length;
            snprintf(line, sizeof line, "%d %d\n", i + 1, offsets[i]);
        }

        result = write_text(fd, line);
    }

    long data_start = -1;
    if (result == 0 && write_text(fd, "DATA\n") == 0) {
        data_start = lseek(fd, 0, SEEK_CUR);
    }
    if (data_start > INT_MAX - data_size) {
        errno = EOVERFLOW;
        result = -1;
    } else if (data_start == -1) {
        result = -1;
    }
    for (int i = 0; i < count && result == 0; i++) {
        if (offsets[i] != -1) {
            const char *entry = i == number - 1 ? text : records[i];
            if (entry == NULL) {
                entry = "";
            }
            char prefix[32];
            snprintf(prefix, sizeof prefix, "%zu:", strlen(entry));
            result = write_line(fd, prefix, entry);
        }
    }

    if (result == 0 && (chmod(temp_path, info.st_mode & 0777) == -1 ||
                        rename(temp_path, db->path) == -1)) {
        result = -1;
    }
    int saved_errno = errno;
    for (int i = 0; i < db->slot_count; i++) {
        free(records[i]);
    }
    free(records);
    if (result == 0) {
        close(db->fd);
        free(db->offsets);
        db->fd = fd;
        db->offsets = offsets;
        db->slot_count = count;
        db->data_start = (int)data_start;
    } else {
        if (fd != -1) {
            close(fd);
            unlink(temp_path);
        }
        free(offsets);
    }
    free(temp_path);
    errno = saved_errno;
    return result;
}

int db_write(Database *db, int number, const char *text)
{
    if (db == NULL || number < 1 || text == NULL || strchr(text, '\n') != NULL) {
        errno = EINVAL;
        return -1;
    }
    return db_save_record(db, number, text);
}

int db_append(Database *db, const char *text)
{
    if (db == NULL || db->slot_count == INT_MAX) {
        errno = db == NULL ? EINVAL : EOVERFLOW;
        return -1;
    }

    int number = db->slot_count + 1;
    return db_write(db, number, text) == 0 ? number : -1;
}

int db_delete(Database *db, int number)
{
    if (db == NULL || number < 1) {
        errno = EINVAL;
        return -1;
    }
    if (number > db->slot_count || db->offsets[number - 1] == -1) {
        errno = ENOENT;
        return -1;
    }
    return db_save_record(db, number, NULL);
}

int db_list(Database *db, int output_fd)
{
    if (db == NULL) {
        errno = EINVAL;
        return -1;
    }
    for (int i = 0; i < db->slot_count; i++) {
        if (db->offsets[i] == -1) {
            continue;
        }
        char *text = db_read(db, i + 1);
        if (text == NULL) {
            return -1;
        }
        char prefix[32];
        snprintf(prefix, sizeof prefix, "%d: ", i + 1);
        int result = write_line(output_fd, prefix, text);
        free(text);
        if (result == -1) {
            return -1;
        }
    }
    return 0;
}
