/* tls_client.c — see include/tls_client.h.
 *
 * Minimal blocking TLS 1.2 client on mbedTLS. The CA roots are compiled in
 * (src/tls/ca_bundle.h) and parsed once; each connection gets its own RNG and
 * session. Verification is mandatory: a bad or unmatched certificate fails the
 * connect. */

#include "tls_client.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>

#include "mbedtls/net_sockets.h"
#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/error.h"

/* CA roots live as one PEM file on the (read-only) rootfs rather than compiled
 * into the binary, so the ~170 KB bundle is stored once instead of inside each
 * of the two per-board ipcd builds, and can be updated without a rebuild. */
#define CA_BUNDLE_PATH "/etc/ssl/certs/ca-certificates.crt"

struct tls_conn {
    mbedtls_net_context      net;
    mbedtls_ssl_context      ssl;
    mbedtls_ssl_config       conf;
    mbedtls_entropy_context  entropy;
    mbedtls_ctr_drbg_context drbg;
};

/* The CA chain is immutable and parsed once; the handshake only reads it, so a
 * single shared copy is safe to reference from every connection's config. */
static mbedtls_x509_crt g_cacert;
static int              g_ca_ok = 0;
static pthread_mutex_t  g_ca_lock = PTHREAD_MUTEX_INITIALIZER;

static int ca_init(void)
{
    int rc = 0;
    pthread_mutex_lock(&g_ca_lock);
    if (!g_ca_ok) {
        mbedtls_x509_crt_init(&g_cacert);
        FILE *f = fopen(CA_BUNDLE_PATH, "rb");
        if (!f) {
            fprintf(stderr, "[tls] cannot open CA bundle %s\n", CA_BUNDLE_PATH);
            rc = -1;
        } else {
            fseek(f, 0, SEEK_END);
            long sz = ftell(f);
            fseek(f, 0, SEEK_SET);
            unsigned char *buf = (sz > 0 && sz < 4 * 1024 * 1024) ? malloc((size_t)sz + 1) : NULL;
            if (buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz) {
                buf[sz] = 0;   /* mbedTLS PEM length must include the NUL */
                int r = mbedtls_x509_crt_parse(&g_cacert, buf, (size_t)sz + 1);
                if (r < 0) {
                    fprintf(stderr, "[tls] CA bundle parse failed: -0x%04x\n", (unsigned)-r);
                    mbedtls_x509_crt_free(&g_cacert);
                    rc = -1;
                } else {
                    if (r > 0)
                        fprintf(stderr, "[tls] note: %d CA cert(s) skipped\n", r);
                    g_ca_ok = 1;
                }
            } else {
                fprintf(stderr, "[tls] CA bundle read failed\n");
                mbedtls_x509_crt_free(&g_cacert);
                rc = -1;
            }
            free(buf);
            fclose(f);
        }
    }
    pthread_mutex_unlock(&g_ca_lock);
    return rc;
}

tls_conn *tls_connect(const char *host, int port, int timeout_s)
{
    if (!host || port <= 0) return NULL;
    if (ca_init() != 0) return NULL;

    tls_conn *c = calloc(1, sizeof(*c));
    if (!c) return NULL;

    mbedtls_net_init(&c->net);
    mbedtls_ssl_init(&c->ssl);
    mbedtls_ssl_config_init(&c->conf);
    mbedtls_entropy_init(&c->entropy);
    mbedtls_ctr_drbg_init(&c->drbg);

    int rc;
    char errbuf[96];
    const char *pers = "ipcd-tls";

    rc = mbedtls_ctr_drbg_seed(&c->drbg, mbedtls_entropy_func, &c->entropy,
                               (const unsigned char *)pers, strlen(pers));
    if (rc != 0) { fprintf(stderr, "[tls] drbg seed failed\n"); goto fail; }

    char portstr[8];
    snprintf(portstr, sizeof(portstr), "%d", port);
    rc = mbedtls_net_connect(&c->net, host, portstr, MBEDTLS_NET_PROTO_TCP);
    if (rc != 0) {
        mbedtls_strerror(rc, errbuf, sizeof(errbuf));
        fprintf(stderr, "[tls] connect %s:%d failed: %s\n", host, port, errbuf);
        goto fail;
    }

    /* A recv timeout keeps a stalled peer from hanging the worker thread. */
    if (timeout_s > 0) {
        struct timeval tv = { .tv_sec = timeout_s, .tv_usec = 0 };
        setsockopt(c->net.fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(c->net.fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    }

    rc = mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT,
                                     MBEDTLS_SSL_TRANSPORT_STREAM,
                                     MBEDTLS_SSL_PRESET_DEFAULT);
    if (rc != 0) { fprintf(stderr, "[tls] config_defaults failed\n"); goto fail; }

    mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&c->conf, &g_cacert, NULL);
    mbedtls_ssl_conf_rng(&c->conf, mbedtls_ctr_drbg_random, &c->drbg);

    rc = mbedtls_ssl_setup(&c->ssl, &c->conf);
    if (rc != 0) { fprintf(stderr, "[tls] ssl_setup failed\n"); goto fail; }

    rc = mbedtls_ssl_set_hostname(&c->ssl, host);  /* SNI + cert name check */
    if (rc != 0) { fprintf(stderr, "[tls] set_hostname failed\n"); goto fail; }

    mbedtls_ssl_set_bio(&c->ssl, &c->net, mbedtls_net_send, mbedtls_net_recv, NULL);

    while ((rc = mbedtls_ssl_handshake(&c->ssl)) != 0) {
        if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE) {
            mbedtls_strerror(rc, errbuf, sizeof(errbuf));
            fprintf(stderr, "[tls] handshake %s failed: %s\n", host, errbuf);
            goto fail;
        }
    }

    uint32_t flags = mbedtls_ssl_get_verify_result(&c->ssl);
    if (flags != 0) {
        fprintf(stderr, "[tls] certificate verification failed for %s (0x%x)\n",
                host, (unsigned)flags);
        goto fail;
    }

    return c;

fail:
    tls_close(c);
    return NULL;
}

int tls_write_all(tls_conn *c, const void *buf, size_t len)
{
    if (!c) return -1;
    const unsigned char *p = buf;
    size_t off = 0;
    while (off < len) {
        int n = mbedtls_ssl_write(&c->ssl, p + off, len - off);
        if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        if (n <= 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

int tls_read(tls_conn *c, void *buf, size_t cap)
{
    if (!c) return -1;
    for (;;) {
        int n = mbedtls_ssl_read(&c->ssl, buf, cap);
        if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        if (n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
        if (n < 0) return -1;
        return n;
    }
}

void tls_close(tls_conn *c)
{
    if (!c) return;
    mbedtls_ssl_close_notify(&c->ssl);   /* best effort */
    mbedtls_ssl_free(&c->ssl);
    mbedtls_ssl_config_free(&c->conf);
    mbedtls_ctr_drbg_free(&c->drbg);
    mbedtls_entropy_free(&c->entropy);
    mbedtls_net_free(&c->net);
    free(c);
}
