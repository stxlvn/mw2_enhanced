#pragma once

// Log file: <game dir>\mw2coop\mw2coop.log. Safe to call from any thread.
void log_open(void);
void log_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void log_raw(const char *text);
// The log's file, for a writer that must not wait for the log's lock (hang.c). Each write goes to the end of the file in one piece (it is opened for appending).
void *log_file_handle(void);
// The console can mirror every log line (its "show the mod's messages" option); NULL turns it off.
void log_set_mirror(void (*mirror)(const char *line));
