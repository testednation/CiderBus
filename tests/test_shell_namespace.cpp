/**
 * @file test_shell_namespace.cpp
 * @brief Windows COM verification test for CiderBusShell.dll Explorer Namespace Extension.
 *
 * Exercises DllGetClassObject, IClassFactory, IShellFolder2, IEnumIDList,
 * GetDisplayNameOf, GetDetailsOf, GetUIObjectOf (IExtractIconW + IContextMenu),
 * recursive BindToObject into AFC folders (/Downloads/CiderBus_Welcome.txt),
 * DllRegisterServer / DllUnregisterServer, and DllCanUnloadNow under Wine XP x86/x64.
 */

#ifndef _WIN32
#error "Windows-only COM test."
#endif

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <shlobj.h>

#include <cassert>
#include <cstring>
#include <iostream>
#include <string>

#include "shell/ciderbus_shell_guid.h"

namespace {

std::string strret_to_utf8(const STRRET& sr) {
    assert(sr.uType == STRRET_WSTR && sr.pOleStr != nullptr);
    int n = WideCharToMultiByte(CP_UTF8, 0, sr.pOleStr, -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n : 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, sr.pOleStr, -1, s.data(), n, nullptr, nullptr);
    if (!s.empty() && s.back() == '\0') s.pop_back();
    CoTaskMemFree(sr.pOleStr);
    return s;
}

} // namespace

int main() {
    HRESULT hr = CoInitialize(nullptr);
    assert(SUCCEEDED(hr));

    HMODULE hMod = LoadLibraryA("CiderBusShell.dll");
    assert(hMod != nullptr);

    using SetMockFn = void (__stdcall*)(BOOL);
    using GetCoFn   = HRESULT (STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);
    using UnloadFn  = HRESULT (STDAPICALLTYPE*)();
    using RegFn     = HRESULT (STDAPICALLTYPE*)();

    auto pSetMock = reinterpret_cast<SetMockFn>(reinterpret_cast<void*>(GetProcAddress(hMod, "CiderBusShellSetMockMode")));
    auto pGetCo   = reinterpret_cast<GetCoFn>(reinterpret_cast<void*>(GetProcAddress(hMod, "DllGetClassObject")));
    auto pUnload  = reinterpret_cast<UnloadFn>(reinterpret_cast<void*>(GetProcAddress(hMod, "DllCanUnloadNow")));
    auto pReg     = reinterpret_cast<RegFn>(reinterpret_cast<void*>(GetProcAddress(hMod, "DllRegisterServer")));
    auto pUnreg   = reinterpret_cast<RegFn>(reinterpret_cast<void*>(GetProcAddress(hMod, "DllUnregisterServer")));
    assert(pSetMock && pGetCo && pUnload && pReg && pUnreg);

    /* Enable demo devices in-process */
    pSetMock(TRUE);

    /* 1. Test Explorer registration & unregistration round-trip */
    assert(SUCCEEDED(pReg()));
    assert(SUCCEEDED(pUnreg()));

    /* 2. Instantiate IShellFolder2 via IClassFactory */
    {
        IClassFactory* cf = nullptr;
        assert(SUCCEEDED(pGetCo(CLSID_CiderBusShellFolder, IID_IClassFactory, reinterpret_cast<void**>(&cf))));
        assert(cf != nullptr);

        IShellFolder2* root = nullptr;
        assert(SUCCEEDED(cf->CreateInstance(nullptr, IID_IShellFolder2, reinterpret_cast<void**>(&root))));
        assert(root != nullptr);
        cf->Release();

        /* Enumerate root devices */
        IEnumIDList* penum = nullptr;
        assert(SUCCEEDED(root->EnumObjects(nullptr, SHCONTF_FOLDERS, &penum)));
        assert(penum != nullptr);

        LPITEMIDLIST normal_pidl = nullptr;
        int dev_count = 0;
        LPITEMIDLIST item = nullptr;
        ULONG fetched = 0;
        while (penum->Next(1, &item, &fetched) == S_OK && fetched == 1) {
            ++dev_count;
            STRRET sr{};
            assert(SUCCEEDED(root->GetDisplayNameOf(item, SHGDN_NORMAL, &sr)));
            std::string name = strret_to_utf8(sr);

            SHELLDETAILS sd{};
            assert(SUCCEEDED(root->GetDetailsOf(item, 1, &sd)));
            std::string type_str = strret_to_utf8(sd.str);
            assert(type_str.find("Apple Mobile Device") != std::string::npos);

            /* Verify IExtractIconW & IContextMenu */
            LPCITEMIDLIST arr[1] = {item};
            IExtractIconW* icon = nullptr;
            assert(SUCCEEDED(root->GetUIObjectOf(nullptr, 1, arr, IID_IExtractIconW, nullptr, reinterpret_cast<void**>(&icon))));
            WCHAR icon_file[MAX_PATH] = {};
            int idx = -1;
            UINT flags = 0;
            assert(SUCCEEDED(icon->GetIconLocation(0, icon_file, MAX_PATH, &idx, &flags)));
            assert(idx == 0);
            icon->Release();

            IContextMenu* cm = nullptr;
            assert(SUCCEEDED(root->GetUIObjectOf(nullptr, 1, arr, IID_IContextMenu, nullptr, reinterpret_cast<void**>(&cm))));
            cm->Release();

            if (name.find("Normal") != std::string::npos) {
                normal_pidl = item;
            } else {
                CoTaskMemFree(item);
            }
        }
        penum->Release();
        assert(dev_count == 3);
        assert(normal_pidl != nullptr);

        /* 3. BindToObject into the Normal iDevice -> enumerate AFC root */
        IShellFolder2* dev_folder = nullptr;
        assert(SUCCEEDED(root->BindToObject(normal_pidl, nullptr, IID_IShellFolder2, reinterpret_cast<void**>(&dev_folder))));
        CoTaskMemFree(normal_pidl);

        IEnumIDList* afc_enum = nullptr;
        assert(SUCCEEDED(dev_folder->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, &afc_enum)));
        LPITEMIDLIST downloads_pidl = nullptr;
        int afc_root_count = 0;
        while (afc_enum->Next(1, &item, &fetched) == S_OK && fetched == 1) {
            ++afc_root_count;
            STRRET sr{};
            assert(SUCCEEDED(dev_folder->GetDisplayNameOf(item, SHGDN_NORMAL, &sr)));
            std::string name = strret_to_utf8(sr);
            if (name == "Downloads") {
                downloads_pidl = item;
            } else {
                CoTaskMemFree(item);
            }
        }
        afc_enum->Release();
        assert(afc_root_count >= 4);
        assert(downloads_pidl != nullptr);

        /* 4. BindToObject into /Downloads -> verify CiderBus_Welcome.txt */
        IShellFolder2* dl_folder = nullptr;
        assert(SUCCEEDED(dev_folder->BindToObject(downloads_pidl, nullptr, IID_IShellFolder2, reinterpret_cast<void**>(&dl_folder))));
        CoTaskMemFree(downloads_pidl);

        IEnumIDList* dl_enum = nullptr;
        assert(SUCCEEDED(dl_folder->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, &dl_enum)));
        bool found_welcome = false;
        while (dl_enum->Next(1, &item, &fetched) == S_OK && fetched == 1) {
            STRRET sr{};
            assert(SUCCEEDED(dl_folder->GetDisplayNameOf(item, SHGDN_NORMAL, &sr)));
            std::string name = strret_to_utf8(sr);
            if (name == "CiderBus_Welcome.txt") {
                found_welcome = true;
                SHELLDETAILS sd{};
                assert(SUCCEEDED(dl_folder->GetDetailsOf(item, 2, &sd)));
                std::string sz = strret_to_utf8(sd.str);
                assert(sz.find("B") != std::string::npos);
            }
            CoTaskMemFree(item);
        }
        dl_enum->Release();
        assert(found_welcome);

        dl_folder->Release();
        dev_folder->Release();
        root->Release();
    }

    assert(pUnload() == S_OK);
    FreeLibrary(hMod);
    CoUninitialize();

    std::cout << "test_shell_namespace PASSED\n";
    return 0;
}
