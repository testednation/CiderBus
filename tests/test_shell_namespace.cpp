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
        bool found_music = false;
        bool found_ringtones = false;
        int afc_root_count = 0;
        while (afc_enum->Next(1, &item, &fetched) == S_OK && fetched == 1) {
            ++afc_root_count;
            STRRET sr{};
            assert(SUCCEEDED(dev_folder->GetDisplayNameOf(item, SHGDN_NORMAL, &sr)));
            std::string name = strret_to_utf8(sr);
            if (name == "Music & Media") found_music = true;
            if (name == "Ringtones")     found_ringtones = true;
            if (name == "Downloads") {
                downloads_pidl = item;
            } else {
                CoTaskMemFree(item);
            }
        }
        afc_enum->Release();
        assert(afc_root_count >= 6);
        assert(found_music && found_ringtones);
        assert(downloads_pidl != nullptr);

        /* 4. BindToObject into /Downloads -> verify CiderBus_Welcome.txt + IDataObject + IDropTarget */
        IShellFolder2* dl_folder = nullptr;
        assert(SUCCEEDED(dev_folder->BindToObject(downloads_pidl, nullptr, IID_IShellFolder2, reinterpret_cast<void**>(&dl_folder))));
        CoTaskMemFree(downloads_pidl);

        IDropTarget* drop_target = nullptr;
        assert(SUCCEEDED(dl_folder->CreateViewObject(nullptr, IID_IDropTarget, reinterpret_cast<void**>(&drop_target))));
        assert(drop_target != nullptr);
        drop_target->Release();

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

                /* Verify IDataObject (drag-out CF_HDROP) */
                LPCITEMIDLIST arr[1] = {item};
                IDataObject* dobj = nullptr;
                assert(SUCCEEDED(dl_folder->GetUIObjectOf(nullptr, 1, arr, IID_IDataObject, nullptr, reinterpret_cast<void**>(&dobj))));
                FORMATETC fmt{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
                assert(dobj->QueryGetData(&fmt) == S_OK);
                STGMEDIUM med{};
                assert(SUCCEEDED(dobj->GetData(&fmt, &med)));
                ReleaseStgMedium(&med);
                dobj->Release();
            }
            CoTaskMemFree(item);
        }
        dl_enum->Release();
        assert(found_welcome);

        /* 5. Verify v2 Virtual Folders (App Documents, Crash Logs, Device Info.txt) + IExtractImage thumbnail */
        LPITEMIDLIST dcim_pidl = nullptr, crashes_pidl = nullptr, apps_pidl = nullptr, info_pidl = nullptr;
        IEnumIDList* v_enum = nullptr;
        assert(SUCCEEDED(dev_folder->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, &v_enum)));
        while (v_enum->Next(1, &item, &fetched) == S_OK && fetched == 1) {
            STRRET sr{};
            assert(SUCCEEDED(dev_folder->GetDisplayNameOf(item, SHGDN_NORMAL, &sr)));
            std::string name = strret_to_utf8(sr);
            if (name == "Photos (DCIM)") dcim_pidl = item;
            else if (name == "Crash Logs") crashes_pidl = item;
            else if (name == "App Documents (HouseArrest)") apps_pidl = item;
            else if (name == "Device Info.txt") info_pidl = item;
            else CoTaskMemFree(item);
        }
        v_enum->Release();
        assert(dcim_pidl && crashes_pidl && apps_pidl && info_pidl);
        CoTaskMemFree(info_pidl);

        /* Check Crash Logs virtual folder */
        IShellFolder2* cr_folder = nullptr;
        assert(SUCCEEDED(dev_folder->BindToObject(crashes_pidl, nullptr, IID_IShellFolder2, reinterpret_cast<void**>(&cr_folder))));
        CoTaskMemFree(crashes_pidl);
        IEnumIDList* cr_enum = nullptr;
        assert(SUCCEEDED(cr_folder->EnumObjects(nullptr, SHCONTF_NONFOLDERS, &cr_enum)));
        int crash_cnt = 0;
        while (cr_enum->Next(1, &item, &fetched) == S_OK && fetched == 1) { ++crash_cnt; CoTaskMemFree(item); }
        cr_enum->Release();
        cr_folder->Release();
        assert(crash_cnt == 2);

        /* Check App Documents (HouseArrest) virtual folder */
        IShellFolder2* app_folder = nullptr;
        assert(SUCCEEDED(dev_folder->BindToObject(apps_pidl, nullptr, IID_IShellFolder2, reinterpret_cast<void**>(&app_folder))));
        CoTaskMemFree(apps_pidl);
        IEnumIDList* app_enum = nullptr;
        assert(SUCCEEDED(app_folder->EnumObjects(nullptr, SHCONTF_FOLDERS, &app_enum)));
        int app_cnt = 0;
        while (app_enum->Next(1, &item, &fetched) == S_OK && fetched == 1) { ++app_cnt; CoTaskMemFree(item); }
        app_enum->Release();
        app_folder->Release();
        assert(app_cnt >= 2);

        /* Check IExtractImage thumbnail extraction on /DCIM/100APPLE/IMG_0002.PNG */
        IShellFolder2* dcim_folder = nullptr;
        assert(SUCCEEDED(dev_folder->BindToObject(dcim_pidl, nullptr, IID_IShellFolder2, reinterpret_cast<void**>(&dcim_folder))));
        CoTaskMemFree(dcim_pidl);
        LPITEMIDLIST apple_pidl = nullptr;
        assert(SUCCEEDED(dcim_folder->ParseDisplayName(nullptr, nullptr, const_cast<LPOLESTR>(L"100APPLE"), nullptr, &apple_pidl, nullptr)));
        IShellFolder2* a100_folder = nullptr;
        assert(SUCCEEDED(dcim_folder->BindToObject(apple_pidl, nullptr, IID_IShellFolder2, reinterpret_cast<void**>(&a100_folder))));
        CoTaskMemFree(apple_pidl);

        LPITEMIDLIST png_pidl = nullptr;
        assert(SUCCEEDED(a100_folder->ParseDisplayName(nullptr, nullptr, const_cast<LPOLESTR>(L"IMG_0002.PNG"), nullptr, &png_pidl, nullptr)));
        LPCITEMIDLIST png_arr[1] = {png_pidl};
        IExtractImage* thumb = nullptr;
        assert(SUCCEEDED(a100_folder->GetUIObjectOf(nullptr, 1, png_arr, IID_IExtractImage, nullptr, reinterpret_cast<void**>(&thumb))));
        WCHAR loc[MAX_PATH] = {};
        DWORD prio = 0, tflags = 0;
        SIZE req_sz{96, 96};
        assert(SUCCEEDED(thumb->GetLocation(loc, MAX_PATH, &prio, &req_sz, 32, &tflags)));
        HBITMAP hbmp = nullptr;
        assert(SUCCEEDED(thumb->Extract(&hbmp)));
        assert(hbmp != nullptr);
        DeleteObject(hbmp);
        thumb->Release();
        CoTaskMemFree(png_pidl);

        a100_folder->Release();
        dcim_folder->Release();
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
