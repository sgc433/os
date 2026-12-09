#define _POSIX_C_SOURCE 200809L

#include "protocol.h"

#include <errno.h>
#include <limits.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

enum Arguments {
    NO_ARGUMENTS,
    DATABASE_NAME,
    RECORD_NUMBER,
    RECORD_NUMBER_AND_TEXT,
    RECORD_TEXT
};

enum Response {
    STATUS_RESPONSE,
    TEXT_RESPONSE,
    NUMBER_RESPONSE,
    LIST_RESPONSE
};

struct Command {
    const char *name;
    enum Arguments arguments;
    enum Response response;
};

static const struct Command commands[] = {
    { CMD_OPEN,   DATABASE_NAME,          STATUS_RESPONSE },
    { CMD_READ,   RECORD_NUMBER,          TEXT_RESPONSE },
    { CMD_WRITE,  RECORD_NUMBER_AND_TEXT, STATUS_RESPONSE },
    { CMD_APPEND, RECORD_TEXT,            NUMBER_RESPONSE },
    { CMD_DELETE, RECORD_NUMBER,          STATUS_RESPONSE },
    { CMD_LIST,   NO_ARGUMENTS,           LIST_RESPONSE }
};

static char *positive_number_end(const char *text, long maximum)
{
    if (*text < '0' || *text > '9') {
        return NULL;
    }

    char *end;
    errno = 0;
    long number = strtol(text, &end, 10);
    if (errno == ERANGE || number == 0 || number > maximum) {
        return NULL;
    }
    return end;
}

static int connect_to_server(const char *host, const char *port)
{
    struct addrinfo hints = {
        .ai_family = AF_UNSPEC,
        .ai_socktype = SOCK_STREAM,
        .ai_flags = AI_NUMERICSERV
    };
    struct addrinfo *addresses;
    int status = getaddrinfo(host, port, &hints, &addresses);
    if (status != 0) {
        fprintf(stderr, "Не удалось определить адрес сервера: %s\n", gai_strerror(status));
        return -1;
    }

    int fd = -1;
    int saved_errno = EADDRNOTAVAIL;
    for (struct addrinfo *address = addresses; address != NULL; address = address->ai_next) {
        fd = socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (fd == -1) {
            saved_errno = errno;
            continue;
        }
        if (connect(fd, address->ai_addr, address->ai_addrlen) == 0) {
            break;
        }
        saved_errno = errno;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(addresses);
    if (fd == -1) {
        errno = saved_errno;
        perror("Не удалось подключиться к серверу");
    }
    return fd;
}

static void print_help(void)
{
    puts("open <имя базы>        Открыть или создать базу\n"
         "read <номер>           Прочитать запись\n"
         "write <номер> <текст>  Записать текст по номеру\n"
         "append <текст>         Добавить запись в конец базы\n"
         "delete <номер>         Удалить запись\n"
         "list                   Показать все записи\n"
         "help                   Показать команды\n"
         "exit                   Закрыть соединение\n"
         "Для пустой записи оставьте пробел после append или номера в write.");
}

static char *skip_spaces(char *text)
{
    return text + strspn(text, " \t");
}

static int has_no_arguments(char *args)
{
    return args == NULL || *skip_spaces(args) == '\0';
}

static int prepare_arguments(enum Arguments kind, char *args)
{
    if (kind == NO_ARGUMENTS) {
        return has_no_arguments(args);
    }
    if (args == NULL) {
        return 0;
    }
    if (kind == DATABASE_NAME) {
        return *args != '\0';
    }
    if (kind == RECORD_TEXT) {
        return 1;
    }

    char *number = skip_spaces(args);
    char *end = positive_number_end(number, INT_MAX);
    if (end == NULL) {
        return 0;
    }
    if (kind == RECORD_NUMBER) {
        if (*skip_spaces(end) != '\0') {
            return 0;
        }
        *end = '\0';
    } else {
        if (*end != ' ' && *end != '\t') {
            return 0;
        }
        *end = ' ';
    }
    if (number != args) {
        memmove(args, number, strlen(number) + 1);
    }
    return 1;
}

static int receive_response_line(int fd, char **line)
{
    int result = recv_line(fd, line);
    if (result == 0) {
        fputs("Сервер закрыл соединение.\n", stderr);
    } else if (result == -1) {
        perror("Не удалось прочитать ответ сервера");
    }
    return result;
}

static int invalid_response(void)
{
    fputs("Получен ответ сервера в неверном формате.\n", stderr);
    return -1;
}

static int print_records(int fd)
{
    char *line;
    while (receive_response_line(fd, &line) == 1) {
        if (strcmp(line, RESP_END) == 0) {
            free(line);
            return 0;
        }

        char *end = positive_number_end(line, INT_MAX);
        if (end == NULL || strncmp(end, ": ", 2) != 0) {
            free(line);
            return invalid_response();
        }
        puts(line);
        free(line);
    }
    return -1;
}

static int print_response(int fd, enum Response response)
{
    char *line;
    if (receive_response_line(fd, &line) != 1) {
        return -1;
    }

    int result = 0;
    if (strncmp(line, RESP_ERR " ", sizeof RESP_ERR) == 0 && line[sizeof RESP_ERR] != '\0') {
        fprintf(stderr, "Ошибка сервера: %s\n", line + sizeof RESP_ERR);
    } else if (response == STATUS_RESPONSE || response == LIST_RESPONSE) {
        if (strcmp(line, RESP_OK) != 0) {
            result = invalid_response();
        } else if (response == LIST_RESPONSE) {
            result = print_records(fd);
        } else {
            puts(RESP_OK);
        }
    } else if (strncmp(line, RESP_OK " ", sizeof RESP_OK) != 0) {
        result = invalid_response();
    } else {
        const char *value = line + sizeof RESP_OK;
        if (response == TEXT_RESPONSE) {
            puts(value);
        } else {
            const char *end = positive_number_end(value, INT_MAX);
            if (end == NULL || *end != '\0') {
                result = invalid_response();
            } else {
                printf("Добавлена запись №%s\n", value);
            }
        }
    }
    free(line);
    return result;
}

enum CommandResult {
    COMMAND_CONTINUE,
    COMMAND_EXIT,
    COMMAND_FAILED
};

static enum CommandResult handle_command(int fd, char *line)
{
    char *name = skip_spaces(line);
    if (*name == '\0') {
        return COMMAND_CONTINUE;
    }

    char *separator = name + strcspn(name, " \t");
    char *args = NULL;
    if (*separator != '\0') {
        *separator = '\0';
        args = separator + 1;
    }

    if (strcasecmp(name, "help") == 0 && has_no_arguments(args)) {
        print_help();
        return COMMAND_CONTINUE;
    }
    if (strcasecmp(name, "exit") == 0 && has_no_arguments(args)) {
        return COMMAND_EXIT;
    }

    for (size_t i = 0; i < sizeof commands / sizeof commands[0]; i++) {
        const struct Command *command = &commands[i];
        if (strcasecmp(name, command->name) != 0) {
            continue;
        }
        if (!prepare_arguments(command->arguments, args)) {
            fprintf(stderr, "Неверные аргументы команды %s. Введите help.\n", name);
            return COMMAND_CONTINUE;
        }

        memcpy(name, command->name, (size_t)(separator - name));
        if (command->arguments != NO_ARGUMENTS) {
            *separator = ' ';
        }
        if (send_line(fd, name) == -1) {
            perror("Не удалось отправить запрос");
            return COMMAND_FAILED;
        }
        return print_response(fd, command->response) == 0 ? COMMAND_CONTINUE : COMMAND_FAILED;
    }

    fprintf(stderr, "Неизвестная команда: %s. Введите help.\n", name);
    return COMMAND_CONTINUE;
}

static int run_session(int fd)
{
    char *line = NULL;
    size_t capacity = 0;
    int interactive = isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
    int status = EXIT_SUCCESS;

    while (1) {
        if (interactive) {
            fputs("db> ", stdout);
            fflush(stdout);
        }

        ssize_t length = getline(&line, &capacity, stdin);
        if (length == -1) {
            if (!feof(stdin)) {
                perror("Не удалось прочитать команду");
                status = EXIT_FAILURE;
            }
            break;
        }
        if (memchr(line, '\0', (size_t)length) != NULL) {
            fputs("Команда содержит нулевой байт.\n", stderr);
            continue;
        }
        if (length > 0 && line[length - 1] == '\n') {
            line[length - 1] = '\0';
        }

        enum CommandResult result = handle_command(fd, line);
        if (result != COMMAND_CONTINUE) {
            status = result == COMMAND_EXIT ? EXIT_SUCCESS : EXIT_FAILURE;
            break;
        }
    }
    free(line);
    return status;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "Использование: %s <адрес сервера> <порт>\n", argv[0]);
        return EXIT_FAILURE;
    }
    const char *port_end = positive_number_end(argv[2], 65535);
    if (port_end == NULL || *port_end != '\0') {
        fputs("Порт должен быть целым числом от 1 до 65535.\n", stderr);
        return EXIT_FAILURE;
    }

    int fd = connect_to_server(argv[1], argv[2]);
    if (fd == -1) {
        return EXIT_FAILURE;
    }
    int status = run_session(fd);
    close(fd);
    return status;
}
