/* jsonesc.h — escape a C string for embedding inside a JSON double-quoted
 * value. Pure, no allocation; safe to unit-test on a host. */
#ifndef JSONESC_H
#define JSONESC_H

#include <stddef.h>

/* Write an escaped copy of src into dst (always NUL-terminated, truncated to
 * fit dstsz). Escapes '"', '\\', and control characters (<0x20); raw UTF-8
 * bytes (>=0x80) pass through unchanged. */
void json_escape(char *dst, size_t dstsz, const char *src);

#endif /* JSONESC_H */
