#ifndef DA_UTIL_H
#define DA_UTIL_H

#include <stddef.h>
#include <stdint.h>

/* Growable byte/string buffer used by the engine and serializers. */
typedef struct da_buf {
    char *data;
    size_t len;
    size_t cap;
} da_buf;

void da_buf_init(da_buf *b);
void da_buf_free(da_buf *b);
char *da_buf_detach(da_buf *b);
void da_buf_reserve(da_buf *b, size_t extra);
void da_buf_append(da_buf *b, const char *data, size_t len);
void da_buf_puts(da_buf *b, const char *text);
void da_buf_putc(da_buf *b, char c);
void da_buf_printf(da_buf *b, const char *fmt, ...);

/*
 * Engine-internal allocation helpers. The collector ABI keeps its own
 * fallible allocation paths; the CLI engine treats OOM as fatal, like the
 * Rust process it replaces.
 */
void *da_xmalloc(size_t size);
void *da_xcalloc(size_t count, size_t size);
void *da_xrealloc(void *ptr, size_t size);
char *da_xstrdup(const char *text);
char *da_xstrndup(const char *text, size_t len);

void da_set_error(char *err, size_t errsz, const char *fmt, ...);
const char *da_os_error(int err, char *buf, size_t bufsz);

int da_read_text_file(const char *path, char **out, char *err, size_t errsz);
char *da_path_join(const char *dir, const char *name);

/*
 * Run argv[0] with argv and capture stdout. stderr is discarded. On failure
 * `err` receives a display-ready message such as
 * "lsmod exited with exit status: 1".
 */
int da_run_command(char *const argv[], char **out, char *err, size_t errsz);

/* Iterate a text buffer line by line. Returns a malloc'd copy without the
 * trailing newline (and without a trailing carriage return). */
char *da_lines_next(const char **cursor);

char *da_trim_dup(const char *text);
void da_trim_right(char *text);
int da_is_space(int c);
int da_parse_u64(const char *text, uint64_t *out);
int da_parse_u32(const char *text, uint32_t *out);
int da_validate_window(const char *window, char *err, size_t errsz);
int da_is_error_message(const char *message);
int da_ascii_contains_ci(const char *haystack, const char *needle);
int64_t da_now_sec(void);
void da_format_utc(int64_t ts_ns, char *out, size_t outsz);

#endif /* DA_UTIL_H */
