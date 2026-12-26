#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "store.hpp"
#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
#include <ole2.h>
#include <vector>
#include <string>
#include <algorithm>
#include <memory>
#include <functional>

namespace sp {

static const UINT WM_SHELL_DROP = WM_APP + 30;
static const DWORD DROPEFFECT_COPY_SP = 1;

struct ShellDropPayload {
    std::vector<std::wstring> files;
    std::vector<Json> shell;
};

// Native C++ IDropTarget: no Python ctypes callback reentrancy issue.
class ShellDropTarget : public IDropTarget {
public:
    explicit ShellDropTarget(HWND hwnd) : ref_(1), hwnd_(hwnd) {}
    virtual ~ShellDropTarget() = default;

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *ppv = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return (ULONG)InterlockedIncrement(&ref_); }
    STDMETHODIMP_(ULONG) Release() override {
        LONG r = InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return (ULONG)r;
    }

    // 与 Python 版一致：从数据源允许的 DROPEFFECT 中挑选 COPY > LINK > MOVE。
    // 虚拟 Shell 项（此电脑/回收站）常不允许 COPY，硬编码 COPY 会被系统判为
    // DROPEFFECT_NONE，表现为 DragEnter 有反应但松手不触发 Drop。
    static DWORD pick_effect(DWORD allowed) {
        if (allowed & DROPEFFECT_COPY) return DROPEFFECT_COPY;
        if (allowed & DROPEFFECT_LINK) return DROPEFFECT_LINK;
        if (allowed & DROPEFFECT_MOVE) return DROPEFFECT_MOVE;
        return DROPEFFECT_NONE;
    }
    STDMETHODIMP DragEnter(IDataObject* pDataObj, DWORD grf, POINTL pt, DWORD* pdwEffect) override {
        DWORD allowed = pdwEffect ? *pdwEffect : 0;
        DWORD chosen = pick_effect(allowed);
        if (pdwEffect) *pdwEffect = chosen;
        RpcHost::debug("[cpp-drop] DragEnter allowed=" + std::to_string((unsigned)allowed) +
                       " chosen=" + std::to_string((unsigned)chosen));
        return S_OK;
    }
    STDMETHODIMP DragOver(DWORD, POINTL, DWORD* pdwEffect) override {
        if (pdwEffect) *pdwEffect = pick_effect(*pdwEffect);
        return S_OK;
    }
    STDMETHODIMP DragLeave() override {
        RpcHost::debug("[cpp-drop] DragLeave");
        return S_OK;
    }
    STDMETHODIMP Drop(IDataObject* pDataObj, DWORD, POINTL, DWORD* pdwEffect) override {
        RpcHost::debug("[cpp-drop] Drop enter");
        if (pdwEffect) *pdwEffect = pick_effect(*pdwEffect);
        if (!pDataObj || !IsWindow(hwnd_)) return S_OK;
        ShellDropPayload* pl = new ShellDropPayload();
        // 1) CF_HDROP first: real file/folder paths are most reliable here.
        FORMATETC fe2 = {};
        fe2.cfFormat = CF_HDROP;
        fe2.dwAspect = DVASPECT_CONTENT;
        fe2.lindex = -1;
        fe2.tymed = TYMED_HGLOBAL;
        STGMEDIUM stm2 = {};
        if (SUCCEEDED(pDataObj->GetData(&fe2, &stm2)) && stm2.tymed == TYMED_HGLOBAL && stm2.hGlobal) {
            HDROP hd = (HDROP)stm2.hGlobal;
            UINT n = DragQueryFileW(hd, 0xFFFFFFFF, nullptr, 0);
            for (UINT i = 0; i < n; ++i) {
                wchar_t buf[2048];
                if (DragQueryFileW(hd, i, buf, 2048)) pl->files.push_back(buf);
            }
            ReleaseStgMedium(&stm2);
        }
        // 2) CFSTR_SHELLIDLIST (CIDA): needed for virtual shell items such as
        //    "This PC" / "Recycle Bin" which have no CF_HDROP file path.
        UINT cfShell = RegisterClipboardFormatW(L"Shell IDList Array");
        FORMATETC fe = {};
        fe.cfFormat = (SHORT)cfShell;
        fe.dwAspect = DVASPECT_CONTENT;
        fe.lindex = -1;
        fe.tymed = TYMED_HGLOBAL;
        STGMEDIUM stm = {};
        if (SUCCEEDED(pDataObj->GetData(&fe, &stm)) && stm.tymed == TYMED_HGLOBAL && stm.hGlobal) {
            parse_shell_idlist(stm.hGlobal, *pl);
            ReleaseStgMedium(&stm);
        }
        RpcHost::debug("[cpp-drop] files=" + std::to_string(pl->files.size()) +
                       " shell=" + std::to_string(pl->shell.size()));
        if (pl->files.empty() && pl->shell.empty()) {
            IEnumFORMATETC* en = nullptr;
            if (SUCCEEDED(pDataObj->EnumFormatEtc(DATADIR_GET, &en)) && en) {
                std::string fmts;
                FORMATETC f = {};
                while (en->Next(1, &f, nullptr) == S_OK) {
                    fmts += std::to_string((unsigned)f.cfFormat) + ",";
                    if (f.ptd) { CoTaskMemFree(f.ptd); f.ptd = nullptr; }
                }
                en->Release();
                RpcHost::debug("[cpp-drop] available formats=" + fmts);
            }
            delete pl; return S_OK;
        }
        for (const auto& it : pl->shell) {
            RpcHost::debug("[cpp-drop] shell name=" +
                           (it.find("name") ? it["name"].as_string() : "") +
                           " value=" + (it.find("value") ? it["value"].as_string() : ""));
        }
        PostMessageW(hwnd_, WM_SHELL_DROP, 0, (LPARAM)pl);
        return S_OK;
    }

    static void consume(WPARAM, LPARAM lp,
                        const std::function<void(const std::vector<std::wstring>&)>& files_cb,
                        const std::function<void(const std::vector<Json>&)>& shell_cb) {
        std::unique_ptr<ShellDropPayload> pl((ShellDropPayload*)lp);
        if (!pl) return;
        if (!pl->files.empty() && files_cb) files_cb(pl->files);
        if (!pl->shell.empty() && shell_cb) shell_cb(pl->shell);
    }

private:
    static bool parse_shell_idlist(HGLOBAL hg, ShellDropPayload& out) {
        // CIDA / IDA layout: UINT cItems at offset 0, then aOffsets[cItems+1]
        // starting at offset 4 (aOffsets[0] is the parent PIDL, aOffsets[1..n]
        // are the child PIDLs). All offsets are relative to the CIDA base.
        BYTE* base = (BYTE*)GlobalLock(hg);
        if (!base) return false;
        SIZE_T total = GlobalSize(hg);
        bool any = false;
        auto pidl_len = [&](BYTE* p, SIZE_T off, SIZE_T& len) -> bool {
            len = 0;
            while (off + len + 2 <= total) {
                USHORT cb = *(USHORT*)(p + len);
                if (cb == 0) return true;
                if (cb & 1 || cb > 0x4000 || len + cb > 32768) return false;
                len += cb;
            }
            return false;
        };
        if (total >= 8) {
            UINT n = *(UINT*)base;
            if (n > 0 && n < 256 && total >= 4 + (SIZE_T)(n + 1) * 4) {
                UINT* offs = (UINT*)(base + 4);
                SIZE_T plen = 0;
                BYTE* parent = base + offs[0];
                if (offs[0] < total && pidl_len(parent, offs[0], plen)) {
                    for (UINT i = 1; i <= n; ++i) {
                        if (offs[i] >= total) continue;
                        BYTE* child = base + offs[i];
                        SIZE_T clen = 0;
                        if (!pidl_len(child, offs[i], clen)) continue;
                        // Absolute PIDL = parent (without terminator) +
                        // child (without terminator) + 2-byte zero terminator.
                        std::vector<BYTE> full(plen + clen + 2, 0);
                        if (plen) memcpy(full.data(), parent, plen);
                        if (clen) memcpy(full.data() + plen, child, clen);
                        LPITEMIDLIST pidl = (LPITEMIDLIST)full.data();
                        PWSTR parsing = nullptr, display = nullptr;
                        if (SUCCEEDED(SHGetNameFromIDList(pidl, SIGDN_DESKTOPABSOLUTEPARSING, &parsing)) && parsing) {
                            SHGetNameFromIDList(pidl, SIGDN_NORMALDISPLAY, &display);
                            std::string p = wide_to_utf8(parsing);
                            std::string nm = display ? wide_to_utf8(display) : p;
                            std::wstring low = parsing;
                            std::transform(low.begin(), low.end(), low.begin(), ::towlower);
                            bool is_virtual = (p.find("::{") == 0 || low.find(L"shell:") == 0);
                            if (is_virtual) {
                                Json it = Json::object();
                                it["name"] = Json::string(nm);
                                it["kind"] = Json::string("shell");
                                it["value"] = Json::string(p);
                                it["icon"] = Json::string("ph:folder");
                                it["iconPath"] = Json::string(p);
                                it["shellParsing"] = Json::string(p);
                                out.shell.push_back(it);
                                any = true;
                            } else {
                                wchar_t path[MAX_PATH] = {0};
                                std::wstring wp = SHGetPathFromIDListW(pidl, path) && path[0]
                                                  ? std::wstring(path) : std::wstring(parsing);
                                bool exists = wp.size() < MAX_PATH &&
                                              GetFileAttributesW(wp.c_str()) != INVALID_FILE_ATTRIBUTES;
                                if (exists) {
                                    if (std::find(out.files.begin(), out.files.end(), wp) == out.files.end()) {
                                        out.files.push_back(wp);
                                        any = true;
                                    }
                                } else {
                                    Json it = Json::object();
                                    it["name"] = Json::string(nm);
                                    it["kind"] = Json::string("shell");
                                    it["value"] = Json::string(p);
                                    it["icon"] = Json::string("ph:folder");
                                    it["iconPath"] = Json::string(p);
                                    it["shellParsing"] = Json::string(p);
                                    out.shell.push_back(it);
                                    any = true;
                                }
                            }
                            CoTaskMemFree(parsing);
                            if (display) CoTaskMemFree(display);
                        }
                    }
                }
            }
        }
        GlobalUnlock(hg);
        return any;
    }

    LONG ref_;
    HWND hwnd_;
};

} // namespace sp
