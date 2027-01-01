#pragma once
#include <stdbool.h>
void hl_log_open(const char *path, bool to_stdout);
void hl_log_running(bool on);
void hl_log_flush(void);
void hl_log_close(void);
void hl_log_stream_open(void);   /* SW2XBOX_LOGSTREAM=ip:port: lines over TCP too */
void hl_log_line(const char *tag, const char *msg);
