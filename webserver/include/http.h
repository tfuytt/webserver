#ifndef HTTP_H
#define HTTP_H

#include <stddef.h>

void send_http_response(int client_fd, const char *status, const char *content_type,
                        const char *body, size_t body_len);
void sendfile_response(int client_fd, const char *status, const char *content_type,
                       const char *filename, size_t file_len);
const char *get_content_type(const char *filename);
int read_file_to_body(const char *filename, char **out_body, size_t *out_len);

#endif