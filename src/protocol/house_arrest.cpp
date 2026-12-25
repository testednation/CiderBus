/**
 * @file house_arrest.cpp
 * @brief Clean-room Apple com.apple.mobile.house_arrest client.
 */

#include "house_arrest.hpp"
#include "lockdown.hpp"
#include "plist.hpp"

#include <cstring>
#include <vector>

namespace idevice {

namespace {

inline void write_be32(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[3] = static_cast<uint8_t>(v & 0xFFu);
}

inline uint32_t read_be32(const uint8_t* src) {
    return (static_cast<uint32_t>(src[0]) << 24) |
           (static_cast<uint32_t>(src[1]) << 16) |
           (static_cast<uint32_t>(src[2]) << 8)  |
           static_cast<uint32_t>(src[3]);
}

bool recv_exact_ha(MuxConnection& conn, uint8_t* dst, size_t len, uint32_t timeout_ms, idevice_status_t& err) {
    size_t got = 0;
    while (got < len) {
        size_t n = 0;
        err = conn.recv(std::span<uint8_t>(dst + got, len - got), n, timeout_ms);
        if (err != IDEVICE_OK || n == 0) return false;
        got += n;
    }
    return true;
}

} // namespace

std::unique_ptr<AfcClient> HouseArrestClient::open_app_afc(
    std::shared_ptr<MuxSession> session,
    std::string_view bundle_id,
    bool container_mode,
    uint32_t timeout_ms,
    idevice_status_t* out_err)
{
    if (!session || bundle_id.empty()) {
        if (out_err) *out_err = IDEVICE_ERR_INVALID_ARG;
        return nullptr;
    }

    idevice_status_t err = IDEVICE_OK;
    auto ld = LockdownClient::connect(session, timeout_ms, &err);
    if (!ld) {
        if (out_err) *out_err = err;
        return nullptr;
    }
    LockdownService svc{};
    err = ld->start_service("com.apple.mobile.house_arrest", svc, timeout_ms);
    if (err != IDEVICE_OK || svc.port == 0) {
        if (out_err) *out_err = (err == IDEVICE_OK ? IDEVICE_ERR_PROTOCOL : err);
        return nullptr;
    }

    auto conn = session->connect(svc.port, timeout_ms, &err);
    if (!conn) {
        if (out_err) *out_err = err;
        return nullptr;
    }

    PlistDict req;
    req["Command"]    = container_mode ? "VendContainer" : "VendDocuments";
    req["Identifier"] = std::string(bundle_id);
    std::string xml = plist_to_xml(PlistValue(std::move(req)));

    std::vector<uint8_t> pkt(4 + xml.size());
    write_be32(pkt.data(), static_cast<uint32_t>(xml.size()));
    std::memcpy(pkt.data() + 4, xml.data(), xml.size());

    size_t sent = 0;
    err = conn->send(pkt, sent, timeout_ms);
    if (err != IDEVICE_OK) {
        if (out_err) *out_err = err;
        return nullptr;
    }

    uint8_t hdr[4] = {};
    if (!recv_exact_ha(*conn, hdr, 4, timeout_ms, err)) {
        if (out_err) *out_err = (err == IDEVICE_OK ? IDEVICE_ERR_CLOSED : err);
        return nullptr;
    }
    const uint32_t rlen = read_be32(hdr);
    if (rlen == 0 || rlen > 2u * 1024u * 1024u) {
        if (out_err) *out_err = IDEVICE_ERR_PROTOCOL;
        return nullptr;
    }
    std::vector<uint8_t> raw(rlen);
    if (!recv_exact_ha(*conn, raw.data(), rlen, timeout_ms, err)) {
        if (out_err) *out_err = (err == IDEVICE_OK ? IDEVICE_ERR_CLOSED : err);
        return nullptr;
    }

    auto parsed = plist_parse(raw);
    if (!parsed || !parsed->is_dict() || parsed->find("Error") != nullptr) {
        if (out_err) *out_err = IDEVICE_ERR_PROTOCOL;
        return nullptr;
    }
    if (auto* st = parsed->find("Status"); !st || !st->as_string() || *st->as_string() != "Complete") {
        if (out_err) *out_err = IDEVICE_ERR_PROTOCOL;
        return nullptr;
    }

    if (out_err) *out_err = IDEVICE_OK;
    return std::make_unique<AfcClient>(std::move(conn));
}

} // namespace idevice
