# FFmpeg's https (OpenSSL), made for a slow handheld: the list of certificate authorities is read once and shared, not
# read again for every connection (every cover and list is one), and a refused certificate gets an error of its own.
# The list is OpenSSL's default one: SSL_CERT_FILE, set in main().
import sys
p = sys.argv[1]; s = open(p).read()
def sub(a, b):
    global s
    assert s.count(a) == 1, a
    s = s.replace(a, b)
sub('''#include "libavutil/opt.h"
''', '''#include "libavutil/opt.h"
#include "libavutil/thread.h"
''')
sub('''static av_cold int openssl_init_ca_key_cert(URLContext *h)
''', '''static AVMutex kino_store_lock = AV_MUTEX_INITIALIZER;
static X509_STORE *kino_store;
static int kino_shared_store(SSL_CTX *ctx)
{
    int ok;
    ff_mutex_lock(&kino_store_lock);
    if (!kino_store && (kino_store = X509_STORE_new()) && !X509_STORE_set_default_paths(kino_store)) {
        X509_STORE_free(kino_store);
        kino_store = NULL;
    }
    ok = kino_store != NULL;
    if (ok)
        SSL_CTX_set1_cert_store(ctx, kino_store);
    ff_mutex_unlock(&kino_store_lock);
    return ok;
}

// EKEYEXPIRED: not valid on this date (or the clock is wrong). EKEYREJECTED: another name, or nobody we trust signed it.
static int kino_cert_error(SSL *ssl, int err)
{
    long v = SSL_get_verify_result(ssl);
    if (v == X509_V_OK)
        return err;
    return v == X509_V_ERR_CERT_HAS_EXPIRED || v == X509_V_ERR_CERT_NOT_YET_VALID ? AVERROR(EKEYEXPIRED) : AVERROR(EKEYREJECTED);
}

static av_cold int openssl_init_ca_key_cert(URLContext *h)
''')
sub('if (!SSL_CTX_set_default_verify_paths(c->ctx)) {', 'if (!kino_shared_store(c->ctx)) {')
sub('''            ret = print_ssl_error(h, ret);
            goto fail;
        }
        c->do_shutdown = 1;
''', '''            ret = kino_cert_error(c->ssl, print_ssl_error(h, ret));
            goto fail;
        }
        c->do_shutdown = 1;
''')
open(p, "w").write(s)
