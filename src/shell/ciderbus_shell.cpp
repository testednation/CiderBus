/**
 * @file ciderbus_shell.cpp
 * @brief Windows Explorer Shell Namespace Extension (CiderBusShell.dll).
 *
 * Embeds "CiderBus Apple Devices" directly inside Windows Explorer (My Computer /
 * This PC) on Windows XP SP3 (5.01 x86 / 5.02 x64) through Windows 11.
 *
 * Implements:
 *   - DllGetClassObject, DllCanUnloadNow, DllRegisterServer, DllUnregisterServer
 *   - IClassFactory
 *   - IShellFolder2 / IShellFolder / IPersistFolder2
 *   - IEnumIDList (live Apple USB device enumeration & recursive AFC directory listing)
 *   - IExtractIconA / IExtractIconW (CiderBus device icon & Shell folder/file icons)
 *   - IContextMenu ("Open in CiderBus Control Center", "Save Copy From iDevice...", "Refresh")
 */

#ifndef _WIN32
#error "ciderbus_shell.cpp is a Windows COM Shell Extension target."
#endif

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#include "ciderbus_shell_guid.h"
#include "idevice/idevice_driver.hpp"
#include "../protocol/afc.hpp"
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
    PIDL_KIND_DEVICE   = 0,
    PIDL_KIND_AFC_DIR  = 1,
    PIDL_KIND_AFC_FILE = 2,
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
    const size_t total_len = item_len + sizeof(uint16_t); /* trailing 0x0000 terminator */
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
    if (bytes < 1024) {
        os << bytes << " B";
    } else if (bytes < 1024ULL * 1024) {
        os << (bytes / 1024) << " KB";
    } else {
        os << (bytes / (1024ULL * 1024)) << " MB";
    }
    return os.str();
}

std::string get_dll_path() {
    char buf[MAX_PATH] = {};
    if (g_hinst) {
        GetModuleFileNameA(g_hinst, buf, MAX_PATH);
    }
    return std::string(buf);
}

std::string ascii_lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

/* ========================================================================= */
/* IExtractIconA / IExtractIconW                                             */
/* ========================================================================= */

class CiderBusExtractIcon final : public IExtractIconA, public IExtractIconW {
public:
    explicit CiderBusExtractIcon(PidlKind kind) : kind_(kind) {
        g_dll_refs.fetch_add(1);
    }

    ~CiderBusExtractIcon() {
        g_dll_refs.fetch_sub(1);
    }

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
        UINT /*uFlags*/, LPSTR szIconFile, UINT cchMax, int* piIndex, UINT* pwFlags) override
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
            *piIndex = (kind_ == PIDL_KIND_AFC_DIR) ? 3 : 0;
        }
        *pwFlags = GIL_PERINSTANCE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Extract(
        LPCSTR /*pszFile*/, UINT /*nIconIndex*/, HICON* /*phiconLarge*/,
        HICON* /*phiconSmall*/, UINT /*nIconSize*/) override
    {
        return S_FALSE; /* Let Shell extract from GetIconLocation */
    }

    HRESULT STDMETHODCALLTYPE GetIconLocation(
        UINT /*uFlags*/, LPWSTR szIconFile, UINT cchMax, int* piIndex, UINT* pwFlags) override
    {
        if (!szIconFile || !piIndex || !pwFlags) return E_INVALIDARG;
        std::string src = (kind_ == PIDL_KIND_DEVICE) ? get_dll_path() : std::string("shell32.dll");
        MultiByteToWideChar(CP_UTF8, 0, src.c_str(), -1, szIconFile, static_cast<int>(cchMax));
        *piIndex = (kind_ == PIDL_KIND_DEVICE) ? 0 : ((kind_ == PIDL_KIND_AFC_DIR) ? 3 : 0);
        *pwFlags = GIL_PERINSTANCE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Extract(
        LPCWSTR /*pszFile*/, UINT /*nIconIndex*/, HICON* /*phiconLarge*/,
        HICON* /*phiconSmall*/, UINT /*nIconSize*/) override
    {
        return S_FALSE;
    }

private:
    std::atomic<LONG> refs_{1};
    PidlKind kind_;
};

/* ========================================================================= */
/* IContextMenu (Open in CiderBus / Save Copy from iDevice / Refresh)        */
/* ========================================================================= */

class CiderBusContextMenu final : public IContextMenu {
public:
    explicit CiderBusContextMenu(ParsedPidl item) : item_(std::move(item)) {
        g_dll_refs.fetch_add(1);
    }

    ~CiderBusContextMenu() {
        g_dll_refs.fetch_sub(1);
    }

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

    HRESULT STDMETHODCALLTYPE QueryContextMenu(
        HMENU hmenu, UINT indexMenu, UINT idCmdFirst, UINT /*idCmdLast*/, UINT uFlags) override
    {
        if (uFlags & CMF_DEFAULTONLY) return MAKE_HRESULT(SEVERITY_SUCCESS, 0, 0);
        UINT id = idCmdFirst;
        if (item_.valid && item_.kind == PIDL_KIND_AFC_FILE) {
            InsertMenuA(hmenu, indexMenu++, MF_BYPOSITION | MF_STRING, id++, "Save Copy from iDevice...");
        }
        InsertMenuA(hmenu, indexMenu++, MF_BYPOSITION | MF_STRING, id++, "Open CiderBus Control Center");
        return MAKE_HRESULT(SEVERITY_SUCCESS, 0, id - idCmdFirst);
    }

    HRESULT STDMETHODCALLTYPE InvokeCommand(LPCMINVOKECOMMANDINFO pici) override {
        if (!pici || HIWORD(pici->lpVerb) != 0) return E_INVALIDARG;
        UINT cmd = LOWORD(pici->lpVerb);
        bool has_save = (item_.valid && item_.kind == PIDL_KIND_AFC_FILE);

        if (has_save && cmd == 0) {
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
                auto ctx = get_shell_context();
                auto sess = ctx->open_mux(item_.device_id);
                if (sess) {
                    auto afc = idevice::AfcClient::connect(sess);
                    std::vector<uint8_t> bytes;
                    if (afc && afc->read_file(item_.remote_path, bytes) == IDEVICE_OK) {
                        std::ofstream ofs(dst, std::ios::binary | std::ios::trunc);
                        ofs.write(reinterpret_cast<const char*>(bytes.data()),
                                  static_cast<std::streamsize>(bytes.size()));
                    }
                }
            }
            return S_OK;
        }

        /* Launch sibling CiderBusGUI.exe */
        std::string dll = get_dll_path();
        size_t pos = dll.find_last_of("\\/");
        std::string gui = (pos != std::string::npos) ? (dll.substr(0, pos + 1) + "CiderBusGUI.exe") : "CiderBusGUI.exe";
        ShellExecuteA(pici->hwnd, "open", gui.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetCommandString(
        UINT_PTR /*idCmd*/, UINT /*uType*/, UINT* /*pReserved*/, LPSTR pszName, UINT cchMax) override
    {
        if (pszName && cchMax > 0) pszName[0] = '\0';
        return S_OK;
    }

private:
    std::atomic<LONG> refs_{1};
    ParsedPidl item_;
};

/* ========================================================================= */
/* IEnumIDList                                                               */
/* ========================================================================= */

class CiderBusEnumIDList final : public IEnumIDList {
public:
    explicit CiderBusEnumIDList(std::vector<LPITEMIDLIST> items)
        : items_(std::move(items))
    {
        g_dll_refs.fetch_add(1);
    }

    ~CiderBusEnumIDList() {
        for (auto* p : items_) {
            if (p) CoTaskMemFree(p);
        }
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
            rgelt[fetched] = clone_pidl(items_[index_++]);
            ++fetched;
        }
        if (pceltFetched) *pceltFetched = fetched;
        return (fetched == celt) ? S_OK : S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE Skip(ULONG celt) override {
        index_ = std::min(items_.size(), index_ + static_cast<size_t>(celt));
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Reset() override {
        index_ = 0;
        return S_OK;
    }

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

    /* IPersist / IPersistFolder / IPersistFolder2 */
    HRESULT STDMETHODCALLTYPE GetClassID(CLSID* pClassID) override {
        if (!pClassID) return E_POINTER;
        *pClassID = CLSID_CiderBusShellFolder;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Initialize(LPCITEMIDLIST pidl) override {
        if (folder_pidl_) {
            CoTaskMemFree(folder_pidl_);
            folder_pidl_ = nullptr;
        }
        folder_pidl_ = clone_pidl(pidl);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetCurFolder(LPITEMIDLIST* ppidl) override {
        if (!ppidl) return E_POINTER;
        *ppidl = clone_pidl(folder_pidl_);
        return (*ppidl) ? S_OK : S_FALSE;
    }

    /* IShellFolder */
    HRESULT STDMETHODCALLTYPE ParseDisplayName(
        HWND /*hwnd*/, LPBC /*pbc*/, LPOLESTR pszDisplayName,
        ULONG* pchEaten, LPITEMIDLIST* ppidl, ULONG* pdwAttributes) override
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

    HRESULT STDMETHODCALLTYPE EnumObjects(HWND /*hwnd*/, SHCONTF grfFlags, IEnumIDList** ppenumIDList) override {
        if (!ppenumIDList) return E_POINTER;
        auto items = enumerate_children(grfFlags);
        *ppenumIDList = new CiderBusEnumIDList(std::move(items));
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE BindToObject(
        LPCITEMIDLIST pidl, LPBC /*pbc*/, REFIID riid, void** ppv) override
    {
        if (!pidl || !ppv) return E_INVALIDARG;
        *ppv = nullptr;

        auto parsed = parse_ciderbus_pidl(pidl);
        if (!parsed.valid) return E_INVALIDARG;
        if (parsed.kind == PIDL_KIND_AFC_FILE) return E_NOINTERFACE;

        auto* sub = new CiderBusShellFolder(false, parsed.device_id, parsed.remote_path);
        LPITEMIDLIST single = create_ciderbus_pidl(
            parsed.kind, parsed.mode, parsed.device_id, parsed.file_size,
            parsed.name, parsed.remote_path);
        LPITEMIDLIST full = combine_pidl(folder_pidl_, single);
        sub->Initialize(full);
        if (single) CoTaskMemFree(single);
        if (full)   CoTaskMemFree(full);

        /* Handle multi-level PIDLs recursively */
        const auto* next = reinterpret_cast<LPCITEMIDLIST>(
            reinterpret_cast<const uint8_t*>(pidl) + pidl->mkid.cb);
        HRESULT hr;
        if (next->mkid.cb != 0) {
            hr = sub->BindToObject(next, nullptr, riid, ppv);
        } else {
            hr = sub->QueryInterface(riid, ppv);
        }
        sub->Release();
        return hr;
    }

    HRESULT STDMETHODCALLTYPE BindToStorage(
        LPCITEMIDLIST /*pidl*/, LPBC /*pbc*/, REFIID /*riid*/, void** ppv) override
    {
        if (ppv) *ppv = nullptr;
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CompareIDs(LPARAM /*lParam*/, LPCITEMIDLIST pidl1, LPCITEMIDLIST pidl2) override {
        auto a = parse_ciderbus_pidl(pidl1);
        auto b = parse_ciderbus_pidl(pidl2);
        if (!a.valid || !b.valid) return MAKE_HRESULT(SEVERITY_SUCCESS, 0, 0);
        bool a_dir = (a.kind != PIDL_KIND_AFC_FILE);
        bool b_dir = (b.kind != PIDL_KIND_AFC_FILE);
        if (a_dir != b_dir) {
            return MAKE_HRESULT(SEVERITY_SUCCESS, 0, static_cast<USHORT>(a_dir ? -1 : 1));
        }
        int cmp = ascii_lower(a.name).compare(ascii_lower(b.name));
        short res = (cmp < 0) ? -1 : (cmp > 0 ? 1 : 0);
        return MAKE_HRESULT(SEVERITY_SUCCESS, 0, static_cast<USHORT>(res));
    }

    HRESULT STDMETHODCALLTYPE CreateViewObject(HWND hwndOwner, REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IShellView)) {
            SFV_CREATE sfv{};
            sfv.cbSize = sizeof(sfv);
            sfv.pshf   = static_cast<IShellFolder*>(this);
            return SHCreateShellFolderView(&sfv, reinterpret_cast<IShellView**>(ppv));
        }
        if (IsEqualIID(riid, IID_IContextMenu)) {
            (void)hwndOwner;
            *ppv = new CiderBusContextMenu(ParsedPidl{});
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE GetAttributesOf(UINT cidl, LPCITEMIDLIST* apidl, SFGAOF* rgfInOut) override {
        if (!rgfInOut) return E_INVALIDARG;
        if (cidl == 0 || !apidl) {
            *rgfInOut &= (SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_BROWSABLE);
            return S_OK;
        }
        SFGAOF mask = *rgfInOut;
        SFGAOF combined = SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_BROWSABLE | SFGAO_STREAM | SFGAO_CANCOPY;
        for (UINT i = 0; i < cidl; ++i) {
            auto p = parse_ciderbus_pidl(apidl[i]);
            SFGAOF attr = 0;
            if (p.valid) {
                if (p.kind == PIDL_KIND_DEVICE) {
                    attr = SFGAO_FOLDER | SFGAO_BROWSABLE;
                    if (p.mode == IDEVICE_MODE_NORMAL) attr |= SFGAO_HASSUBFOLDER;
                } else if (p.kind == PIDL_KIND_AFC_DIR) {
                    attr = SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_BROWSABLE;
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
        HWND /*hwndOwner*/, UINT cidl, LPCITEMIDLIST* apidl,
        REFIID riid, UINT* /*rgfReserved*/, void** ppv) override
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
            *ppv = new CiderBusContextMenu(std::move(parsed));
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE GetDisplayNameOf(LPCITEMIDLIST pidl, SHGDNF /*uFlags*/, STRRET* pName) override {
        if (!pName) return E_INVALIDARG;
        auto parsed = parse_ciderbus_pidl(pidl);
        if (!parsed.valid) return E_INVALIDARG;
        return set_strret_utf8(pName, parsed.name);
    }

    HRESULT STDMETHODCALLTYPE SetNameOf(
        HWND /*hwnd*/, LPCITEMIDLIST /*pidl*/, LPCOLESTR /*pszName*/,
        SHGDNF /*uFlags*/, LPITEMIDLIST* ppidlOut) override
    {
        if (ppidlOut) *ppidlOut = nullptr;
        return E_NOTIMPL;
    }

    /* IShellFolder2 */
    HRESULT STDMETHODCALLTYPE GetDefaultSearchGUID(GUID* /*pguid*/) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumSearches(IEnumExtraSearch** ppEnum) override {
        if (ppEnum) *ppEnum = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetDefaultColumn(DWORD /*dwRes*/, ULONG* pSort, ULONG* pDisplay) override {
        if (pSort) *pSort = 0;
        if (pDisplay) *pDisplay = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDefaultColumnState(UINT iColumn, SHCOLSTATEF* pcsFlags) override {
        if (!pcsFlags) return E_INVALIDARG;
        if (iColumn >= 4) return E_INVALIDARG;
        *pcsFlags = SHCOLSTATE_TYPE_STR | SHCOLSTATE_ONBYDEFAULT;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDetailsEx(LPCITEMIDLIST /*pidl*/, const SHCOLUMNID* /*pscid*/, VARIANT* /*pv*/) override {
        return E_NOTIMPL;
    }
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
        case 0:
            return set_strret_utf8(&psd->str, p.name);
        case 1:
            if (p.kind == PIDL_KIND_DEVICE) {
                return set_strret_utf8(&psd->str, std::string("Apple Mobile Device (") +
                                       idevice_mode_str(static_cast<idevice_mode_t>(p.mode)) + ")");
            }
            return set_strret_utf8(&psd->str, p.kind == PIDL_KIND_AFC_DIR ? "iOS Folder" : "iOS File");
        case 2:
            return set_strret_utf8(&psd->str, p.kind == PIDL_KIND_AFC_FILE ? format_size_str(p.file_size) : "");
        case 3:
            if (p.kind == PIDL_KIND_DEVICE) {
                return set_strret_utf8(&psd->str, "USB Device #" + std::to_string(p.device_id));
            }
            return set_strret_utf8(&psd->str, p.remote_path);
        default:
            return E_INVALIDARG;
        }
    }
    HRESULT STDMETHODCALLTYPE MapColumnToSCID(UINT /*iColumn*/, SHCOLUMNID* /*pscid*/) override {
        return E_NOTIMPL;
    }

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

        /* Inside a Normal-mode device: browse AFC directory */
        auto sess = ctx->open_mux(device_id_);
        if (!sess) return out;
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
    if (RegCreateKeyExA(root, subkey, 0, nullptr, 0, KEY_WRITE, nullptr, &hk, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    LONG rc = RegSetValueExA(
        hk, value_name, 0, REG_SZ,
        reinterpret_cast<const BYTE*>(data),
        static_cast<DWORD>(std::strlen(data) + 1));
    RegCloseKey(hk);
    return rc == ERROR_SUCCESS;
}

bool reg_set_dword(HKEY root, const char* subkey, const char* value_name, DWORD val) {
    HKEY hk = nullptr;
    if (RegCreateKeyExA(root, subkey, 0, nullptr, 0, KEY_WRITE, nullptr, &hk, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    LONG rc = RegSetValueExA(hk, value_name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
    RegCloseKey(hk);
    return rc == ERROR_SUCCESS;
}

void reg_delete_key_recursive(HKEY root, const char* subkey) {
    HKEY hk = nullptr;
    if (RegOpenKeyExA(root, subkey, 0, KEY_READ | KEY_WRITE, &hk) != ERROR_SUCCESS) {
        return;
    }
    char child[256];
    while (true) {
        DWORD len = sizeof(child);
        if (RegEnumKeyExA(hk, 0, child, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
            break;
        }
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
                "Browse connected Apple iOS devices and AFC storage via CiderBus");
    reg_set_str(classes_root, def_icon.c_str(), nullptr, icon_val.c_str());
    reg_set_str(classes_root, inproc.c_str(), nullptr, dll_path.c_str());
    reg_set_str(classes_root, inproc.c_str(), "ThreadingModel", "Apartment");

    DWORD attrs = SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_BROWSABLE;
    reg_set_dword(classes_root, sh_folder.c_str(), "Attributes", attrs);

    const std::string ns_key =
        std::string("Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\MyComputer\\NameSpace\\") +
        CIDERBUS_SHELL_CLSID_STR;
    reg_set_str(ns_root, ns_key.c_str(), nullptr, CIDERBUS_SHELL_NAME);

    /* XP-era Shell Extensions Approved list (best-effort) */
    reg_set_str(ns_root,
                "Software\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Approved",
                CIDERBUS_SHELL_CLSID_STR, CIDERBUS_SHELL_NAME);
    return true;
}

} // namespace

/* ========================================================================= */
/* DLL / COM Exports                                                         */
/* ========================================================================= */

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID /*lpvReserved*/) {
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
    if (!IsEqualCLSID(rclsid, CLSID_CiderBusShellFolder)) {
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    auto* cf = new CiderBusClassFactory();
    HRESULT hr = cf->QueryInterface(riid, ppv);
    cf->Release();
    return hr;
}

STDAPI DllRegisterServer(void) {
    std::string dll = get_dll_path();
    if (dll.empty()) return E_FAIL;

    /* Try per-machine (HKLM/HKCR) first; fall back to per-user (HKCU\Software\Classes) */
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

    reg_delete_key_recursive(HKEY_CLASSES_ROOT, clsid_base.c_str());
    reg_delete_key_recursive(HKEY_LOCAL_MACHINE, ns_key.c_str());
    reg_delete_key_recursive(HKEY_CURRENT_USER, hkcu_clsid.c_str());
    reg_delete_key_recursive(HKEY_CURRENT_USER, ns_key.c_str());

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return S_OK;
}

} // extern "C"
