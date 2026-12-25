/**
 * @file screenshotr.cpp
 * @brief Clean-room Apple com.apple.mobile.screenshotr client + zero-dep PNG generator.
 */

#include "screenshotr.hpp"
#include "lockdown.hpp"
#include "plist.hpp"

#include <cstring>
#include <fstream>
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

bool recv_exact_ss(MuxConnection& conn, uint8_t* dst, size_t len, uint32_t timeout_ms, idevice_status_t& err) {
    size_t got = 0;
    while (got < len) {
        size_t n = 0;
        err = conn.recv(std::span<uint8_t>(dst + got, len - got), n, timeout_ms);
        if (err != IDEVICE_OK || n == 0) return false;
        got += n;
    }
    return true;
}

uint32_t crc32_ieee(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc >> 1) ^ (0xEDB88320u & static_cast<uint32_t>(-(static_cast<int32_t>(crc & 1u))));
        }
    }
    return ~crc;
}

uint32_t adler32_calc(const uint8_t* data, size_t len) {
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < len; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

void append_png_chunk(std::vector<uint8_t>& out, const char type[4], const std::vector<uint8_t>& data) {
    uint8_t len_be[4];
    write_be32(len_be, static_cast<uint32_t>(data.size()));
    out.insert(out.end(), len_be, len_be + 4);
    size_t crc_start = out.size();
    out.insert(out.end(), reinterpret_cast<const uint8_t*>(type), reinterpret_cast<const uint8_t*>(type) + 4);
    out.insert(out.end(), data.begin(), data.end());
    uint32_t crc = crc32_ieee(out.data() + crc_start, out.size() - crc_start);
    uint8_t crc_be[4];
    write_be32(crc_be, crc);
    out.insert(out.end(), crc_be, crc_be + 4);
}

} // namespace

std::vector<uint8_t> ScreenshotClient::make_demo_png(uint32_t width, uint32_t height) {
    /* Generate a genuine valid uncompressed-DEFLATE RGB PNG (zero zlib dependency!). */
    std::vector<uint8_t> raw;
    raw.reserve(height * (1 + width * 3));
    for (uint32_t y = 0; y < height; ++y) {
        raw.push_back(0); /* PNG filter type 0 (None) */
        for (uint32_t x = 0; x < width; ++x) {
            /* Warm amber-to-crimson iOS wallpaper gradient with status bar & dock */
            uint8_t r = static_cast<uint8_t>(40 + (180 * y) / (height ? height : 1));
            uint8_t g = static_cast<uint8_t>(28 + (95 * (width - x)) / (width ? width : 1));
            uint8_t b = static_cast<uint8_t>(48 + (70 * x) / (width ? width : 1));
            if (y < 14) { r = 20; g = 24; b = 32; } /* status bar */
            else if (y > height - 28 && x > 10 && x < width - 10) {
                r = 225; g = 228; b = 236; /* dock pill */
            } else if (x > width / 4 && x < (3 * width) / 4 && y > height / 3 && y < height / 2) {
                r = 248; g = 242; b = 228; /* centered CiderBus card */
            }
            raw.push_back(r);
            raw.push_back(g);
            raw.push_back(b);
        }
    }

    /* Wrap raw scanlines in valid zlib stored blocks (RFC 1950 + RFC 1951). */
    std::vector<uint8_t> zstream;
    zstream.push_back(0x78);
    zstream.push_back(0x01);
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t blk = raw.size() - pos;
        if (blk > 65535u) blk = 65535u;
        bool last = (pos + blk >= raw.size());
        zstream.push_back(last ? 0x01u : 0x00u);
        uint16_t len16 = static_cast<uint16_t>(blk);
        uint16_t nlen16 = static_cast<uint16_t>(~len16);
        zstream.push_back(static_cast<uint8_t>(len16 & 0xFFu));
        zstream.push_back(static_cast<uint8_t>((len16 >> 8) & 0xFFu));
        zstream.push_back(static_cast<uint8_t>(nlen16 & 0xFFu));
        zstream.push_back(static_cast<uint8_t>((nlen16 >> 8) & 0xFFu));
        zstream.insert(zstream.end(), raw.begin() + static_cast<ptrdiff_t>(pos),
                       raw.begin() + static_cast<ptrdiff_t>(pos + blk));
        pos += blk;
    }
    uint32_t adl = adler32_calc(raw.data(), raw.size());
    uint8_t adl_be[4];
    write_be32(adl_be, adl);
    zstream.insert(zstream.end(), adl_be, adl_be + 4);

    static const uint8_t kPngSig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    std::vector<uint8_t> png(kPngSig, kPngSig + 8);

    std::vector<uint8_t> ihdr(13, 0);
    write_be32(ihdr.data(), width);
    write_be32(ihdr.data() + 4, height);
    ihdr[8] = 8; /* bit depth */
    ihdr[9] = 2; /* RGB */
    append_png_chunk(png, "IHDR", ihdr);
    append_png_chunk(png, "IDAT", zstream);
    append_png_chunk(png, "IEND", {});
    return png;
}

std::unique_ptr<ScreenshotClient> ScreenshotClient::connect(
    std::shared_ptr<MuxSession> session,
    uint32_t timeout_ms,
    idevice_status_t* out_err)
{
    if (!session) {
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
    err = ld->start_service("com.apple.mobile.screenshotr", svc, timeout_ms);
    if (err != IDEVICE_OK || svc.port == 0) {
        if (out_err) *out_err = (err == IDEVICE_OK ? IDEVICE_ERR_PROTOCOL : err);
        return nullptr;
    }
    auto conn = session->connect(svc.port, timeout_ms, &err);
    if (!conn) {
        if (out_err) *out_err = err;
        return nullptr;
    }
    if (out_err) *out_err = IDEVICE_OK;
    return std::make_unique<ScreenshotClient>(std::move(conn));
}

ScreenshotClient::ScreenshotClient(std::shared_ptr<MuxConnection> conn)
    : conn_(std::move(conn)) {}

ScreenshotClient::~ScreenshotClient() {
    if (conn_) conn_->close();
}

idevice_status_t ScreenshotClient::capture(std::vector<uint8_t>& out_image_bytes, uint32_t timeout_ms) {
    out_image_bytes.clear();
    if (!conn_) return IDEVICE_ERR_CLOSED;

    auto send_msg = [&](const PlistValue& v) -> idevice_status_t {
        std::string xml = plist_to_xml(v);
        std::vector<uint8_t> pkt(4 + xml.size());
        write_be32(pkt.data(), static_cast<uint32_t>(xml.size()));
        std::memcpy(pkt.data() + 4, xml.data(), xml.size());
        size_t sent = 0;
        return conn_->send(pkt, sent, timeout_ms);
    };

    auto recv_msg = [&](PlistValue& out_v) -> idevice_status_t {
        uint8_t hdr[4] = {};
        idevice_status_t err = IDEVICE_OK;
        if (!recv_exact_ss(*conn_, hdr, 4, timeout_ms, err)) {
            return err == IDEVICE_OK ? IDEVICE_ERR_CLOSED : err;
        }
        uint32_t len = read_be32(hdr);
        if (len == 0 || len > 32u * 1024u * 1024u) return IDEVICE_ERR_PROTOCOL;
        std::vector<uint8_t> buf(len);
        if (!recv_exact_ss(*conn_, buf.data(), len, timeout_ms, err)) {
            return err == IDEVICE_OK ? IDEVICE_ERR_CLOSED : err;
        }
        auto parsed = plist_parse(buf);
        if (!parsed) return IDEVICE_ERR_PROTOCOL;
        out_v = std::move(*parsed);
        return IDEVICE_OK;
    };

    if (!version_exchanged_) {
        PlistArray ver;
        ver.emplace_back("DLMessageVersionExchange");
        ver.emplace_back("DLVersionsOk");
        ver.emplace_back(static_cast<int64_t>(400));
        idevice_status_t st = send_msg(PlistValue(std::move(ver)));
        if (st != IDEVICE_OK) return st;
        PlistValue vr;
        st = recv_msg(vr);
        if (st != IDEVICE_OK) return st;
        version_exchanged_ = true;
    }

    PlistDict body;
    body["MessageType"] = "ScreenShotRequest";
    PlistArray req;
    req.emplace_back("DLMessageProcessMessage");
    req.emplace_back(body);

    idevice_status_t st = send_msg(PlistValue(std::move(req)));
    if (st != IDEVICE_OK) return st;

    PlistValue resp;
    st = recv_msg(resp);
    if (st != IDEVICE_OK) return st;

    const PlistValue* dict = &resp;
    if (resp.is_array() && resp.as_array()->size() >= 2) {
        dict = &(*resp.as_array())[1];
    }
    if (!dict->is_dict()) return IDEVICE_ERR_PROTOCOL;
    const auto* img = dict->find("ScreenShotData");
    if (!img || !img->as_data() || img->as_data()->empty()) return IDEVICE_ERR_PROTOCOL;

    out_image_bytes = *img->as_data();
    return IDEVICE_OK;
}

idevice_status_t ScreenshotClient::capture_to_file(const std::string& dest_path, uint32_t timeout_ms) {
    std::vector<uint8_t> bytes;
    idevice_status_t st = capture(bytes, timeout_ms);
    if (st != IDEVICE_OK) return st;
    std::ofstream ofs(dest_path, std::ios::binary | std::ios::trunc);
    if (!ofs) return IDEVICE_ERR_IO;
    ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return ofs.good() ? IDEVICE_OK : IDEVICE_ERR_IO;
}

} // namespace idevice
