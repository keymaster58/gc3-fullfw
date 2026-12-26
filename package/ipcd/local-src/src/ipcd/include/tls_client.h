/* tls_client.h — tiny TLS 1.2 client for ipcd, backed by mbedTLS.
 *
 * A blocking, verified HTTPS/TLS client reused by the Telegram action and,
 * later, by SMTP / HTTPS webhooks / MQTTS. Certificates are verified against
 * a bundled set of major CA roots (see src/tls/ca_bundle.h); the server name
 * is sent via SNI and checked against the certificate.
 */
#ifndef TLS_CLIENT_H
#define TLS_CLIENT_H

#include <stddef.h>

typedef struct tls_conn tls_conn;

/* Resolve host, connect to port, run the TLS handshake and verify the peer
 * certificate against the bundled roots (hostname checked via SNI). Returns a
 * handle on success, NULL on any failure (reason logged to stderr). */
tls_conn *tls_connect(const char *host, int port, int timeout_s);

/* Write the whole buffer. Returns 0 on success, -1 on error. */
int  tls_write_all(tls_conn *c, const void *buf, size_t len);

/* Read up to cap bytes. Returns >0 bytes read, 0 on clean close, -1 on error. */
int  tls_read(tls_conn *c, void *buf, size_t cap);

/* Send close_notify (best effort) and free everything. */
void tls_close(tls_conn *c);

#endif /* TLS_CLIENT_H */
