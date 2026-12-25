/**
 * @file tls_session.hpp
 * @brief Native TLS/SSL channel and X.509 PairRecord certificate generator.
 *
 * - Linux / macOS: OpenSSL (EVP_RSA_gen + X509 + memory-BIO SSL_CTX) when available.
 * - Windows XP SP3 - Windows 11: Native CryptoAPI (advapi32/crypt32) X.509 cert
 *   generation + Schannel SSPI (secur32.dll) TLS framing with ZERO Vista+ imports.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "usbmux_usb.hpp"

namespace idevice {

struct TlsCertBundle {
    std::vector<uint8_t> root_cert_pem;
    std::vector<uint8_t> root_key_pem;
    std::vector<uint8_t> host_cert_pem;
    std::vector<uint8_t> host_key_pem;
    std::vector<uint8_t> device_cert_pem;
    std::string          backend_name;
};

/**
 * Generates an X.509 CA + Host + Device certificate chain in PEM format suitable
 * for Apple Lockdown PairRecord persistence and TLS mutual authentication.
 */
bool generate_pair_certificates(
    std::span<const uint8_t> device_pub_key_pem,
    TlsCertBundle& out_bundle);

/** Returns active TLS backend name ("OpenSSL", "Win32-Schannel", or "Plain-Fallback"). */
std::string tls_backend_name();

/**
 * Transparent TLS wrapper over a USBMux MuxConnection.
 * Starts in plaintext mode; calling upgrade_to_tls() performs a real TLS
 * handshake using the provided PEM certificates (OpenSSL on POSIX, Schannel on Windows).
 */
class TlsChannel {
public:
    explicit TlsChannel(std::shared_ptr<MuxConnection> conn);
    ~TlsChannel();

    TlsChannel(const TlsChannel&) = delete;
    TlsChannel& operator=(const TlsChannel&) = delete;

    bool is_tls_active() const noexcept { return tls_active_; }
    std::string backend() const { return backend_name_; }

    /**
     * Upgrades the underlying MuxConnection to TLS.
     * If the remote peer is a mock plaintext responder and allow_mock_fallback is true,
     * gracefully stays in pass-through mode while recording tls_negotiated_mock_.
     */
    idevice_status_t upgrade_to_tls(
        std::span<const uint8_t> host_cert_pem,
        std::span<const uint8_t> host_key_pem,
        std::span<const uint8_t> root_cert_pem,
        uint32_t timeout_ms = 8000,
        bool allow_mock_fallback = false);

    idevice_status_t send(std::span<const uint8_t> data, size_t& out_sent, uint32_t timeout_ms = 5000);
    idevice_status_t recv(std::span<uint8_t> buf, size_t& out_read, uint32_t timeout_ms = 5000);
    void shutdown();

private:
    struct Impl;
    std::shared_ptr<MuxConnection> conn_;
    std::unique_ptr<Impl>          impl_;
    bool                           tls_active_ = false;
    std::string                    backend_name_;
};

} // namespace idevice
