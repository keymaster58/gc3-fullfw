/* Host unit test for json_escape() (src/jsonesc.c). */
#include "jsonesc.h"
#include <stdio.h>
#include <string.h>

static int pass = 0, fail = 0;
static void expect(const char *in, const char *want, const char *desc) {
    char out[256];
    json_escape(out, sizeof(out), in);
    if (strcmp(out, want) == 0) { pass++; printf("ok   %s\n", desc); }
    else { fail++; printf("FAIL %s: got [%s] want [%s]\n", desc, out, want); }
}

int main(void) {
    expect("plain", "plain", "plain text unchanged");
    expect("a\"b", "a\\\"b", "double quote escaped");
    expect("a\\b", "a\\\\b", "backslash escaped");
    expect("a\nb", "a\\nb", "newline escaped");
    expect("a\rb", "a\\rb", "carriage return escaped");
    expect("a\tb", "a\\tb", "tab escaped");
    expect("a\x01z", "a\\u0001z", "control char -> \\u");
    expect("", "", "empty string");
    expect("ümlaut", "ümlaut", "UTF-8 passes through");
    /* injection attempt: closing the string + adding a key must be neutralised */
    expect("x\",\"evil\":\"1", "x\\\",\\\"evil\\\":\\\"1", "injection neutralised");

    /* truncation must never overflow and must stay NUL-terminated */
    char small[5]; json_escape(small, sizeof(small), "aaaaaaaa");
    if (small[4] == 0 && strlen(small) <= 4) { pass++; printf("ok   truncation safe\n"); }
    else { fail++; printf("FAIL truncation\n"); }
    /* a quote that wouldn't fit as \" must not be half-written */
    char tiny[2]; json_escape(tiny, sizeof(tiny), "\"");
    if (tiny[0] == 0 || (strcmp(tiny, "") == 0)) { pass++; printf("ok   no half-escape on tiny buffer\n"); }
    else { fail++; printf("FAIL half-escape: [%s]\n", tiny); }

    printf("-----\njsonesc: %d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}
