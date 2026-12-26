/* jsonesc.c — see include/jsonesc.h. */

#include "jsonesc.h"
#include <stdio.h>
#include <string.h>

void json_escape(char *dst, size_t dstsz, const char *src)
{
    size_t j = 0;
    if (dstsz == 0) return;
    if (!src) src = "";
    for (size_t i = 0; src[i]; i++) {
        unsigned char c = (unsigned char)src[i];
        char ub[7]; const char *rep = NULL;
        switch (c) {
            case '"':  rep = "\\\""; break;
            case '\\': rep = "\\\\"; break;
            case '\n': rep = "\\n";  break;
            case '\r': rep = "\\r";  break;
            case '\t': rep = "\\t";  break;
            default: if (c < 0x20) { snprintf(ub, sizeof(ub), "\\u%04x", c); rep = ub; } break;
        }
        if (rep) { size_t rl = strlen(rep); if (j + rl + 1 > dstsz) break; memcpy(dst + j, rep, rl); j += rl; }
        else     { if (j + 2 > dstsz) break; dst[j++] = (char)c; }
    }
    dst[j] = 0;
}
