#ifndef PROTOCOL_H
#define PROTOCOL_H

#define CMD_OPEN   "OPEN"
#define CMD_READ   "READ"
#define CMD_WRITE  "WRITE"
#define CMD_APPEND "APPEND"
#define CMD_DELETE "DELETE"
#define CMD_LIST   "LIST"

#define RESP_OK  "OK"
#define RESP_ERR "ERR"
#define RESP_END "END"


int send_line(int fd, const char *line);


int recv_line(int fd, char **line);

#endif
