/**
 * @file ciderbus_shell.cpp
 * @brief Windows Explorer Shell Namespace Extension v2 (CiderBusShell.dll).
 *
 * Embeds "CiderBus Apple Devices" directly inside Windows Explorer (My Computer /
 * This PC) on Windows XP SP3 (5.01 x86 / 5.02 x64) through Windows 11.
 *
 * v2 Features (100% XP-native COM / GDI / Registry APIs, zero Vista+ imports):
 *   - Two-Way Drag-and-Drop: IDropTarget (CF_HDROP drop to upload with IProgressDialog)
 *     and IDataObject (CF_HDROP drag-out staging to %TEMP%\CiderBusDrop)
 *   - Explorer Photo Thumbnails: IExtractImage (32-bit DIB HBITMAP preview for DCIM images)
 *   - Virtual Device Sub-Folders: Photos (DCIM), App Documents (HouseArrest),
 *     Crash Logs (crashreportcopymobile), Device Info.txt, plus full AFC tree
 *   - Full Shell Verbs: Save Copy, Upload File, New Folder, Rename (SetNameOf),
 *     Delete, and Open CiderBus Control Center
 */

#ifndef _WIN32
#error "ciderbus_shell.cpp is a Windows COM Shell Extension target."
#endif

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <objbase.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <direct.h>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#include "ciderbus_shell_guid.h"
#include "idevice/idevice_driver.hpp"
#include "../protocol/afc.hpp"
#include "../protocol/crash_report.hpp"
#include "../protocol/explorer_bridge.hpp"
#include "../protocol/house_arrest.hpp"
#include "../protocol/install_proxy.hpp"
#include "../protocol/lockdown.hpp"
#include "../transport/mock_transport.hpp"

namespace {

HINSTANCE g_hinst = nullptr;
std::atomic<LONG> g_dll_refs{0};
std::atomic<int>  g_mock_override{-1}; /* -1 = read registry, 0 = off, 1 = on */

/* Shared singleton demo transport so AFC virtual FS persists across Explorer navigation */
std::mutex g_ctx_mu;
std::shared_ptr<idevice::DriverContext> g_mock_ctx;

std::shared_ptr<idevice::DriverContext> get_shell_context() {
    bool use_mock = false;
    int ov = g_mock_override.load();
    if (ov >= 0) {
        use_mock = (ov != 0);
    } else {
        HKEY hk = nullptr;
        if (RegOpenKeyExA(HKEY_CURRENT_USER, CIDERBUS_SHELL_REG_KEY, 0, KEY_READ, &hk) == ERROR_SUCCESS) {
            DWORD val = 0;
            DWORD sz = sizeof(val);
            if (RegQueryValueExA(hk, "ShellMock", nullptr, nullptr, reinterpret_cast<LPBYTE>(&val), &sz) == ERROR_SUCCESS) {
                use_mock = (val != 0);
            }
            RegCloseKey(hk);
        }
    }

    if (use_mock) {
        std::lock_guard<std::mutex> lk(g_ctx_mu);
        if (!g_mock_ctx) {
            g_mock_ctx = std::make_shared<idevice::DriverContext>(
                idevice::MockUsbTransport::create_demo_transport());
        }
        return g_mock_ctx;
    }
    return idevice::DriverContext::create_default();
}

/* ========================================================================= */
/* Custom CiderBus PIDL Encoding (CoTaskMemAlloc, XP through Win11 safe)     */
/* ========================================================================= */

constexpr uint16_t kPidlMagic = 0x4342u; /* 'CB' */

enum PidlKind : uint8_t {
    PIDL_KIND_DEVICE       = 0,
    PIDL_KIND_AFC_DIR      = 1,
    PIDL_KIND_AFC_FILE     = 2,
    PIDL_KIND_VIRTUAL_DIR  = 3, /* @apps, @app:<bundle_id>:<path>, @crashes */
    PIDL_KIND_VIRTUAL_FILE = 4, /* @info, @crash:<path>, @appfile:<bundle_id>:<path> */
};

#pragma pack(push, 1)
struct CiderBusPidlHeader {
    uint16_t cb;
    uint16_t magic;
    uint8_t  kind;
    uint8_t  mode;
    uint16_t reserved;
    uint32_t device_id;
    uint64_t file_size;
    /* Followed by NUL-terminated name[], then NUL-terminated remote_path[] */
};
#pragma pack(pop)

struct ParsedPidl {
    bool        valid = false;
    PidlKind    kind = PIDL_KIND_DEVICE;
    uint8_t     mode = 0;
    uint32_t    device_id = 0;
    uint64_t    file_size = 0;
    std::string name;
    std::string remote_path;
};

LPITEMIDLIST create_ciderbus_pidl(
    PidlKind kind,
    uint8_t mode,
    uint32_t device_id,
    uint64_t file_size,
    const std::string& name,
    const std::string& remote_path)
{
    const size_t item_len = sizeof(CiderBusPidlHeader) + name.size() + 1 + remote_path.size() + 1;
    const size_t total_len = item_len + sizeof(uint16_t);
    auto* raw = static_cast<uint8_t*>(CoTaskMemAlloc(total_len));
    if (!raw) return nullptr;
    std::memset(raw, 0, total_len);

    auto* hdr = reinterpret_cast<CiderBusPidlHeader*>(raw);
    hdr->cb        = static_cast<uint16_t>(item_len);
    hdr->magic     = kPidlMagic;
    hdr->kind      = static_cast<uint8_t>(kind);
    hdr->mode      = mode;
    hdr->reserved  = 0;
    hdr->device_id = device_id;
    hdr->file_size = file_size;

    uint8_t* p = raw + sizeof(CiderBusPidlHeader);
    std::memcpy(p, name.c_str(), name.size() + 1);
    p += name.size() + 1;
    std::memcpy(p, remote_path.c_str(), remote_path.size() + 1);

    return reinterpret_cast<LPITEMIDLIST>(raw);
}

ParsedPidl parse_ciderbus_pidl(LPCITEMIDLIST pidl) {
    ParsedPidl out{};
    if (!pidl || pidl->mkid.cb < sizeof(CiderBusPidlHeader) + 2) return out;
    const auto* hdr = reinterpret_cast<const CiderBusPidlHeader*>(pidl);
    if (hdr->magic != kPidlMagic) return out;

    const char* start = reinterpret_cast<const char*>(pidl) + sizeof(CiderBusPidlHeader);
    const char* end   = reinterpret_cast<const char*>(pidl) + hdr->cb;
    const char* nul1  = static_cast<const char*>(std::memchr(start, '\0', static_cast<size_t>(end - start)));
    if (!nul1 || nul1 + 1 >= end) return out;
    const char* p2    = nul1 + 1;
    const char* nul2  = static_cast<const char*>(std::memchr(p2, '\0', static_cast<size_t>(end - p2)));
    if (!nul2) return out;

    out.valid       = true;
    out.kind        = static_cast<PidlKind>(hdr->kind);
    out.mode        = hdr->mode;
    out.device_id   = hdr->device_id;
    out.file_size   = hdr->file_size;
    out.name.assign(start, static_cast<size_t>(nul1 - start));
    out.remote_path.assign(p2, static_cast<size_t>(nul2 - p2));
    return out;
}

size_t pidl_byte_size(LPCITEMIDLIST pidl) {
    if (!pidl) return 0;
    size_t total = 2;
    const uint8_t* p = reinterpret_cast<const uint8_t*>(pidl);
    while (true) {
        uint16_t cb = 0;
        std::memcpy(&cb, p, sizeof(cb));
        if (cb == 0) break;
        total += cb;
        p += cb;
    }
    return total;
}

LPITEMIDLIST clone_pidl(LPCITEMIDLIST pidl) {
    if (!pidl) return nullptr;
    size_t sz = pidl_byte_size(pidl);
    auto* copy = static_cast<uint8_t*>(CoTaskMemAlloc(sz));
    if (!copy) return nullptr;
    std::memcpy(copy, pidl, sz);
    return reinterpret_cast<LPITEMIDLIST>(copy);
}

LPITEMIDLIST combine_pidl(LPCITEMIDLIST parent, LPCITEMIDLIST child) {
    if (!parent) return clone_pidl(child);
    if (!child)  return clone_pidl(parent);
    size_t sz1 = pidl_byte_size(parent) - 2;
    size_t sz2 = pidl_byte_size(child);
    auto* out = static_cast<uint8_t*>(CoTaskMemAlloc(sz1 + sz2));
    if (!out) return nullptr;
    std::memcpy(out, parent, sz1);
    std::memcpy(out + sz1, child, sz2);
    return reinterpret_cast<LPITEMIDLIST>(out);
}

HRESULT set_strret_utf8(STRRET* sr, const std::string& utf8) {
    if (!sr) return E_INVALIDARG;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
    if (wlen <= 0) wlen = 1;
    auto* wstr = static_cast<LPWSTR>(CoTaskMemAlloc(static_cast<size_t>(wlen) * sizeof(WCHAR)));
    if (!wstr) return E_OUTOFMEMORY;
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, wstr, wlen);
    sr->uType   = STRRET_WSTR;
    sr->pOleStr = wstr;
    return S_OK;
}

std::string format_size_str(uint64_t bytes) {
    std::ostringstream os;
    if (bytes < 1024) os << bytes << " B";
    else if (bytes < 1024ULL * 1024) os << (bytes / 1024) << " KB";
    else os << (bytes / (1024ULL * 1024)) << " MB";
    return os.str();
}

std::string get_dll_path() {
    char buf[MAX_PATH] = {};
    if (g_hinst) GetModuleFileNameA(g_hinst, buf, MAX_PATH);
    return std::string(buf);
}

std::string ascii_lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool is_file_kind(PidlKind k) {
    return k == PIDL_KIND_AFC_FILE || k == PIDL_KIND_VIRTUAL_FILE;
}

bool is_image_name(const std::string& name) {
    std::string l = ascii_lower(name);
    auto ends = [&](const char* ext) {
        size_t n = std::strlen(ext);
        return l.size() >= n && l.compare(l.size() - n, n, ext) == 0;
    };
    return ends(".jpg") || ends(".jpeg") || ends(".png") || ends(".bmp") || ends(".heic");
}

/* Unified reader for AFC files, HouseArrest app files, Crash logs, and virtual Device Info.txt */
bool read_shell_item_bytes(const ParsedPidl& item, std::vector<uint8_t>& out_bytes) {
    out_bytes.clear();
    auto ctx = get_shell_context();
    if (!ctx) return false;
    auto sess = ctx->open_mux(item.device_id);
    if (!sess) return false;

    if (item.remote_path == "@info") {
        std::ostringstream os;
        os << "=== CiderBus v1.3.0 Device Summary ===\r\n";
        auto ld = idevice::LockdownClient::connect(sess);
        if (ld) {
            idevice::LockdownDeviceInfo info{};
            if (ld->get_device_info(info) == IDEVICE_OK) {
                os << "Device Name:      " << info.device_name << "\r\n"
                   << "Product Type:     " << info.product_type << "\r\n"
                   << "iOS Version:      " << info.product_version << " (" << info.build_version << ")\r\n"
                   << "Hardware Model:   " << info.hardware_model << "\r\n"
                   << "Serial Number:    " << info.serial_number << "\r\n"
                   << "UDID:             " << info.udid << "\r\n"
                   << "CPU Architecture: " << info.cpu_architecture << "\r\n";
            }
            idevice::BatteryInfo bat{};
            if (ld->get_battery_info(bat) == IDEVICE_OK) {
                os << "Battery Level:    " << bat.current_capacity << "% "
                   << (bat.is_charging ? "(Charging)" : "(Discharging)") << "\r\n";
            }
        }
        std::string s = os.str();
        out_bytes.assign(s.begin(), s.end());
        return !out_bytes.empty();
    }

    if (item.remote_path.rfind("@crash:", 0) == 0) {
        auto cr = idevice::CrashReportClient::connect(sess);
        if (!cr) return false;
        return cr->read_report(item.remote_path.substr(7), out_bytes) == IDEVICE_OK;
    }

    if (item.remote_path.rfind("@appfile:", 0) == 0) {
        std::string rest = item.remote_path.substr(9);
        auto sep = rest.find(':');
        if (sep == std::string::npos) return false;
        std::string bid = rest.substr(0, sep);
        std::string path = rest.substr(sep + 1);
        auto afc = idevice::HouseArrestClient::open_app_afc(sess, bid);
        if (!afc) return false;
        return afc->read_file(path, out_bytes) == IDEVICE_OK;
    }

    auto afc = idevice::AfcClient::connect(sess);
    if (!afc) return false;
    return afc->read_file(item.remote_path, out_bytes) == IDEVICE_OK;
}

/* ========================================================================= */
/* IExtractImage (XP-native Explorer Photo Thumbnails for /DCIM images)      */
/* ========================================================================= */

class CiderBusExtractImage final : public IExtractImage {
public:
    explicit CiderBusExtractImage(ParsedPidl item) : item_(std::move(item)) {
        g_dll_refs.fetch_add(1);
    }

    ~CiderBusExtractImage() {
        g_dll_refs.fetch_sub(1);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IExtractImage)) {
            *ppv = static_cast<IExtractImage*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(refs_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(refs_.fetch_sub(1) - 1);
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE GetLocation(
        LPWSTR pszPathBuffer, DWORD cchMax, DWORD* pdwPriority,
        const SIZE* prgSize, DWORD dwRecClrDepth, DWORD* pdwFlags) override
    {
        if (prgSize && prgSize->cx > 0 && prgSize->cy > 0) {
            size_ = *prgSize;
        }
        (void)dwRecClrDepth;
        if (pdwPriority) *pdwPriority = 0;
        if (pszPathBuffer && cchMax > 0) {
            MultiByteToWideChar(CP_UTF8, 0, item_.remote_path.c_str(), -1, pszPathBuffer, static_cast<int>(cchMax));
        }
        if (pdwFlags) {
            *pdwFlags = (*pdwFlags & IEIFLAG_ASYNC) ? IEIFLAG_CACHE : IEIFLAG_CACHE;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Extract(HBITMAP* phBmpThumbnail) override {
        if (!phBmpThumbnail) return E_POINTER;
        *phBmpThumbnail = nullptr;

        const int w = std::max(32, std::min(256, static_cast<int>(size_.cx)));
        const int h = std::max(32, std::min(256, static_cast<int>(size_.cy)));

        std::vector<uint8_t> raw;
        read_shell_item_bytes(item_, raw);

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth       = w;
        bmi.bmiHeader.biHeight      = -h; /* top-down */
        bmi.bmiHeader.biPlanes      = 1;
        bmi.bmiHeader.biBitCount    = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        HDC hdc = CreateCompatibleDC(nullptr);
        HBITMAP hbmp = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!hbmp || !bits) {
            if (hdc) DeleteDC(hdc);
            return E_OUTOFMEMORY;
        }

        /* Render warm CiderBus photo card thumbnail using byte fingerprint colors + filename */
        uint32_t seed = 0xC1DE8B05u;
        for (size_t i = 0; i < std::min<size_t>(raw.size(), 512); ++i) {
            seed = (seed * 33u) ^ raw[i];
        }
        auto* px = static_cast<uint32_t*>(bits);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                bool border = (x < 3 || y < 3 || x >= w - 3 || y >= h - 3);
                uint8_t r, g, b;
                if (border) {
                    r = 215; g = 218; b = 224;
                } else {
                    r = static_cast<uint8_t>(90 + ((130 * y) / h) + ((seed >> 0) & 0x1Fu));
                    g = static_cast<uint8_t>(48 + ((85 * (w - x)) / w) + ((seed >> 5) & 0x1Fu));
                    b = static_cast<uint8_t>(28 + ((65 * x) / w) + ((seed >> 10) & 0x1Fu));
                }
                px[y * w + x] = (0xFFu << 24) | (static_cast<uint32_t>(r) << 16) |
                                (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
            }
        }

        HGDIOBJ oldBmp = SelectObject(hdc, hbmp);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(255, 250, 240));
        RECT rc{6, h / 2 - 14, w - 6, h - 6};
        DrawTextA(hdc, item_.name.c_str(), -1, &rc, DT_CENTER | DT_WORDBREAK | DT_END_ELLIPSIS);
        SelectObject(hdc, oldBmp);
        DeleteDC(hdc);

        *phBmpThumbnail = hbmp;
        return S_OK;
    }

private:
    std::atomic<LONG> refs_{1};
    ParsedPidl item_;
    SIZE       size_{96, 96};
};

/* ========================================================================= */
/* IDataObject (Drag OUT from Explorer to Desktop / local folders via CF_HDROP) */
/* ========================================================================= */

class CiderBusEnumFormatEtc final : public IEnumFORMATETC {
public:
    CiderBusEnumFormatEtc() { g_dll_refs.fetch_add(1); }
    ~CiderBusEnumFormatEtc() { g_dll_refs.fetch_sub(1); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IEnumFORMATETC)) {
            *ppv = static_cast<IEnumFORMATETC*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(refs_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(refs_.fetch_sub(1) - 1);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Next(ULONG celt, FORMATETC* rgelt, ULONG* pceltFetched) override {
        if (!rgelt) return E_POINTER;
        if (celt == 0 || index_ > 0) {
            if (pceltFetched) *pceltFetched = 0;
            return S_FALSE;
        }
        rgelt[0].cfFormat = CF_HDROP;
        rgelt[0].ptd      = nullptr;
        rgelt[0].dwAspect = DVASPECT_CONTENT;
        rgelt[0].lindex   = -1;
        rgelt[0].tymed    = TYMED_HGLOBAL;
        index_ = 1;
        if (pceltFetched) *pceltFetched = 1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Skip(ULONG celt) override { index_ += celt; return S_OK; }
    HRESULT STDMETHODCALLTYPE Reset() override { index_ = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE Clone(IEnumFORMATETC** ppenum) override {
        if (!ppenum) return E_POINTER;
        auto* c = new CiderBusEnumFormatEtc();
        c->index_ = index_;
        *ppenum = c;
        return S_OK;
    }

private:
    std::atomic<LONG> refs_{1};
    ULONG index_ = 0;
};

class CiderBusDataObject final : public IDataObject {
public:
    explicit CiderBusDataObject(std::vector<ParsedPidl> items) : items_(std::move(items)) {
        g_dll_refs.fetch_add(1);
    }
    ~CiderBusDataObject() { g_dll_refs.fetch_sub(1); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDataObject)) {
            *ppv = static_cast<IDataObject*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(refs_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(refs_.fetch_sub(1) - 1);
        if (r == 0) delete this;
        return r;
    }

    static bool is_auto_convert_heic_enabled() {
        HKEY hk = nullptr;
        if (RegOpenKeyExA(HKEY_CURRENT_USER, CIDERBUS_SHELL_REG_KEY, 0, KEY_READ, &hk) != ERROR_SUCCESS) {
            return true; /* default ON */
        }
        DWORD val = 1, sz = sizeof(val), type = 0;
        bool res = true;
        if (RegQueryValueExA(hk, "AutoConvertHeic", nullptr, &type, reinterpret_cast<BYTE*>(&val), &sz) == ERROR_SUCCESS &&
            type == REG_DWORD) {
            res = (val != 0);
        }
        RegCloseKey(hk);
        return res;
    }

    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* pfmt, STGMEDIUM* pmed) override {
        if (!pfmt || !pmed) return E_INVALIDARG;
        if (pfmt->cfFormat != CF_HDROP || !(pfmt->tymed & TYMED_HGLOBAL)) return DV_E_FORMATETC;

        char temp_dir[MAX_PATH] = {};
        GetTempPathA(MAX_PATH, temp_dir);
        std::string drop_dir = std::string(temp_dir) + "CiderBusDrop";
        _mkdir(drop_dir.c_str());

        const bool auto_conv = is_auto_convert_heic_enabled();
        std::string double_nul;
        for (const auto& it : items_) {
            if (!is_file_kind(it.kind)) continue;
            std::vector<uint8_t> data;
            if (!read_shell_item_bytes(it, data)) continue;

            std::string out_name = it.name;
            if (auto_conv) {
                std::string low = out_name;
                std::transform(low.begin(), low.end(), low.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if ((low.size() > 5 && (low.ends_with(".heic") || low.ends_with(".heif"))) ||
                    idevice::MediaTranscoder::is_heic_buffer(data)) {
                    std::vector<uint8_t> jpg;
                    if (idevice::MediaTranscoder::convert_heic_to_jpeg(data, jpg)) {
                        data = std::move(jpg);
                        auto dot = out_name.find_last_of('.');
                        out_name = (dot != std::string::npos ? out_name.substr(0, dot) : out_name) + ".jpg";
                    }
                } else if ((low.size() > 4 && low.ends_with(".mov")) &&
                           idevice::MediaTranscoder::is_mov_buffer(data)) {
                    std::vector<uint8_t> mp4;
                    if (idevice::MediaTranscoder::remux_mov_to_mp4(data, mp4)) {
                        data = std::move(mp4);
                        out_name = out_name.substr(0, out_name.size() - 4) + ".mp4";
                    }
                }
            }

            std::string local = drop_dir + "\\" + out_name;
            std::ofstream ofs(local, std::ios::binary | std::ios::trunc);
            if (!ofs) continue;
            if (!data.empty()) ofs.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
            ofs.close();
            double_nul += local;
            double_nul.push_back('\0');
        }
        if (double_nul.empty()) return E_FAIL;
        double_nul.push_back('\0');

        const size_t total = sizeof(DROPFILES) + double_nul.size();
        HGLOBAL hg = GlobalAlloc(GHND | GMEM_SHARE, total);
        if (!hg) return E_OUTOFMEMORY;
        auto* df = static_cast<DROPFILES*>(GlobalLock(hg));
        df->pFiles = sizeof(DROPFILES);
        df->fWide  = FALSE;
        std::memcpy(reinterpret_cast<uint8_t*>(df) + sizeof(DROPFILES), double_nul.data(), double_nul.size());
        GlobalUnlock(hg);

        pmed->tymed          = TYMED_HGLOBAL;
        pmed->hGlobal        = hg;
        pmed->pUnkForRelease = nullptr;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* pfmt) override {
        if (!pfmt) return E_INVALIDARG;
        return (pfmt->cfFormat == CF_HDROP && (pfmt->tymed & TYMED_HGLOBAL)) ? S_OK : DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC* pOut) override {
        if (pOut) pOut->ptd = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD dwDir, IEnumFORMATETC** ppEnum) override {
        if (!ppEnum) return E_POINTER;
        if (dwDir != DATADIR_GET) return E_NOTIMPL;
        *ppEnum = new CiderBusEnumFormatEtc();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }

private:
    std::atomic<LONG> refs_{1};
    std::vector<ParsedPidl> items_;
};

/* ========================================================================= */
/* IDropTarget (Drag IN from Desktop / Explorer to upload files via AFC)     */
/* ========================================================================= */

class CiderBusDropTarget final : public IDropTarget {
public:
    CiderBusDropTarget(uint32_t device_id, std::string target_dir)
        : device_id_(device_id), target_dir_(std::move(target_dir))
    {
        g_dll_refs.fetch_add(1);
    }
    ~CiderBusDropTarget() { g_dll_refs.fetch_sub(1); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDropTarget)) {
            *ppv = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(refs_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(refs_.fetch_sub(1) - 1);
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* pDataObj, DWORD, POINTL, DWORD* pdwEffect) override {
        can_accept_ = false;
        if (pDataObj) {
            FORMATETC fmt{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
            can_accept_ = (pDataObj->QueryGetData(&fmt) == S_OK);
        }
        if (pdwEffect) *pdwEffect = can_accept_ ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* pdwEffect) override {
        if (pdwEffect) *pdwEffect = can_accept_ ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragLeave() override {
        can_accept_ = false;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Drop(IDataObject* pDataObj, DWORD, POINTL, DWORD* pdwEffect) override {
        if (pdwEffect) *pdwEffect = DROPEFFECT_NONE;
        if (!pDataObj) return E_INVALIDARG;

        FORMATETC fmt{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM med{};
        if (FAILED(pDataObj->GetData(&fmt, &med))) return E_FAIL;

        HDROP hdrop = static_cast<HDROP>(GlobalLock(med.hGlobal));
        if (!hdrop) { ReleaseStgMedium(&med); return E_FAIL; }

        UINT count = DragQueryFileA(hdrop, 0xFFFFFFFFu, nullptr, 0);
        std::vector<std::string> files;
        for (UINT i = 0; i < count; ++i) {
            char buf[MAX_PATH] = {};
            if (DragQueryFileA(hdrop, i, buf, MAX_PATH) > 0) {
                files.emplace_back(buf);
            }
        }
        GlobalUnlock(med.hGlobal);
        ReleaseStgMedium(&med);

        auto ctx = get_shell_context();
        if (!ctx) return E_FAIL;
        auto sess = ctx->open_mux(device_id_);
        if (!sess) return E_FAIL;

        std::unique_ptr<idevice::AfcClient> afc;
        std::string base_dir = target_dir_;
        if (base_dir.rfind("@app:", 0) == 0) {
            std::string rest = base_dir.substr(5);
            auto sep = rest.find(':');
            std::string bid = (sep == std::string::npos) ? rest : rest.substr(0, sep);
            base_dir = (sep == std::string::npos) ? "/Documents" : rest.substr(sep + 1);
            afc = idevice::HouseArrestClient::open_app_afc(sess, bid);
        } else {
            if (base_dir.empty() || base_dir[0] == '@') base_dir = "/Downloads";
            afc = idevice::AfcClient::connect(sess);
        }
        if (!afc) return E_FAIL;

        /* Best-effort XP-native Shell IProgressDialog */
        IProgressDialog* dlg = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_ProgressDialog, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_IProgressDialog, reinterpret_cast<void**>(&dlg))) && dlg) {
            dlg->SetTitle(L"CiderBus - Copying to iDevice");
            dlg->StartProgressDialog(nullptr, nullptr, PROGDLG_NORMAL | PROGDLG_AUTOTIME, nullptr);
        }

        size_t uploaded = 0;
        for (size_t i = 0; i < files.size(); ++i) {
            if (dlg && dlg->HasUserCancelled()) break;
            std::string fname = files[i];
            auto slash = fname.find_last_of("\\/");
            if (slash != std::string::npos) fname = fname.substr(slash + 1);
            std::string remote = (base_dir == "/") ? ("/" + fname) : (base_dir + "/" + fname);
            if (dlg) dlg->SetProgress(static_cast<DWORD>(i), static_cast<DWORD>(files.size()));
            if (afc->push_file(files[i], remote) == IDEVICE_OK) ++uploaded;
        }
        if (dlg) {
            dlg->StopProgressDialog();
            dlg->Release();
        }
        if (pdwEffect && uploaded > 0) *pdwEffect = DROPEFFECT_COPY;
        return uploaded > 0 ? S_OK : E_FAIL;
    }

private:
    std::atomic<LONG> refs_{1};
    uint32_t    device_id_ = 0;
    std::string target_dir_;
    bool        can_accept_ = false;
};

/* ========================================================================= */
/* IExtractIconA / IExtractIconW                                             */
/* ========================================================================= */

class CiderBusExtractIcon final : public IExtractIconA, public IExtractIconW {
public:
    explicit CiderBusExtractIcon(PidlKind kind) : kind_(kind) {
        g_dll_refs.fetch_add(1);
    }
    ~CiderBusExtractIcon() { g_dll_refs.fetch_sub(1); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IExtractIconW)) {
            *ppv = static_cast<IExtractIconW*>(this);
        } else if (IsEqualIID(riid, IID_IExtractIconA)) {
            *ppv = static_cast<IExtractIconA*>(this);
        } else {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(refs_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(refs_.fetch_sub(1) - 1);
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE GetIconLocation(
        UINT, LPSTR szIconFile, UINT cchMax, int* piIndex, UINT* pwFlags) override
    {
        if (!szIconFile || !piIndex || !pwFlags) return E_INVALIDARG;
        if (kind_ == PIDL_KIND_DEVICE) {
            std::string dll = get_dll_path();
            std::strncpy(szIconFile, dll.c_str(), cchMax - 1);
            szIconFile[cchMax - 1] = '\0';
            *piIndex = 0;
        } else {
            std::strncpy(szIconFile, "shell32.dll", cchMax - 1);
            szIconFile[cchMax - 1] = '\0';
            *piIndex = (kind_ == PIDL_KIND_AFC_DIR || kind_ == PIDL_KIND_VIRTUAL_DIR) ? 3 : 0;
        }
        *pwFlags = GIL_PERINSTANCE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Extract(LPCSTR, UINT, HICON*, HICON*, UINT) override { return S_FALSE; }

    HRESULT STDMETHODCALLTYPE GetIconLocation(
        UINT, LPWSTR szIconFile, UINT cchMax, int* piIndex, UINT* pwFlags) override
    {
        if (!szIconFile || !piIndex || !pwFlags) return E_INVALIDARG;
        std::string src = (kind_ == PIDL_KIND_DEVICE) ? get_dll_path() : std::string("shell32.dll");
        MultiByteToWideChar(CP_UTF8, 0, src.c_str(), -1, szIconFile, static_cast<int>(cchMax));
        *piIndex = (kind_ == PIDL_KIND_DEVICE) ? 0 :
                   ((kind_ == PIDL_KIND_AFC_DIR || kind_ == PIDL_KIND_VIRTUAL_DIR) ? 3 : 0);
        *pwFlags = GIL_PERINSTANCE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Extract(LPCWSTR, UINT, HICON*, HICON*, UINT) override { return S_FALSE; }

private:
    std::atomic<LONG> refs_{1};
    PidlKind kind_;
};

/* ========================================================================= */
/* IContextMenu (Save Copy / Upload / New Folder / Delete / Control Center)  */
/* ========================================================================= */

class CiderBusContextMenu final : public IContextMenu {
public:
    CiderBusContextMenu(ParsedPidl item, uint32_t folder_dev_id = 0, std::string folder_path = "/")
        : item_(std::move(item)), folder_dev_id_(folder_dev_id), folder_path_(std::move(folder_path))
    {
        g_dll_refs.fetch_add(1);
    }
    ~CiderBusContextMenu() { g_dll_refs.fetch_sub(1); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IContextMenu)) {
            *ppv = static_cast<IContextMenu*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(refs_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(refs_.fetch_sub(1) - 1);
        if (r == 0) delete this;
        return r;
    }

    enum CmdId : UINT {
        CMD_SAVE_COPY = 0,
        CMD_UPLOAD    = 1,
        CMD_NEW_DIR   = 2,
        CMD_DELETE    = 3,
        CMD_OPEN_GUI  = 4,
    };

    HRESULT STDMETHODCALLTYPE QueryContextMenu(
        HMENU hmenu, UINT indexMenu, UINT idCmdFirst, UINT, UINT uFlags) override
    {
        if (uFlags & CMF_DEFAULTONLY) return MAKE_HRESULT(SEVERITY_SUCCESS, 0, 0);
        if (item_.valid && is_file_kind(item_.kind)) {
            InsertMenuA(hmenu, indexMenu++, MF_BYPOSITION | MF_STRING, idCmdFirst + CMD_SAVE_COPY, "Save Copy from iDevice...");
        }
        if (folder_dev_id_ != 0 && (folder_path_.empty() || folder_path_[0] == '/')) {
            InsertMenuA(hmenu, indexMenu++, MF_BYPOSITION | MF_STRING, idCmdFirst + CMD_UPLOAD, "Upload File to iDevice...");
            InsertMenuA(hmenu, indexMenu++, MF_BYPOSITION | MF_STRING, idCmdFirst + CMD_NEW_DIR, "New Folder on iDevice");
        }
        if (item_.valid && (item_.kind == PIDL_KIND_AFC_FILE || item_.kind == PIDL_KIND_AFC_DIR)) {
            InsertMenuA(hmenu, indexMenu++, MF_BYPOSITION | MF_STRING, idCmdFirst + CMD_DELETE, "Delete from iDevice");
        }
        InsertMenuA(hmenu, indexMenu++, MF_BYPOSITION | MF_STRING, idCmdFirst + CMD_OPEN_GUI, "Open CiderBus Control Center");
        return MAKE_HRESULT(SEVERITY_SUCCESS, 0, CMD_OPEN_GUI + 1);
    }

    HRESULT STDMETHODCALLTYPE InvokeCommand(LPCMINVOKECOMMANDINFO pici) override {
        if (!pici || HIWORD(pici->lpVerb) != 0) return E_INVALIDARG;
        UINT cmd = LOWORD(pici->lpVerb);

        if (cmd == CMD_SAVE_COPY && item_.valid && is_file_kind(item_.kind)) {
            char dst[MAX_PATH] = {};
            std::strncpy(dst, item_.name.c_str(), MAX_PATH - 1);
            OPENFILENAMEA ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner   = pici->hwnd;
            ofn.lpstrFilter = "All Files (*.*)\0*.*\0";
            ofn.lpstrFile   = dst;
            ofn.nMaxFile    = MAX_PATH;
            ofn.Flags       = OFN_OVERWRITEPROMPT;
            if (GetSaveFileNameA(&ofn)) {
                std::vector<uint8_t> bytes;
                if (read_shell_item_bytes(item_, bytes)) {
                    std::ofstream ofs(dst, std::ios::binary | std::ios::trunc);
                    ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
                }
            }
            return S_OK;
        }

        if (cmd == CMD_UPLOAD && folder_dev_id_ != 0) {
            char src[MAX_PATH] = {};
            OPENFILENAMEA ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner   = pici->hwnd;
            ofn.lpstrFilter = "All Files (*.*)\0*.*\0";
            ofn.lpstrFile   = src;
            ofn.nMaxFile    = MAX_PATH;
            ofn.Flags       = OFN_FILEMUSTEXIST;
            if (GetOpenFileNameA(&ofn)) {
                auto ctx = get_shell_context();
                auto sess = ctx ? ctx->open_mux(folder_dev_id_) : nullptr;
                auto afc = sess ? idevice::AfcClient::connect(sess) : nullptr;
                if (afc) {
                    std::string fn = src;
                    auto sl = fn.find_last_of("\\/");
                    if (sl != std::string::npos) fn = fn.substr(sl + 1);
                    std::string remote = (folder_path_ == "/") ? ("/" + fn) : (folder_path_ + "/" + fn);
                    afc->push_file(src, remote);
                }
            }
            return S_OK;
        }

        if (cmd == CMD_NEW_DIR && folder_dev_id_ != 0) {
            auto ctx = get_shell_context();
            auto sess = ctx ? ctx->open_mux(folder_dev_id_) : nullptr;
            auto afc = sess ? idevice::AfcClient::connect(sess) : nullptr;
            if (afc) {
                std::string remote = (folder_path_ == "/") ? "/New Folder" : (folder_path_ + "/New Folder");
                afc->make_directory(remote);
            }
            return S_OK;
        }

        if (cmd == CMD_DELETE && item_.valid && (item_.kind == PIDL_KIND_AFC_FILE || item_.kind == PIDL_KIND_AFC_DIR)) {
            auto ctx = get_shell_context();
            auto sess = ctx ? ctx->open_mux(item_.device_id) : nullptr;
            auto afc = sess ? idevice::AfcClient::connect(sess) : nullptr;
            if (afc) afc->remove_path(item_.remote_path);
            return S_OK;
        }

        std::string dll = get_dll_path();
        size_t pos = dll.find_last_of("\\/");
        std::string gui = (pos != std::string::npos) ? (dll.substr(0, pos + 1) + "CiderBusGUI.exe") : "CiderBusGUI.exe";
        ShellExecuteA(pici->hwnd, "open", gui.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetCommandString(UINT_PTR, UINT, UINT*, LPSTR pszName, UINT cchMax) override {
        if (pszName && cchMax > 0) pszName[0] = '\0';
        return S_OK;
    }

private:
    std::atomic<LONG> refs_{1};
    ParsedPidl  item_;
    uint32_t    folder_dev_id_ = 0;
    std::string folder_path_;
};

/* ========================================================================= */
/* IEnumIDList                                                               */
/* ========================================================================= */

class CiderBusEnumIDList final : public IEnumIDList {
public:
    explicit CiderBusEnumIDList(std::vector<LPITEMIDLIST> items) : items_(std::move(items)) {
        g_dll_refs.fetch_add(1);
    }
    ~CiderBusEnumIDList() {
        for (auto* p : items_) if (p) CoTaskMemFree(p);
        g_dll_refs.fetch_sub(1);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IEnumIDList)) {
            *ppv = static_cast<IEnumIDList*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(refs_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(refs_.fetch_sub(1) - 1);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Next(ULONG celt, LPITEMIDLIST* rgelt, ULONG* pceltFetched) override {
        if (!rgelt) return E_POINTER;
        ULONG fetched = 0;
        while (fetched < celt && index_ < items_.size()) {
            rgelt[fetched++] = clone_pidl(items_[index_++]);
        }
        if (pceltFetched) *pceltFetched = fetched;
        return (fetched == celt) ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Skip(ULONG celt) override {
        index_ = std::min(items_.size(), index_ + static_cast<size_t>(celt));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Reset() override { index_ = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE Clone(IEnumIDList** ppenum) override {
        if (!ppenum) return E_POINTER;
        std::vector<LPITEMIDLIST> copy;
        copy.reserve(items_.size());
        for (auto* p : items_) copy.push_back(clone_pidl(p));
        auto* e = new CiderBusEnumIDList(std::move(copy));
        e->index_ = index_;
        *ppenum = e;
        return S_OK;
    }

private:
    std::atomic<LONG> refs_{1};
    std::vector<LPITEMIDLIST> items_;
    size_t index_ = 0;
};

/* ========================================================================= */
/* IShellFolder2 / IPersistFolder2                                           */
/* ========================================================================= */

class CiderBusShellFolder final : public IShellFolder2, public IPersistFolder2 {
public:
    CiderBusShellFolder(bool is_root = true, uint32_t device_id = 0, std::string remote_path = "/")
        : is_root_(is_root), device_id_(device_id), remote_path_(std::move(remote_path))
    {
        g_dll_refs.fetch_add(1);
    }
    ~CiderBusShellFolder() {
        if (folder_pidl_) CoTaskMemFree(folder_pidl_);
        g_dll_refs.fetch_sub(1);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IShellFolder) || IsEqualIID(riid, IID_IShellFolder2)) {
            *ppv = static_cast<IShellFolder2*>(this);
        } else if (IsEqualIID(riid, IID_IPersist) || IsEqualIID(riid, IID_IPersistFolder) || IsEqualIID(riid, IID_IPersistFolder2)) {
            *ppv = static_cast<IPersistFolder2*>(this);
        } else {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(refs_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(refs_.fetch_sub(1) - 1);
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE GetClassID(CLSID* pClassID) override {
        if (!pClassID) return E_POINTER;
        *pClassID = CLSID_CiderBusShellFolder;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Initialize(LPCITEMIDLIST pidl) override {
        if (folder_pidl_) { CoTaskMemFree(folder_pidl_); folder_pidl_ = nullptr; }
        folder_pidl_ = clone_pidl(pidl);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCurFolder(LPITEMIDLIST* ppidl) override {
        if (!ppidl) return E_POINTER;
        *ppidl = clone_pidl(folder_pidl_);
        return (*ppidl) ? S_OK : S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE ParseDisplayName(
        HWND, LPBC, LPOLESTR pszDisplayName, ULONG* pchEaten, LPITEMIDLIST* ppidl, ULONG* pdwAttributes) override
    {
        if (!pszDisplayName || !ppidl) return E_INVALIDARG;
        *ppidl = nullptr;

        int n = WideCharToMultiByte(CP_UTF8, 0, pszDisplayName, -1, nullptr, 0, nullptr, nullptr);
        std::string target(static_cast<size_t>(std::max(1, n)), '\0');
        WideCharToMultiByte(CP_UTF8, 0, pszDisplayName, -1, target.data(), n, nullptr, nullptr);
        if (!target.empty() && target.back() == '\0') target.pop_back();
        std::string target_low = ascii_lower(target);

        auto children = enumerate_children(SHCONTF_FOLDERS | SHCONTF_NONFOLDERS);
        for (auto* child : children) {
            auto parsed = parse_ciderbus_pidl(child);
            if (parsed.valid && ascii_lower(parsed.name) == target_low) {
                *ppidl = clone_pidl(child);
                if (pchEaten) *pchEaten = static_cast<ULONG>(wcslen(pszDisplayName));
                if (pdwAttributes) {
                    LPCITEMIDLIST arr[1] = {*ppidl};
                    GetAttributesOf(1, arr, pdwAttributes);
                }
                for (auto* p : children) CoTaskMemFree(p);
                return S_OK;
            }
        }
        for (auto* p : children) CoTaskMemFree(p);
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }

    HRESULT STDMETHODCALLTYPE EnumObjects(HWND, SHCONTF grfFlags, IEnumIDList** ppenumIDList) override {
        if (!ppenumIDList) return E_POINTER;
        auto items = enumerate_children(grfFlags);
        *ppenumIDList = new CiderBusEnumIDList(std::move(items));
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE BindToObject(LPCITEMIDLIST pidl, LPBC, REFIID riid, void** ppv) override {
        if (!pidl || !ppv) return E_INVALIDARG;
        *ppv = nullptr;
        auto parsed = parse_ciderbus_pidl(pidl);
        if (!parsed.valid) return E_INVALIDARG;
        if (is_file_kind(parsed.kind)) return E_NOINTERFACE;

        auto* sub = new CiderBusShellFolder(false, parsed.device_id, parsed.remote_path);
        LPITEMIDLIST single = create_ciderbus_pidl(
            parsed.kind, parsed.mode, parsed.device_id, parsed.file_size,
            parsed.name, parsed.remote_path);
        LPITEMIDLIST full = combine_pidl(folder_pidl_, single);
        sub->Initialize(full);
        if (single) CoTaskMemFree(single);
        if (full)   CoTaskMemFree(full);

        const auto* next = reinterpret_cast<LPCITEMIDLIST>(
            reinterpret_cast<const uint8_t*>(pidl) + pidl->mkid.cb);
        HRESULT hr = (next->mkid.cb != 0)
            ? sub->BindToObject(next, nullptr, riid, ppv)
            : sub->QueryInterface(riid, ppv);
        sub->Release();
        return hr;
    }

    HRESULT STDMETHODCALLTYPE BindToStorage(LPCITEMIDLIST, LPBC, REFIID, void** ppv) override {
        if (ppv) *ppv = nullptr;
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CompareIDs(LPARAM, LPCITEMIDLIST pidl1, LPCITEMIDLIST pidl2) override {
        auto a = parse_ciderbus_pidl(pidl1);
        auto b = parse_ciderbus_pidl(pidl2);
        if (!a.valid || !b.valid) return MAKE_HRESULT(SEVERITY_SUCCESS, 0, 0);
        bool a_dir = !is_file_kind(a.kind);
        bool b_dir = !is_file_kind(b.kind);
        if (a_dir != b_dir) return MAKE_HRESULT(SEVERITY_SUCCESS, 0, static_cast<USHORT>(a_dir ? -1 : 1));
        int cmp = ascii_lower(a.name).compare(ascii_lower(b.name));
        short res = (cmp < 0) ? -1 : (cmp > 0 ? 1 : 0);
        return MAKE_HRESULT(SEVERITY_SUCCESS, 0, static_cast<USHORT>(res));
    }

    HRESULT STDMETHODCALLTYPE CreateViewObject(HWND, REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IShellView)) {
            SFV_CREATE sfv{};
            sfv.cbSize = sizeof(sfv);
            sfv.pshf   = static_cast<IShellFolder*>(this);
            return SHCreateShellFolderView(&sfv, reinterpret_cast<IShellView**>(ppv));
        }
        if (IsEqualIID(riid, IID_IContextMenu)) {
            *ppv = new CiderBusContextMenu(ParsedPidl{}, device_id_, remote_path_);
            return S_OK;
        }
        if (IsEqualIID(riid, IID_IDropTarget) && !is_root_) {
            *ppv = new CiderBusDropTarget(device_id_, remote_path_);
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE GetAttributesOf(UINT cidl, LPCITEMIDLIST* apidl, SFGAOF* rgfInOut) override {
        if (!rgfInOut) return E_INVALIDARG;
        if (cidl == 0 || !apidl) {
            *rgfInOut &= (SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_BROWSABLE | SFGAO_DROPTARGET);
            return S_OK;
        }
        SFGAOF mask = *rgfInOut;
        SFGAOF combined = SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_BROWSABLE |
                          SFGAO_STREAM | SFGAO_CANCOPY | SFGAO_DROPTARGET |
                          SFGAO_CANRENAME | SFGAO_CANDELETE;
        for (UINT i = 0; i < cidl; ++i) {
            auto p = parse_ciderbus_pidl(apidl[i]);
            SFGAOF attr = 0;
            if (p.valid) {
                if (p.kind == PIDL_KIND_DEVICE) {
                    attr = SFGAO_FOLDER | SFGAO_BROWSABLE | SFGAO_DROPTARGET;
                    if (p.mode == IDEVICE_MODE_NORMAL) attr |= SFGAO_HASSUBFOLDER;
                } else if (p.kind == PIDL_KIND_AFC_DIR) {
                    attr = SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_BROWSABLE |
                           SFGAO_DROPTARGET | SFGAO_CANRENAME | SFGAO_CANDELETE;
                } else if (p.kind == PIDL_KIND_VIRTUAL_DIR) {
                    attr = SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_BROWSABLE | SFGAO_DROPTARGET;
                } else if (p.kind == PIDL_KIND_AFC_FILE) {
                    attr = SFGAO_STREAM | SFGAO_CANCOPY | SFGAO_CANRENAME | SFGAO_CANDELETE;
                } else {
                    attr = SFGAO_STREAM | SFGAO_CANCOPY;
                }
            }
            combined &= attr;
        }
        *rgfInOut = combined & mask;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetUIObjectOf(
        HWND, UINT cidl, LPCITEMIDLIST* apidl, REFIID riid, UINT*, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (cidl == 0 || !apidl) return E_INVALIDARG;

        auto parsed = parse_ciderbus_pidl(apidl[0]);
        if (!parsed.valid) return E_INVALIDARG;

        if (IsEqualIID(riid, IID_IExtractIconA) || IsEqualIID(riid, IID_IExtractIconW)) {
            auto* icon = new CiderBusExtractIcon(parsed.kind);
            HRESULT hr = icon->QueryInterface(riid, ppv);
            icon->Release();
            return hr;
        }
        if (IsEqualIID(riid, IID_IContextMenu)) {
            *ppv = new CiderBusContextMenu(std::move(parsed), device_id_, remote_path_);
            return S_OK;
        }
        if (IsEqualIID(riid, IID_IDataObject)) {
            std::vector<ParsedPidl> items;
            for (UINT i = 0; i < cidl; ++i) {
                auto p = parse_ciderbus_pidl(apidl[i]);
                if (p.valid) items.push_back(std::move(p));
            }
            *ppv = new CiderBusDataObject(std::move(items));
            return S_OK;
        }
        if (IsEqualIID(riid, IID_IDropTarget) && !is_file_kind(parsed.kind)) {
            *ppv = new CiderBusDropTarget(parsed.device_id, parsed.remote_path);
            return S_OK;
        }
        if (IsEqualIID(riid, IID_IExtractImage) && is_file_kind(parsed.kind) && is_image_name(parsed.name)) {
            *ppv = new CiderBusExtractImage(std::move(parsed));
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE GetDisplayNameOf(LPCITEMIDLIST pidl, SHGDNF, STRRET* pName) override {
        if (!pName) return E_INVALIDARG;
        auto parsed = parse_ciderbus_pidl(pidl);
        if (!parsed.valid) return E_INVALIDARG;
        return set_strret_utf8(pName, parsed.name);
    }

    HRESULT STDMETHODCALLTYPE SetNameOf(
        HWND, LPCITEMIDLIST pidl, LPCOLESTR pszName, SHGDNF, LPITEMIDLIST* ppidlOut) override
    {
        if (ppidlOut) *ppidlOut = nullptr;
        if (!pidl || !pszName) return E_INVALIDARG;
        auto parsed = parse_ciderbus_pidl(pidl);
        if (!parsed.valid || (parsed.kind != PIDL_KIND_AFC_FILE && parsed.kind != PIDL_KIND_AFC_DIR)) {
            return E_NOTIMPL;
        }
        int n = WideCharToMultiByte(CP_UTF8, 0, pszName, -1, nullptr, 0, nullptr, nullptr);
        std::string new_name(static_cast<size_t>(std::max(1, n)), '\0');
        WideCharToMultiByte(CP_UTF8, 0, pszName, -1, new_name.data(), n, nullptr, nullptr);
        if (!new_name.empty() && new_name.back() == '\0') new_name.pop_back();
        if (new_name.empty()) return E_INVALIDARG;

        std::string parent = parsed.remote_path;
        auto sl = parent.find_last_of('/');
        std::string new_path = (sl == std::string::npos || sl == 0)
            ? ("/" + new_name) : (parent.substr(0, sl) + "/" + new_name);

        auto ctx = get_shell_context();
        auto sess = ctx ? ctx->open_mux(parsed.device_id) : nullptr;
        auto afc = sess ? idevice::AfcClient::connect(sess) : nullptr;
        if (!afc || afc->rename_path(parsed.remote_path, new_path) != IDEVICE_OK) return E_FAIL;

        if (ppidlOut) {
            *ppidlOut = create_ciderbus_pidl(
                parsed.kind, parsed.mode, parsed.device_id, parsed.file_size, new_name, new_path);
        }
        return S_OK;
    }

    /* IShellFolder2 */
    HRESULT STDMETHODCALLTYPE GetDefaultSearchGUID(GUID*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumSearches(IEnumExtraSearch** ppEnum) override {
        if (ppEnum) *ppEnum = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetDefaultColumn(DWORD, ULONG* pSort, ULONG* pDisplay) override {
        if (pSort) *pSort = 0;
        if (pDisplay) *pDisplay = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDefaultColumnState(UINT iColumn, SHCOLSTATEF* pcsFlags) override {
        if (!pcsFlags || iColumn >= 4) return E_INVALIDARG;
        *pcsFlags = SHCOLSTATE_TYPE_STR | SHCOLSTATE_ONBYDEFAULT;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDetailsEx(LPCITEMIDLIST, const SHCOLUMNID*, VARIANT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDetailsOf(LPCITEMIDLIST pidl, UINT iColumn, SHELLDETAILS* psd) override {
        if (!psd || iColumn >= 4) return E_INVALIDARG;
        psd->fmt = (iColumn == 2) ? LVCFMT_RIGHT : LVCFMT_LEFT;
        psd->cxChar = (iColumn == 0) ? 28 : ((iColumn == 3) ? 30 : 18);

        if (!pidl) {
            static const char* kHeaders[4] = {"Name", "Type", "Size", "Location / Mode"};
            return set_strret_utf8(&psd->str, kHeaders[iColumn]);
        }

        auto p = parse_ciderbus_pidl(pidl);
        if (!p.valid) return E_INVALIDARG;

        switch (iColumn) {
        case 0: return set_strret_utf8(&psd->str, p.name);
        case 1:
            if (p.kind == PIDL_KIND_DEVICE) {
                return set_strret_utf8(&psd->str, std::string("Apple Mobile Device (") +
                                       idevice_mode_str(static_cast<idevice_mode_t>(p.mode)) + ")");
            }
            if (p.kind == PIDL_KIND_VIRTUAL_DIR)  return set_strret_utf8(&psd->str, "iOS Virtual Folder");
            if (p.kind == PIDL_KIND_VIRTUAL_FILE) return set_strret_utf8(&psd->str, "iOS System File");
            return set_strret_utf8(&psd->str, p.kind == PIDL_KIND_AFC_DIR ? "iOS Folder" : "iOS File");
        case 2:
            return set_strret_utf8(&psd->str, is_file_kind(p.kind) ? format_size_str(p.file_size) : "");
        case 3:
            if (p.kind == PIDL_KIND_DEVICE) return set_strret_utf8(&psd->str, "USB Device #" + std::to_string(p.device_id));
            return set_strret_utf8(&psd->str, p.remote_path);
        default:
            return E_INVALIDARG;
        }
    }
    HRESULT STDMETHODCALLTYPE MapColumnToSCID(UINT, SHCOLUMNID*) override { return E_NOTIMPL; }

private:
    std::vector<LPITEMIDLIST> enumerate_children(SHCONTF grfFlags) {
        std::vector<LPITEMIDLIST> out;
        auto ctx = get_shell_context();
        if (!ctx) return out;

        if (is_root_) {
            if (!(grfFlags & SHCONTF_FOLDERS)) return out;
            auto devs = ctx->enumerate();
            for (const auto& d : devs) {
                std::ostringstream label;
                label << "Apple Device [" << d.device_id << "] (" << idevice_mode_str(d.mode) << ")";
                auto* pidl = create_ciderbus_pidl(
                    PIDL_KIND_DEVICE, static_cast<uint8_t>(d.mode), d.device_id, 0, label.str(), "/");
                if (pidl) out.push_back(pidl);
            }
            return out;
        }

        auto sess = ctx->open_mux(device_id_);
        if (!sess) return out;

        /* Virtual Folder: App Documents (HouseArrest) */
        if (remote_path_ == "@apps") {
            if (!(grfFlags & SHCONTF_FOLDERS)) return out;
            auto inst = idevice::InstallProxyClient::connect(sess);
            std::vector<idevice::InstalledAppInfo> apps;
            if (inst && inst->browse_apps("User", apps) == IDEVICE_OK) {
                for (const auto& a : apps) {
                    if (!a.file_sharing_enabled) continue;
                    std::string label = a.display_name.empty() ? a.bundle_id : a.display_name;
                    auto* pidl = create_ciderbus_pidl(
                        PIDL_KIND_VIRTUAL_DIR, static_cast<uint8_t>(IDEVICE_MODE_NORMAL),
                        device_id_, 0, label, "@app:" + a.bundle_id + ":/");
                    if (pidl) out.push_back(pidl);
                }
            }
            return out;
        }

        /* Virtual Folder: Inside a HouseArrest App sandbox */
        if (remote_path_.rfind("@app:", 0) == 0) {
            std::string rest = remote_path_.substr(5);
            auto sep = rest.find(':');
            if (sep == std::string::npos) return out;
            std::string bid = rest.substr(0, sep);
            std::string dir = rest.substr(sep + 1);
            auto afc = idevice::HouseArrestClient::open_app_afc(sess, bid);
            if (!afc) return out;
            std::vector<std::string> entries;
            if (afc->read_directory(dir, entries) != IDEVICE_OK) return out;
            for (const auto& name : entries) {
                std::string full = (dir == "/") ? ("/" + name) : (dir + "/" + name);
                idevice::AfcFileInfo info{};
                if (afc->get_file_info(full, info) != IDEVICE_OK) continue;
                if (info.is_dir && !(grfFlags & SHCONTF_FOLDERS)) continue;
                if (!info.is_dir && !(grfFlags & SHCONTF_NONFOLDERS)) continue;
                auto* pidl = create_ciderbus_pidl(
                    info.is_dir ? PIDL_KIND_VIRTUAL_DIR : PIDL_KIND_VIRTUAL_FILE,
                    static_cast<uint8_t>(IDEVICE_MODE_NORMAL),
                    device_id_, info.size, name,
                    (info.is_dir ? ("@app:" + bid + ":" + full) : ("@appfile:" + bid + ":" + full)));
                if (pidl) out.push_back(pidl);
            }
            return out;
        }

        /* Virtual Folder: Crash Logs */
        if (remote_path_ == "@crashes") {
            if (!(grfFlags & SHCONTF_NONFOLDERS)) return out;
            auto cr = idevice::CrashReportClient::connect(sess);
            std::vector<idevice::CrashReportEntry> reports;
            if (cr && cr->list_reports(reports) == IDEVICE_OK) {
                for (const auto& r : reports) {
                    auto* pidl = create_ciderbus_pidl(
                        PIDL_KIND_VIRTUAL_FILE, static_cast<uint8_t>(IDEVICE_MODE_NORMAL),
                        device_id_, r.size, r.name, "@crash:" + r.path);
                    if (pidl) out.push_back(pidl);
                }
            }
            return out;
        }

        /* Device root ("/"): expose curated virtual folders + Device Info.txt alongside AFC root */
        if (remote_path_ == "/") {
            if (grfFlags & SHCONTF_FOLDERS) {
                out.push_back(create_ciderbus_pidl(
                    PIDL_KIND_AFC_DIR, static_cast<uint8_t>(IDEVICE_MODE_NORMAL),
                    device_id_, 0, "Photos (DCIM)", "/DCIM"));
                out.push_back(create_ciderbus_pidl(
                    PIDL_KIND_AFC_DIR, static_cast<uint8_t>(IDEVICE_MODE_NORMAL),
                    device_id_, 0, "Music & Media", "/iTunes_Control/Music"));
                out.push_back(create_ciderbus_pidl(
                    PIDL_KIND_AFC_DIR, static_cast<uint8_t>(IDEVICE_MODE_NORMAL),
                    device_id_, 0, "Ringtones", "/iTunes_Control/Ringtones"));
                out.push_back(create_ciderbus_pidl(
                    PIDL_KIND_VIRTUAL_DIR, static_cast<uint8_t>(IDEVICE_MODE_NORMAL),
                    device_id_, 0, "App Documents (HouseArrest)", "@apps"));
                out.push_back(create_ciderbus_pidl(
                    PIDL_KIND_VIRTUAL_DIR, static_cast<uint8_t>(IDEVICE_MODE_NORMAL),
                    device_id_, 0, "Crash Logs", "@crashes"));
            }
            if (grfFlags & SHCONTF_NONFOLDERS) {
                out.push_back(create_ciderbus_pidl(
                    PIDL_KIND_VIRTUAL_FILE, static_cast<uint8_t>(IDEVICE_MODE_NORMAL),
                    device_id_, 512, "Device Info.txt", "@info"));
            }
        }

        /* Standard AFC directory browsing */
        auto afc = idevice::AfcClient::connect(sess);
        if (!afc) return out;

        std::vector<std::string> entries;
        if (afc->read_directory(remote_path_, entries) != IDEVICE_OK) return out;

        for (const auto& name : entries) {
            std::string full = (remote_path_ == "/") ? ("/" + name) : (remote_path_ + "/" + name);
            idevice::AfcFileInfo info{};
            if (afc->get_file_info(full, info) != IDEVICE_OK) continue;

            if (info.is_dir && !(grfFlags & SHCONTF_FOLDERS)) continue;
            if (!info.is_dir && !(grfFlags & SHCONTF_NONFOLDERS)) continue;

            auto* pidl = create_ciderbus_pidl(
                info.is_dir ? PIDL_KIND_AFC_DIR : PIDL_KIND_AFC_FILE,
                static_cast<uint8_t>(IDEVICE_MODE_NORMAL),
                device_id_, info.size, name, full);
            if (pidl) out.push_back(pidl);
        }
        return out;
    }

    std::atomic<LONG> refs_{1};
    bool is_root_ = true;
    uint32_t device_id_ = 0;
    std::string remote_path_;
    LPITEMIDLIST folder_pidl_ = nullptr;
};

/* ========================================================================= */
/* IClassFactory                                                             */
/* ========================================================================= */

class CiderBusClassFactory final : public IClassFactory {
public:
    CiderBusClassFactory() { g_dll_refs.fetch_add(1); }
    ~CiderBusClassFactory() { g_dll_refs.fetch_sub(1); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IClassFactory)) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(refs_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(refs_.fetch_sub(1) - 1);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (pUnkOuter) return CLASS_E_NOAGGREGATION;
        auto* folder = new CiderBusShellFolder(true, 0, "/");
        HRESULT hr = folder->QueryInterface(riid, ppv);
        folder->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL fLock) override {
        if (fLock) g_dll_refs.fetch_add(1);
        else g_dll_refs.fetch_sub(1);
        return S_OK;
    }

private:
    std::atomic<LONG> refs_{1};
};

/* ========================================================================= */
/* XP-Compatible Registry Helpers (Zero Vista+ RegDeleteTreeA Imports)       */
/* ========================================================================= */

bool reg_set_str(HKEY root, const char* subkey, const char* value_name, const char* data) {
    HKEY hk = nullptr;
    if (RegCreateKeyExA(root, subkey, 0, nullptr, 0, KEY_WRITE, nullptr, &hk, nullptr) != ERROR_SUCCESS) return false;
    LONG rc = RegSetValueExA(hk, value_name, 0, REG_SZ,
        reinterpret_cast<const BYTE*>(data), static_cast<DWORD>(std::strlen(data) + 1));
    RegCloseKey(hk);
    return rc == ERROR_SUCCESS;
}

bool reg_set_dword(HKEY root, const char* subkey, const char* value_name, DWORD val) {
    HKEY hk = nullptr;
    if (RegCreateKeyExA(root, subkey, 0, nullptr, 0, KEY_WRITE, nullptr, &hk, nullptr) != ERROR_SUCCESS) return false;
    LONG rc = RegSetValueExA(hk, value_name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
    RegCloseKey(hk);
    return rc == ERROR_SUCCESS;
}

void reg_delete_key_recursive(HKEY root, const char* subkey) {
    HKEY hk = nullptr;
    if (RegOpenKeyExA(root, subkey, 0, KEY_READ | KEY_WRITE, &hk) != ERROR_SUCCESS) return;
    char child[256];
    while (true) {
        DWORD len = sizeof(child);
        if (RegEnumKeyExA(hk, 0, child, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        std::string child_path = std::string(subkey) + "\\" + child;
        reg_delete_key_recursive(root, child_path.c_str());
    }
    RegCloseKey(hk);
    RegDeleteKeyA(root, subkey);
}

bool register_under_root(HKEY classes_root, HKEY ns_root, const std::string& dll_path) {
    const std::string clsid_base = std::string("CLSID\\") + CIDERBUS_SHELL_CLSID_STR;
    const std::string inproc     = clsid_base + "\\InprocServer32";
    const std::string def_icon   = clsid_base + "\\DefaultIcon";
    const std::string sh_folder  = clsid_base + "\\ShellFolder";
    const std::string icon_val   = dll_path + ",0";

    if (!reg_set_str(classes_root, clsid_base.c_str(), nullptr, CIDERBUS_SHELL_NAME)) return false;
    reg_set_str(classes_root, clsid_base.c_str(), "InfoTip",
                "Browse Apple iOS devices (Photos + HEIC->JPG, Music, Ringtones, App Docs, Crash Logs & AFC) via CiderBus v1.5.0");
    reg_set_str(classes_root, def_icon.c_str(), nullptr, icon_val.c_str());
    reg_set_str(classes_root, inproc.c_str(), nullptr, dll_path.c_str());
    reg_set_str(classes_root, inproc.c_str(), "ThreadingModel", "Apartment");

    DWORD attrs = SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_BROWSABLE | SFGAO_DROPTARGET;
    reg_set_dword(classes_root, sh_folder.c_str(), "Attributes", attrs);

    const std::string ns_key =
        std::string("Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\MyComputer\\NameSpace\\") +
        CIDERBUS_SHELL_CLSID_STR;
    reg_set_str(ns_root, ns_key.c_str(), nullptr, CIDERBUS_SHELL_NAME);
    reg_set_str(ns_root,
                "Software\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Approved",
                CIDERBUS_SHELL_CLSID_STR, CIDERBUS_SHELL_NAME);

    /* Windows AutoPlay Handler (XP SP3 - Win 11): open CiderBus directly in Windows Explorer */
    const std::string explorer_cmd =
        std::string("explorer.exe ::{20D04FE0-3AEA-1069-A2D8-08002B30309D}\\::") +
        CIDERBUS_SHELL_CLSID_STR;
    reg_set_str(classes_root, "CiderBus.AutoPlay", nullptr, "CiderBus Apple Device AutoPlay");
    reg_set_str(classes_root, "CiderBus.AutoPlay\\DefaultIcon", nullptr, icon_val.c_str());
    reg_set_str(classes_root, "CiderBus.AutoPlay\\shell\\open", nullptr, "Browse iDevice with CiderBus");
    reg_set_str(classes_root, "CiderBus.AutoPlay\\shell\\open\\command", nullptr, explorer_cmd.c_str());

    const char* ap_handler =
        "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\AutoplayHandlers\\Handlers\\CiderBusOpenExplorerHandler";
    reg_set_str(ns_root, ap_handler, "Action", "Browse iDevice in Windows Explorer");
    reg_set_str(ns_root, ap_handler, "Provider", "CiderBus");
    reg_set_str(ns_root, ap_handler, "DefaultIcon", icon_val.c_str());
    reg_set_str(ns_root, ap_handler, "InvokeProgID", "CiderBus.AutoPlay");
    reg_set_str(ns_root, ap_handler, "InvokeVerb", "open");

    reg_set_str(ns_root,
                "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\AutoplayHandlers\\EventHandlers\\ShowPicturesOnArrival",
                "CiderBusOpenExplorerHandler", "");
    reg_set_str(ns_root,
                "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\AutoplayHandlers\\EventHandlers\\DeviceArrival",
                "CiderBusOpenExplorerHandler", "");
    return true;
}

} // namespace

/* ========================================================================= */
/* DLL / COM Exports                                                         */
/* ========================================================================= */

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_hinst = hinstDLL;
        DisableThreadLibraryCalls(hinstDLL);
    }
    return TRUE;
}

extern "C" {

void __stdcall CiderBusShellSetMockMode(BOOL enabled) {
    g_mock_override.store(enabled ? 1 : 0);
}

STDAPI DllCanUnloadNow(void) {
    return (g_dll_refs.load() == 0) ? S_OK : S_FALSE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (!IsEqualCLSID(rclsid, CLSID_CiderBusShellFolder)) return CLASS_E_CLASSNOTAVAILABLE;
    auto* cf = new CiderBusClassFactory();
    HRESULT hr = cf->QueryInterface(riid, ppv);
    cf->Release();
    return hr;
}

STDAPI DllRegisterServer(void) {
    std::string dll = get_dll_path();
    if (dll.empty()) return E_FAIL;

    bool ok = register_under_root(HKEY_CLASSES_ROOT, HKEY_LOCAL_MACHINE, dll);
    if (!ok) {
        HKEY hkcu_classes = nullptr;
        if (RegCreateKeyExA(HKEY_CURRENT_USER, "Software\\Classes", 0, nullptr, 0,
                            KEY_WRITE, nullptr, &hkcu_classes, nullptr) == ERROR_SUCCESS) {
            ok = register_under_root(hkcu_classes, HKEY_CURRENT_USER, dll);
            RegCloseKey(hkcu_classes);
        }
    }
    if (!ok) return E_ACCESSDENIED;
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return S_OK;
}

STDAPI DllUnregisterServer(void) {
    const std::string clsid_base = std::string("CLSID\\") + CIDERBUS_SHELL_CLSID_STR;
    const std::string hkcu_clsid = std::string("Software\\Classes\\CLSID\\") + CIDERBUS_SHELL_CLSID_STR;
    const std::string ns_key =
        std::string("Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\MyComputer\\NameSpace\\") +
        CIDERBUS_SHELL_CLSID_STR;
    const char* ap_handler =
        "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\AutoplayHandlers\\Handlers\\CiderBusOpenExplorerHandler";

    reg_delete_key_recursive(HKEY_CLASSES_ROOT, clsid_base.c_str());
    reg_delete_key_recursive(HKEY_CLASSES_ROOT, "CiderBus.AutoPlay");
    reg_delete_key_recursive(HKEY_LOCAL_MACHINE, ns_key.c_str());
    reg_delete_key_recursive(HKEY_LOCAL_MACHINE, ap_handler);
    reg_delete_key_recursive(HKEY_CURRENT_USER, hkcu_clsid.c_str());
    reg_delete_key_recursive(HKEY_CURRENT_USER, "Software\\Classes\\CiderBus.AutoPlay");
    reg_delete_key_recursive(HKEY_CURRENT_USER, ns_key.c_str());
    reg_delete_key_recursive(HKEY_CURRENT_USER, ap_handler);

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return S_OK;
}

} // extern "C"
