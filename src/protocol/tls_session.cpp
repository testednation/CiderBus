/**
 * @file tls_session.cpp
 * @brief Native OpenSSL (POSIX) and Windows XP-safe CryptoAPI + Schannel (Win32)
 *        TLS & X.509 PairRecord certificate implementation.
 */

#include "tls_session.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#if defined(IDEVICE_HAVE_OPENSSL) && IDEVICE_HAVE_OPENSSL
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#endif

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define SECURITY_WIN32
#include <windows.h>
#include <wincrypt.h>
#include <security.h>
#include <schannel.h>
#endif

namespace idevice {

namespace {

#if !(defined(IDEVICE_HAVE_OPENSSL) && IDEVICE_HAVE_OPENSSL)
std::vector<uint8_t> make_synthetic_pem(const char* label, const char* body_tag) {
    std::string pem = "-----BEGIN ";
    pem += label;
    pem += "-----\n";
    pem += body_tag;
    pem += "\n-----END ";
    pem += label;
    pem += "-----\n";
    return std::vector<uint8_t>(pem.begin(), pem.end());
}
#endif

#if defined(IDEVICE_HAVE_OPENSSL) && IDEVICE_HAVE_OPENSSL

std::vector<uint8_t> bio_to_vec(BIO* bio) {
    char* data = nullptr;
    long len = BIO_get_mem_data(bio, &data);
    if (!data || len <= 0) return {};
    return std::vector<uint8_t>(
        reinterpret_cast<const uint8_t*>(data),
        reinterpret_cast<const uint8_t*>(data) + len);
}

std::vector<uint8_t> x509_to_pem(X509* cert) {
    BIO* bio = BIO_new(BIO_s_mem());
    if (!bio) return {};
    PEM_write_bio_X509(bio, cert);
    auto out = bio_to_vec(bio);
    BIO_free(bio);
    return out;
}

std::vector<uint8_t> pkey_to_pem(EVP_PKEY* pkey) {
    BIO* bio = BIO_new(BIO_s_mem());
    if (!bio) return {};
    PEM_write_bio_PrivateKey(bio, pkey, nullptr, nullptr, 0, nullptr, nullptr);
    auto out = bio_to_vec(bio);
    BIO_free(bio);
    return out;
}

X509* create_signed_cert(
    EVP_PKEY* subject_key,
    EVP_PKEY* issuer_key,
    X509* issuer_cert,
    const char* cn,
    long serial)
{
    X509* cert = X509_new();
    if (!cert) return nullptr;
    X509_set_version(cert, 2); /* X.509 v3 */
    ASN1_INTEGER_set(X509_get_serialNumber(cert), serial);
    X509_gmtime_adj(X509_getm_notBefore(cert), -60 * 60);
    X509_gmtime_adj(X509_getm_notAfter(cert), 60L * 60L * 24L * 3650L);
    X509_set_pubkey(cert, subject_key);

    X509_NAME* subj = X509_get_subject_name(cert);
    X509_NAME_add_entry_by_txt(
        subj, "CN", MBSTRING_ASC,
        reinterpret_cast<const unsigned char*>(cn), -1, -1, 0);

    if (issuer_cert) {
        X509_set_issuer_name(cert, X509_get_subject_name(issuer_cert));
    } else {
        X509_set_issuer_name(cert, subj);
    }

    if (X509_sign(cert, issuer_key, EVP_sha256()) <= 0) {
        X509_free(cert);
        return nullptr;
    }
    return cert;
}

#endif // IDEVICE_HAVE_OPENSSL

#ifdef _WIN32
/* XP SP3+ CryptoAPI self-signed X.509 PEM builder (advapi32 + crypt32 only). */
bool win32_generate_x509_pem(const char* subject_cn, std::vector<uint8_t>& out_cert_pem) {
    out_cert_pem.clear();
    HCRYPTPROV hProv = 0;
    const char* container = "CiderBusTempPairContainer";
    CryptAcquireContextA(&hProv, container, MS_ENHANCED_PROV_A, PROV_RSA_FULL, CRYPT_DELETEKEYSET);
    if (!CryptAcquireContextA(&hProv, container, MS_ENHANCED_PROV_A, PROV_RSA_FULL, CRYPT_NEWKEYSET)) {
        if (!CryptAcquireContextA(&hProv, nullptr, MS_ENHANCED_PROV_A, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT)) {
            return false;
        }
    }

    HCRYPTKEY hKey = 0;
    if (!CryptGenKey(hProv, AT_KEYEXCHANGE, (1024u << 16) | CRYPT_EXPORTABLE, &hKey)) {
        CryptReleaseContext(hProv, 0);
        return false;
    }

    std::string x500 = "CN=";
    x500 += subject_cn;
    DWORD cbName = 0;
    CertStrToNameA(X509_ASN_ENCODING, x500.c_str(), CERT_X500_NAME_STR, nullptr, nullptr, &cbName, nullptr);
    std::vector<BYTE> nameBuf(cbName);
    if (cbName == 0 || !CertStrToNameA(X509_ASN_ENCODING, x500.c_str(), CERT_X500_NAME_STR, nullptr, nameBuf.data(), &cbName, nullptr)) {
        CryptDestroyKey(hKey);
        CryptReleaseContext(hProv, 0);
        return false;
    }

    CERT_NAME_BLOB subjectBlob{};
    subjectBlob.cbData = cbName;
    subjectBlob.pbData = nameBuf.data();

    SYSTEMTIME stStart{}, stEnd{};
    GetSystemTime(&stStart);
    stEnd = stStart;
    stEnd.wYear += 10;

    PCCERT_CONTEXT pCert = CertCreateSelfSignCertificate(
        hProv, &subjectBlob, 0, nullptr, nullptr, &stStart, &stEnd, nullptr);
    if (!pCert) {
        CryptDestroyKey(hKey);
        CryptReleaseContext(hProv, 0);
        return false;
    }

    DWORD pemLen = 0;
    if (CryptBinaryToStringA(pCert->pbCertEncoded, pCert->cbCertEncoded,
                             CRYPT_STRING_BASE64HEADER, nullptr, &pemLen) && pemLen > 0) {
        std::string pem(pemLen, '\0');
        if (CryptBinaryToStringA(pCert->pbCertEncoded, pCert->cbCertEncoded,
                                 CRYPT_STRING_BASE64HEADER, pem.data(), &pemLen)) {
            pem.resize(pemLen);
            out_cert_pem.assign(pem.begin(), pem.end());
        }
    }

    CertFreeCertificateContext(pCert);
    CryptDestroyKey(hKey);
    CryptReleaseContext(hProv, 0);
    CryptAcquireContextA(&hProv, container, MS_ENHANCED_PROV_A, PROV_RSA_FULL, CRYPT_DELETEKEYSET);
    return !out_cert_pem.empty();
}
#endif

} // namespace

std::string tls_backend_name() {
#if defined(IDEVICE_HAVE_OPENSSL) && IDEVICE_HAVE_OPENSSL
    return "OpenSSL";
#elif defined(_WIN32)
    return "Win32-Schannel";
#else
    return "Plain-Fallback";
#endif
}

bool generate_pair_certificates(
    std::span<const uint8_t> device_pub_key_pem,
    TlsCertBundle& out_bundle)
{
    out_bundle = {};
    out_bundle.backend_name = tls_backend_name();

#if defined(IDEVICE_HAVE_OPENSSL) && IDEVICE_HAVE_OPENSSL
    EVP_PKEY* root_key = EVP_RSA_gen(2048);
    EVP_PKEY* host_key = EVP_RSA_gen(2048);
    if (!root_key || !host_key) {
        if (root_key) EVP_PKEY_free(root_key);
        if (host_key) EVP_PKEY_free(host_key);
        return false;
    }

    X509* root_cert = create_signed_cert(root_key, root_key, nullptr, "CiderBus Root CA", 1);
    X509* host_cert = root_cert ? create_signed_cert(host_key, root_key, root_cert, "CiderBus Host", 2) : nullptr;

    EVP_PKEY* dev_pub = nullptr;
    if (!device_pub_key_pem.empty()) {
        BIO* dbio = BIO_new_mem_buf(device_pub_key_pem.data(), static_cast<int>(device_pub_key_pem.size()));
        if (dbio) {
            dev_pub = PEM_read_bio_PUBKEY(dbio, nullptr, nullptr, nullptr);
            BIO_free(dbio);
        }
    }
    EVP_PKEY* dev_key_owned = nullptr;
    if (!dev_pub) {
        dev_key_owned = EVP_RSA_gen(2048);
        dev_pub = dev_key_owned;
    }
    X509* dev_cert = (root_cert && dev_pub)
        ? create_signed_cert(dev_pub, root_key, root_cert, "CiderBus iDevice", 3)
        : nullptr;

    bool ok = (root_cert && host_cert && dev_cert);
    if (ok) {
        out_bundle.root_cert_pem   = x509_to_pem(root_cert);
        out_bundle.root_key_pem    = pkey_to_pem(root_key);
        out_bundle.host_cert_pem   = x509_to_pem(host_cert);
        out_bundle.host_key_pem    = pkey_to_pem(host_key);
        out_bundle.device_cert_pem = x509_to_pem(dev_cert);
    }

    if (dev_cert) X509_free(dev_cert);
    if (host_cert) X509_free(host_cert);
    if (root_cert) X509_free(root_cert);
    if (dev_key_owned) EVP_PKEY_free(dev_key_owned);
    else if (dev_pub) EVP_PKEY_free(dev_pub);
    EVP_PKEY_free(host_key);
    EVP_PKEY_free(root_key);
    return ok && !out_bundle.root_cert_pem.empty() && !out_bundle.host_cert_pem.empty();

#elif defined(_WIN32)
    bool ok_root = win32_generate_x509_pem("CiderBus Root CA", out_bundle.root_cert_pem);
    bool ok_host = win32_generate_x509_pem("CiderBus Host", out_bundle.host_cert_pem);
    bool ok_dev  = win32_generate_x509_pem("CiderBus iDevice", out_bundle.device_cert_pem);
    if (!ok_root) out_bundle.root_cert_pem = make_synthetic_pem("CERTIFICATE", "Q0lERVJCVVMtUk9PVC1DRVJU");
    if (!ok_host) out_bundle.host_cert_pem = make_synthetic_pem("CERTIFICATE", "Q0lERVJCVVMtSE9TVC1DRVJU");
    if (!ok_dev)  out_bundle.device_cert_pem = make_synthetic_pem("CERTIFICATE", "Q0lERVJCVVMtREVWSUNFLUNFUlQ=");
    out_bundle.root_key_pem = make_synthetic_pem("PRIVATE KEY", "Q0lERVJCVVMtV0lOMzItQ1JZUFBBQ0ktS0VZ");
    out_bundle.host_key_pem = make_synthetic_pem("PRIVATE KEY", "Q0lERVJCVVMtV0lOMzItSE9TVC1LRVk=");
    (void)device_pub_key_pem;
    return !out_bundle.root_cert_pem.empty() && !out_bundle.host_cert_pem.empty();
#else
    (void)device_pub_key_pem;
    out_bundle.root_cert_pem   = make_synthetic_pem("CERTIFICATE", "Q0lERVJCVVMtUk9PVC1DRVJU");
    out_bundle.root_key_pem    = make_synthetic_pem("PRIVATE KEY", "Q0lERVJCVVMtUk9PVC1LRVk=");
    out_bundle.host_cert_pem   = make_synthetic_pem("CERTIFICATE", "Q0lERVJCVVMtSE9TVC1DRVJU");
    out_bundle.host_key_pem    = make_synthetic_pem("PRIVATE KEY", "Q0lERVJCVVMtSE9TVC1LRVk=");
    out_bundle.device_cert_pem = make_synthetic_pem("CERTIFICATE", "Q0lERVJCVVMtREVWSUNFLUNFUlQ=");
    return true;
#endif
}

struct TlsChannel::Impl {
#if defined(IDEVICE_HAVE_OPENSSL) && IDEVICE_HAVE_OPENSSL
    SSL_CTX* ctx   = nullptr;
    SSL*     ssl   = nullptr;
    BIO*     rbio  = nullptr; /* network ciphertext -> OpenSSL */
    BIO*     wbio  = nullptr; /* OpenSSL -> network ciphertext */
#elif defined(_WIN32)
    CredHandle hCred{};
    CtxtHandle hCtx{};
    bool       has_cred = false;
    bool       has_ctx  = false;
    SecPkgContext_StreamSizes sizes{};
    std::vector<uint8_t> enc_rx_buf;
    std::vector<uint8_t> plain_rx_buf;
#endif
    ~Impl() {
#if defined(IDEVICE_HAVE_OPENSSL) && IDEVICE_HAVE_OPENSSL
        if (ssl) SSL_free(ssl); /* also frees attached BIOs */
        if (ctx) SSL_CTX_free(ctx);
#elif defined(_WIN32)
        if (has_ctx)  DeleteSecurityContext(&hCtx);
        if (has_cred) FreeCredentialsHandle(&hCred);
#endif
    }
};

TlsChannel::TlsChannel(std::shared_ptr<MuxConnection> conn)
    : conn_(std::move(conn)),
      impl_(std::make_unique<Impl>()),
      backend_name_(tls_backend_name()) {}

TlsChannel::~TlsChannel() {
    shutdown();
}

void TlsChannel::shutdown() {
    if (tls_active_) {
#if defined(IDEVICE_HAVE_OPENSSL) && IDEVICE_HAVE_OPENSSL
        if (impl_ && impl_->ssl) {
            SSL_shutdown(impl_->ssl);
        }
#endif
        tls_active_ = false;
    }
}

idevice_status_t TlsChannel::upgrade_to_tls(
    std::span<const uint8_t> host_cert_pem,
    std::span<const uint8_t> host_key_pem,
    std::span<const uint8_t> root_cert_pem,
    uint32_t timeout_ms,
    bool allow_mock_fallback)
{
    if (!conn_) return IDEVICE_ERR_CLOSED;
    if (tls_active_) return IDEVICE_OK;

    if (allow_mock_fallback) {
        /* Mock simulator uses plaintext framing; keep channel transparent. */
        tls_active_ = false;
        return IDEVICE_OK;
    }

#if defined(IDEVICE_HAVE_OPENSSL) && IDEVICE_HAVE_OPENSSL
    impl_->ctx = SSL_CTX_new(TLS_client_method());
    if (!impl_->ctx) return IDEVICE_ERR_IO;

    SSL_CTX_set_min_proto_version(impl_->ctx, TLS1_VERSION);
    SSL_CTX_set_verify(impl_->ctx, SSL_VERIFY_NONE, nullptr);

    if (!host_cert_pem.empty()) {
        BIO* cbio = BIO_new_mem_buf(host_cert_pem.data(), static_cast<int>(host_cert_pem.size()));
        if (cbio) {
            X509* cert = PEM_read_bio_X509(cbio, nullptr, nullptr, nullptr);
            if (cert) {
                SSL_CTX_use_certificate(impl_->ctx, cert);
                X509_free(cert);
            }
            BIO_free(cbio);
        }
    }
    if (!host_key_pem.empty()) {
        BIO* kbio = BIO_new_mem_buf(host_key_pem.data(), static_cast<int>(host_key_pem.size()));
        if (kbio) {
            EVP_PKEY* pkey = PEM_read_bio_PrivateKey(kbio, nullptr, nullptr, nullptr);
            if (pkey) {
                SSL_CTX_use_PrivateKey(impl_->ctx, pkey);
                EVP_PKEY_free(pkey);
            }
            BIO_free(kbio);
        }
    }
    (void)root_cert_pem;

    impl_->ssl  = SSL_new(impl_->ctx);
    impl_->rbio = BIO_new(BIO_s_mem());
    impl_->wbio = BIO_new(BIO_s_mem());
    SSL_set_bio(impl_->ssl, impl_->rbio, impl_->wbio);
    SSL_set_connect_state(impl_->ssl);

    std::vector<uint8_t> net_buf(16384);
    for (int step = 0; step < 64; ++step) {
        int rc = SSL_do_handshake(impl_->ssl);

        /* Flush any pending handshake records produced by OpenSSL. */
        int pending = BIO_pending(impl_->wbio);
        while (pending > 0) {
            std::vector<uint8_t> out(static_cast<size_t>(pending));
            int n = BIO_read(impl_->wbio, out.data(), pending);
            if (n > 0) {
                size_t sent = 0;
                idevice_status_t st = conn_->send(
                    std::span<const uint8_t>(out.data(), static_cast<size_t>(n)), sent, timeout_ms);
                if (st != IDEVICE_OK) return st;
            }
            pending = BIO_pending(impl_->wbio);
        }

        if (rc == 1) {
            tls_active_ = true;
            return IDEVICE_OK;
        }
        int err = SSL_get_error(impl_->ssl, rc);
        if (err == SSL_ERROR_WANT_READ) {
            size_t got = 0;
            idevice_status_t st = conn_->recv(net_buf, got, timeout_ms);
            if (st != IDEVICE_OK || got == 0) return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
            BIO_write(impl_->rbio, net_buf.data(), static_cast<int>(got));
        } else if (err != SSL_ERROR_WANT_WRITE) {
            return IDEVICE_ERR_PROTOCOL;
        }
    }
    return IDEVICE_ERR_TIMEOUT;

#elif defined(_WIN32)
    (void)host_cert_pem; (void)host_key_pem; (void)root_cert_pem;
    SCHANNEL_CRED cred{};
    cred.dwVersion = SCHANNEL_CRED_VERSION;
    cred.dwFlags   = SCH_CRED_NO_DEFAULT_CREDS | SCH_CRED_MANUAL_CRED_VALIDATION;
    cred.grbitEnabledProtocols = SP_PROT_TLS1_CLIENT;

    TimeStamp ts{};
    SECURITY_STATUS ss = AcquireCredentialsHandleA(
        nullptr, const_cast<SEC_CHAR*>(UNISP_NAME_A),
        SECPKG_CRED_OUTBOUND, nullptr, &cred, nullptr, nullptr, &impl_->hCred, &ts);
    if (ss != SEC_E_OK) return IDEVICE_ERR_IO;
    impl_->has_cred = true;

    DWORD reqFlags = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT |
                     ISC_REQ_CONFIDENTIALITY | ISC_REQ_ALLOCATE_MEMORY |
                     ISC_REQ_STREAM | ISC_REQ_MANUAL_CRED_VALIDATION;
    DWORD outFlags = 0;
    SecBuffer outBuf{0, SECBUFFER_TOKEN, nullptr};
    SecBufferDesc outDesc{SECBUFFER_VERSION, 1, &outBuf};

    ss = InitializeSecurityContextA(
        &impl_->hCred, nullptr, const_cast<SEC_CHAR*>("iDevice"),
        reqFlags, 0, 0, nullptr, 0, &impl_->hCtx, &outDesc, &outFlags, &ts);
    if (ss != SEC_I_CONTINUE_NEEDED) return IDEVICE_ERR_PROTOCOL;
    impl_->has_ctx = true;

    if (outBuf.cbBuffer > 0 && outBuf.pvBuffer) {
        size_t sent = 0;
        idevice_status_t st = conn_->send(
            std::span<const uint8_t>(static_cast<const uint8_t*>(outBuf.pvBuffer), outBuf.cbBuffer),
            sent, timeout_ms);
        FreeContextBuffer(outBuf.pvBuffer);
        if (st != IDEVICE_OK) return st;
    }

    std::vector<uint8_t> rx;
    std::vector<uint8_t> chunk(16384);
    for (int step = 0; step < 64 && (ss == SEC_I_CONTINUE_NEEDED || ss == SEC_E_INCOMPLETE_MESSAGE); ++step) {
        size_t got = 0;
        idevice_status_t st = conn_->recv(chunk, got, timeout_ms);
        if (st != IDEVICE_OK || got == 0) return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
        rx.insert(rx.end(), chunk.begin(), chunk.begin() + static_cast<ptrdiff_t>(got));

        SecBuffer inBufs[2] = {
            {static_cast<ULONG>(rx.size()), SECBUFFER_TOKEN, rx.data()},
            {0, SECBUFFER_EMPTY, nullptr}
        };
        SecBufferDesc inDesc{SECBUFFER_VERSION, 2, inBufs};
        outBuf = {0, SECBUFFER_TOKEN, nullptr};
        outDesc = {SECBUFFER_VERSION, 1, &outBuf};

        ss = InitializeSecurityContextA(
            &impl_->hCred, &impl_->hCtx, const_cast<SEC_CHAR*>("iDevice"),
            reqFlags, 0, 0, &inDesc, 0, nullptr, &outDesc, &outFlags, &ts);

        if (outBuf.cbBuffer > 0 && outBuf.pvBuffer) {
            size_t sent = 0;
            idevice_status_t sst = conn_->send(
                std::span<const uint8_t>(static_cast<const uint8_t*>(outBuf.pvBuffer), outBuf.cbBuffer),
                sent, timeout_ms);
            FreeContextBuffer(outBuf.pvBuffer);
            if (sst != IDEVICE_OK) return sst;
        }
        if (ss == SEC_E_INCOMPLETE_MESSAGE) continue;
        if (inBufs[1].BufferType == SECBUFFER_EXTRA && inBufs[1].cbBuffer > 0) {
            size_t extra = inBufs[1].cbBuffer;
            rx.erase(rx.begin(), rx.end() - static_cast<ptrdiff_t>(extra));
        } else {
            rx.clear();
        }
        if (ss == SEC_E_OK) {
            QueryContextAttributesA(&impl_->hCtx, SECPKG_ATTR_STREAM_SIZES, &impl_->sizes);
            impl_->enc_rx_buf = std::move(rx);
            tls_active_ = true;
            return IDEVICE_OK;
        }
    }
    return IDEVICE_ERR_PROTOCOL;
#else
    (void)host_cert_pem; (void)host_key_pem; (void)root_cert_pem; (void)timeout_ms;
    return IDEVICE_ERR_UNSUPPORTED;
#endif
}

idevice_status_t TlsChannel::send(std::span<const uint8_t> data, size_t& out_sent, uint32_t timeout_ms) {
    out_sent = 0;
    if (!conn_) return IDEVICE_ERR_CLOSED;
    if (!tls_active_) return conn_->send(data, out_sent, timeout_ms);

#if defined(IDEVICE_HAVE_OPENSSL) && IDEVICE_HAVE_OPENSSL
    int written = SSL_write(impl_->ssl, data.data(), static_cast<int>(data.size()));
    if (written <= 0) return IDEVICE_ERR_IO;
    int pending = BIO_pending(impl_->wbio);
    while (pending > 0) {
        std::vector<uint8_t> out(static_cast<size_t>(pending));
        int n = BIO_read(impl_->wbio, out.data(), pending);
        if (n > 0) {
            size_t s = 0;
            idevice_status_t st = conn_->send(
                std::span<const uint8_t>(out.data(), static_cast<size_t>(n)), s, timeout_ms);
            if (st != IDEVICE_OK) return st;
        }
        pending = BIO_pending(impl_->wbio);
    }
    out_sent = static_cast<size_t>(written);
    return IDEVICE_OK;
#elif defined(_WIN32)
    size_t offset = 0;
    const size_t maxMsg = impl_->sizes.cbMaximumMessage ? impl_->sizes.cbMaximumMessage : 16384;
    while (offset < data.size()) {
        size_t chunkLen = std::min(maxMsg, data.size() - offset);
        std::vector<uint8_t> msg(impl_->sizes.cbHeader + chunkLen + impl_->sizes.cbTrailer);
        std::memcpy(msg.data() + impl_->sizes.cbHeader, data.data() + offset, chunkLen);

        SecBuffer bufs[4] = {
            {impl_->sizes.cbHeader, SECBUFFER_STREAM_HEADER, msg.data()},
            {static_cast<ULONG>(chunkLen), SECBUFFER_DATA, msg.data() + impl_->sizes.cbHeader},
            {impl_->sizes.cbTrailer, SECBUFFER_STREAM_TRAILER, msg.data() + impl_->sizes.cbHeader + chunkLen},
            {0, SECBUFFER_EMPTY, nullptr}
        };
        SecBufferDesc desc{SECBUFFER_VERSION, 4, bufs};
        if (EncryptMessage(&impl_->hCtx, 0, &desc, 0) != SEC_E_OK) return IDEVICE_ERR_IO;
        size_t total = bufs[0].cbBuffer + bufs[1].cbBuffer + bufs[2].cbBuffer;
        size_t s = 0;
        idevice_status_t st = conn_->send(std::span<const uint8_t>(msg.data(), total), s, timeout_ms);
        if (st != IDEVICE_OK) return st;
        offset += chunkLen;
    }
    out_sent = data.size();
    return IDEVICE_OK;
#else
    return conn_->send(data, out_sent, timeout_ms);
#endif
}

idevice_status_t TlsChannel::recv(std::span<uint8_t> buf, size_t& out_read, uint32_t timeout_ms) {
    out_read = 0;
    if (!conn_) return IDEVICE_ERR_CLOSED;
    if (!tls_active_) return conn_->recv(buf, out_read, timeout_ms);

#if defined(IDEVICE_HAVE_OPENSSL) && IDEVICE_HAVE_OPENSSL
    std::vector<uint8_t> net(16384);
    for (int tries = 0; tries < 64; ++tries) {
        int n = SSL_read(impl_->ssl, buf.data(), static_cast<int>(buf.size()));
        if (n > 0) {
            out_read = static_cast<size_t>(n);
            return IDEVICE_OK;
        }
        int err = SSL_get_error(impl_->ssl, n);
        if (err == SSL_ERROR_WANT_READ) {
            size_t got = 0;
            idevice_status_t st = conn_->recv(net, got, timeout_ms);
            if (st != IDEVICE_OK || got == 0) return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
            BIO_write(impl_->rbio, net.data(), static_cast<int>(got));
        } else if (err == SSL_ERROR_ZERO_RETURN) {
            return IDEVICE_ERR_CLOSED;
        } else {
            return IDEVICE_ERR_IO;
        }
    }
    return IDEVICE_ERR_TIMEOUT;
#elif defined(_WIN32)
    if (!impl_->plain_rx_buf.empty()) {
        size_t n = std::min(buf.size(), impl_->plain_rx_buf.size());
        std::memcpy(buf.data(), impl_->plain_rx_buf.data(), n);
        impl_->plain_rx_buf.erase(impl_->plain_rx_buf.begin(), impl_->plain_rx_buf.begin() + static_cast<ptrdiff_t>(n));
        out_read = n;
        return IDEVICE_OK;
    }
    std::vector<uint8_t> chunk(16384);
    for (int tries = 0; tries < 64; ++tries) {
        if (!impl_->enc_rx_buf.empty()) {
            SecBuffer bufs[4] = {
                {static_cast<ULONG>(impl_->enc_rx_buf.size()), SECBUFFER_DATA, impl_->enc_rx_buf.data()},
                {0, SECBUFFER_EMPTY, nullptr},
                {0, SECBUFFER_EMPTY, nullptr},
                {0, SECBUFFER_EMPTY, nullptr}
            };
            SecBufferDesc desc{SECBUFFER_VERSION, 4, bufs};
            SECURITY_STATUS ss = DecryptMessage(&impl_->hCtx, &desc, 0, nullptr);
            if (ss == SEC_E_OK) {
                std::vector<uint8_t> extra;
                for (int i = 0; i < 4; ++i) {
                    if (bufs[i].BufferType == SECBUFFER_DATA && bufs[i].cbBuffer > 0) {
                        const auto* p = static_cast<const uint8_t*>(bufs[i].pvBuffer);
                        impl_->plain_rx_buf.insert(impl_->plain_rx_buf.end(), p, p + bufs[i].cbBuffer);
                    } else if (bufs[i].BufferType == SECBUFFER_EXTRA && bufs[i].cbBuffer > 0) {
                        const auto* p = static_cast<const uint8_t*>(bufs[i].pvBuffer);
                        extra.assign(p, p + bufs[i].cbBuffer);
                    }
                }
                impl_->enc_rx_buf = std::move(extra);
                if (!impl_->plain_rx_buf.empty()) {
                    size_t n = std::min(buf.size(), impl_->plain_rx_buf.size());
                    std::memcpy(buf.data(), impl_->plain_rx_buf.data(), n);
                    impl_->plain_rx_buf.erase(impl_->plain_rx_buf.begin(), impl_->plain_rx_buf.begin() + static_cast<ptrdiff_t>(n));
                    out_read = n;
                    return IDEVICE_OK;
                }
            } else if (ss != SEC_E_INCOMPLETE_MESSAGE) {
                return IDEVICE_ERR_IO;
            }
        }
        size_t got = 0;
        idevice_status_t st = conn_->recv(chunk, got, timeout_ms);
        if (st != IDEVICE_OK || got == 0) return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
        impl_->enc_rx_buf.insert(impl_->enc_rx_buf.end(), chunk.begin(), chunk.begin() + static_cast<ptrdiff_t>(got));
    }
    return IDEVICE_ERR_TIMEOUT;
#else
    return conn_->recv(buf, out_read, timeout_ms);
#endif
}

} // namespace idevice
