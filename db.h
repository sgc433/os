#ifndef DB_H
#define DB_H

typedef struct Database {
    char *path;
    int fd;
    int data_start;
    int *offsets;
    int slot_count;
} Database;

Database *db_open(const char *path);

int db_close(Database *db);

char *db_read(Database *db, int number);

int db_write(Database *db, int number, const char *text);

int db_append(Database *db, const char *text);

int db_delete(Database *db, int number);

int db_list(Database *db, int output_fd);

#endif
