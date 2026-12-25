/**
 * @file afc.cpp
 * @brief Clean-room Apple File Conduit (com.apple.afc) binary protocol client.
 */

#include "afc.hpp"
#include "lockdown.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>

namespace idevice {

namespace {

constexpr uint64_t AFC_OP_STATUS        = 0x01;
constexpr uint64_t AFC_OP_DATA          = 0x02;
constexpr uint64_t AFC_OP_READ_DIR      = 0x03;
constexpr uint64_t AFC_OP_REMOVE_PATH   = 0x08;
constexpr uint64_t AFC_OP_MAKE_DIR      = 0x09;
constexpr uint64_t AFC_OP_GET_FILE_INFO = 0x0A;
constexpr uint64_t AFC_OP_GET_DEVINFO   = 0x0B;
constexpr uint64_t AFC_OP_FILE_OPEN     = 0x0D;
constexpr uint64_t AFC_OP_FILE_OPEN_RES = 0x0E;
constexpr uint64_t AFC_OP_READ          = 0x0F;
constexpr uint64_t AFC_OP_WRITE         = 0x10;
constexpr uint64_t AFC_OP_WRITE_ACK     = 0x11;
constexpr uint64_t AFC_OP_FILE_CLOSE    = 0x14;
constexpr uint64_t AFC_OP_RENAME_PATH   = 0x18;

constexpr uint64_t AFC_FOPEN_RDONLY     = 1;
constexpr uint64_t AFC_FOPEN_WRONLY     = 3;

inline void write_le64(uint8_t* dst, uint64_t v) {
    for (int i = 0; i < 8; ++i) dst[i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFu);
}

inline uint64_t read_le64(const uint8_t* src) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= (static_cast<uint64_t>(src[i]) << (i * 8));
    return v;
}

bool recv_exact_afc(MuxConnection& conn, uint8_t* dst, size_t len, uint32_t timeout_ms, idevice_status_t& err) {
    size_t got = 0;
    while (got < len) {
        size_t n = 0;
        err = conn.recv(std::span<uint8_t>(dst + got, len - got), n, timeout_ms);
        if (err != IDEVICE_OK || n == 0) return false;
        got += n;
    }
    return true;
}

std::vector<std::string> split_nul_strings(std::span<const uint8_t> data) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < data.size()) {
        size_t j = i;
        while (j < data.size() && data[j] != 0) ++j;
        if (j > i) {
            out.emplace_back(reinterpret_cast<const char*>(data.data() + i), j - i);
        }
        i = j + 1;
    }
    return out;
}

} // namespace

std::unique_ptr<AfcClient> AfcClient::connect(
    std::shared_ptr<MuxSession> session,
    uint32_t timeout_ms,
    idevice_status_t* out_err)
{
    idevice_status_t err = IDEVICE_OK;
    auto ld = LockdownClient::connect(session, timeout_ms, &err);
    if (!ld) {
        if (out_err) *out_err = err;
        return nullptr;
    }
    LockdownService svc{};
    err = ld->start_service("com.apple.afc", svc, timeout_ms);
    if (err != IDEVICE_OK) {
        if (out_err) *out_err = err;
        return nullptr;
    }
    return connect_port(std::move(session), svc.port, timeout_ms, out_err);
}

std::unique_ptr<AfcClient> AfcClient::connect_port(
    std::shared_ptr<MuxSession> session,
    uint16_t port,
    uint32_t timeout_ms,
    idevice_status_t* out_err)
{
    if (!session || port == 0) {
        if (out_err) *out_err = IDEVICE_ERR_INVALID_ARG;
        return nullptr;
    }
    idevice_status_t err = IDEVICE_OK;
    auto conn = session->connect(port, timeout_ms, &err);
    if (!conn) {
        if (out_err) *out_err = err;
        return nullptr;
    }
    if (out_err) *out_err = IDEVICE_OK;
    return std::make_unique<AfcClient>(std::move(conn));
}

AfcClient::AfcClient(std::shared_ptr<MuxConnection> conn)
    : conn_(std::move(conn)) {}

AfcClient::~AfcClient() {
    if (conn_) conn_->close();
}

idevice_status_t AfcClient::transact(
    uint64_t op,
    std::span<const uint8_t> hdr_extra,
    std::span<const uint8_t> payload,
    AfcReply& out_reply,
    uint32_t timeout_ms)
{
    out_reply = {};
    if (!conn_) return IDEVICE_ERR_CLOSED;

    const uint64_t this_len   = 40 + hdr_extra.size();
    const uint64_t entire_len = this_len + payload.size();
    const uint64_t pkt_num    = next_pkt_num_++;

    std::vector<uint8_t> pkt(static_cast<size_t>(entire_len), 0);
    std::memcpy(pkt.data(), "CFA6LPAA", 8);
    write_le64(pkt.data() + 8,  entire_len);
    write_le64(pkt.data() + 16, this_len);
    write_le64(pkt.data() + 24, pkt_num);
    write_le64(pkt.data() + 32, op);
    if (!hdr_extra.empty()) std::memcpy(pkt.data() + 40, hdr_extra.data(), hdr_extra.size());
    if (!payload.empty())   std::memcpy(pkt.data() + this_len, payload.data(), payload.size());

    size_t sent = 0;
    idevice_status_t st = conn_->send(pkt, sent, timeout_ms);
    if (st != IDEVICE_OK) return st;

    uint8_t hdr[40];
    if (!recv_exact_afc(*conn_, hdr, sizeof(hdr), timeout_ms, st)) {
        return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
    }
    if (std::memcmp(hdr, "CFA6LPAA", 8) != 0) {
        return IDEVICE_ERR_PROTOCOL;
    }

    const uint64_t r_entire = read_le64(hdr + 8);
    const uint64_t r_this   = read_le64(hdr + 16);
    const uint64_t r_op     = read_le64(hdr + 32);
    if (r_this < 40 || r_entire < r_this || r_entire > 64ULL * 1024 * 1024) {
        return IDEVICE_ERR_PROTOCOL;
    }

    out_reply.operation = r_op;
    const size_t extra_len = static_cast<size_t>(r_this - 40);
    const size_t pay_len   = static_cast<size_t>(r_entire - r_this);

    if (extra_len > 0) {
        out_reply.header_extra.resize(extra_len);
        if (!recv_exact_afc(*conn_, out_reply.header_extra.data(), extra_len, timeout_ms, st)) {
            return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
        }
    }
    if (pay_len > 0) {
        out_reply.payload.resize(pay_len);
        if (!recv_exact_afc(*conn_, out_reply.payload.data(), pay_len, timeout_ms, st)) {
            return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
        }
    }

    if (r_op == AFC_OP_STATUS) {
        if (out_reply.header_extra.size() < 8) return IDEVICE_ERR_PROTOCOL;
        uint64_t code = read_le64(out_reply.header_extra.data());
        if (code == 0) return IDEVICE_OK;
        if (code == 8) return IDEVICE_ERR_NOT_FOUND;
        return IDEVICE_ERR_PROTOCOL;
    }
    return IDEVICE_OK;
}

idevice_status_t AfcClient::get_device_info(
    std::map<std::string, std::string>& out_info,
    uint32_t timeout_ms)
{
    out_info.clear();
    AfcReply rep;
    idevice_status_t st = transact(AFC_OP_GET_DEVINFO, {}, {}, rep, timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (rep.operation != AFC_OP_DATA) return IDEVICE_ERR_PROTOCOL;

    auto tokens = split_nul_strings(rep.payload);
    for (size_t i = 0; i + 1 < tokens.size(); i += 2) {
        out_info[tokens[i]] = tokens[i + 1];
    }
    return IDEVICE_OK;
}

idevice_status_t AfcClient::read_directory(
    std::string_view path,
    std::vector<std::string>& out_entries,
    uint32_t timeout_ms)
{
    out_entries.clear();
    std::vector<uint8_t> pbuf(path.begin(), path.end());
    pbuf.push_back(0);

    AfcReply rep;
    idevice_status_t st = transact(AFC_OP_READ_DIR, pbuf, {}, rep, timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (rep.operation != AFC_OP_DATA) return IDEVICE_ERR_PROTOCOL;

    auto raw = split_nul_strings(rep.payload);
    for (auto& name : raw) {
        if (name == "." || name == "..") continue;
        out_entries.push_back(std::move(name));
    }
    return IDEVICE_OK;
}

idevice_status_t AfcClient::get_file_info(
    std::string_view path,
    AfcFileInfo& out_info,
    uint32_t timeout_ms)
{
    out_info = {};
    std::vector<uint8_t> pbuf(path.begin(), path.end());
    pbuf.push_back(0);

    AfcReply rep;
    idevice_status_t st = transact(AFC_OP_GET_FILE_INFO, pbuf, {}, rep, timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (rep.operation != AFC_OP_DATA) return IDEVICE_ERR_PROTOCOL;

    auto tokens = split_nul_strings(rep.payload);
    for (size_t i = 0; i + 1 < tokens.size(); i += 2) {
        out_info.raw[tokens[i]] = tokens[i + 1];
    }
    if (auto it = out_info.raw.find("st_size"); it != out_info.raw.end()) {
        try { out_info.size = std::stoull(it->second); } catch (...) {}
    }
    if (auto it = out_info.raw.find("st_mtime"); it != out_info.raw.end()) {
        try { out_info.mtime_ns = std::stoull(it->second); } catch (...) {}
    }
    if (auto it = out_info.raw.find("st_ifmt"); it != out_info.raw.end()) {
        out_info.ifmt = it->second;
        out_info.is_dir = (out_info.ifmt == "S_IFDIR");
    }
    return IDEVICE_OK;
}

idevice_status_t AfcClient::make_directory(std::string_view path, uint32_t timeout_ms) {
    std::vector<uint8_t> pbuf(path.begin(), path.end());
    pbuf.push_back(0);
    AfcReply rep;
    return transact(AFC_OP_MAKE_DIR, pbuf, {}, rep, timeout_ms);
}

idevice_status_t AfcClient::remove_path(std::string_view path, uint32_t timeout_ms) {
    std::vector<uint8_t> pbuf(path.begin(), path.end());
    pbuf.push_back(0);
    AfcReply rep;
    return transact(AFC_OP_REMOVE_PATH, pbuf, {}, rep, timeout_ms);
}

idevice_status_t AfcClient::rename_path(std::string_view from, std::string_view to, uint32_t timeout_ms) {
    std::vector<uint8_t> pbuf;
    pbuf.reserve(from.size() + to.size() + 2);
    pbuf.insert(pbuf.end(), from.begin(), from.end());
    pbuf.push_back(0);
    pbuf.insert(pbuf.end(), to.begin(), to.end());
    pbuf.push_back(0);
    AfcReply rep;
    return transact(AFC_OP_RENAME_PATH, pbuf, {}, rep, timeout_ms);
}

idevice_status_t AfcClient::read_file(
    std::string_view path,
    std::vector<uint8_t>& out_data,
    AfcProgressCallback progress,
    uint32_t timeout_ms)
{
    out_data.clear();
    AfcFileInfo info{};
    idevice_status_t st = get_file_info(path, info, timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (info.is_dir) return IDEVICE_ERR_INVALID_ARG;

    std::vector<uint8_t> open_hdr(8 + path.size() + 1, 0);
    write_le64(open_hdr.data(), AFC_FOPEN_RDONLY);
    std::memcpy(open_hdr.data() + 8, path.data(), path.size());

    AfcReply open_rep;
    st = transact(AFC_OP_FILE_OPEN, open_hdr, {}, open_rep, timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (open_rep.operation != AFC_OP_FILE_OPEN_RES || open_rep.header_extra.size() < 8) {
        return IDEVICE_ERR_PROTOCOL;
    }
    const uint64_t handle = read_le64(open_rep.header_extra.data());

    out_data.reserve(static_cast<size_t>(info.size));
    constexpr uint64_t kChunk = 32768;
    while (true) {
        uint8_t read_hdr[16];
        write_le64(read_hdr + 0, handle);
        write_le64(read_hdr + 8, kChunk);

        AfcReply chunk_rep;
        st = transact(AFC_OP_READ, read_hdr, {}, chunk_rep, timeout_ms);
        if (st != IDEVICE_OK) break;
        if (chunk_rep.operation != AFC_OP_DATA) {
            st = IDEVICE_ERR_PROTOCOL;
            break;
        }
        if (chunk_rep.payload.empty()) break;
        out_data.insert(out_data.end(), chunk_rep.payload.begin(), chunk_rep.payload.end());
        if (progress) {
            progress(out_data.size(), static_cast<size_t>(info.size));
        }
        if (info.size > 0 && out_data.size() >= info.size) break;
    }

    uint8_t close_hdr[8];
    write_le64(close_hdr, handle);
    AfcReply close_rep;
    (void)transact(AFC_OP_FILE_CLOSE, close_hdr, {}, close_rep, timeout_ms);
    return st;
}

idevice_status_t AfcClient::write_file(
    std::string_view path,
    std::span<const uint8_t> data,
    AfcProgressCallback progress,
    uint32_t timeout_ms)
{
    std::vector<uint8_t> open_hdr(8 + path.size() + 1, 0);
    write_le64(open_hdr.data(), AFC_FOPEN_WRONLY);
    std::memcpy(open_hdr.data() + 8, path.data(), path.size());

    AfcReply open_rep;
    idevice_status_t st = transact(AFC_OP_FILE_OPEN, open_hdr, {}, open_rep, timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (open_rep.operation != AFC_OP_FILE_OPEN_RES || open_rep.header_extra.size() < 8) {
        return IDEVICE_ERR_PROTOCOL;
    }
    const uint64_t handle = read_le64(open_rep.header_extra.data());

    constexpr size_t kChunk = 32768;
    size_t offset = 0;
    while (offset < data.size()) {
        size_t n = std::min(kChunk, data.size() - offset);
        uint8_t wr_hdr[8];
        write_le64(wr_hdr, handle);

        AfcReply wr_rep;
        st = transact(AFC_OP_WRITE, wr_hdr, data.subspan(offset, n), wr_rep, timeout_ms);
        if (st != IDEVICE_OK) break;
        if (wr_rep.operation != AFC_OP_WRITE_ACK) {
            st = IDEVICE_ERR_PROTOCOL;
            break;
        }
        offset += n;
        if (progress) {
            progress(offset, data.size());
        }
    }
    if (data.empty() && progress) {
        progress(0, 0);
    }

    uint8_t close_hdr[8];
    write_le64(close_hdr, handle);
    AfcReply close_rep;
    (void)transact(AFC_OP_FILE_CLOSE, close_hdr, {}, close_rep, timeout_ms);
    return st;
}

idevice_status_t AfcClient::push_file(
    const std::string& local_path,
    std::string_view remote_path,
    AfcProgressCallback progress,
    uint32_t timeout_ms)
{
    std::ifstream ifs(local_path, std::ios::binary);
    if (!ifs) return IDEVICE_ERR_NOT_FOUND;
    std::vector<uint8_t> data(
        (std::istreambuf_iterator<char>(ifs)),
        std::istreambuf_iterator<char>());
    return write_file(remote_path, data, std::move(progress), timeout_ms);
}

} // namespace idevice
