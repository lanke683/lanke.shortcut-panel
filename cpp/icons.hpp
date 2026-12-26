#pragma once
#include "store.hpp"
#include <windows.h>
#include <gdiplus.h>
#include <shlobj.h>
#include <commoncontrols.h>
#include <unordered_map>
#include <list>
#include <mutex>
#include <algorithm>

namespace sp {

static const GUID IID_IImageList_SP = {0x46EB5926, 0x582E, 0x4017, {0x9F, 0xDF, 0xE8, 0x99, 0x8D, 0xAA, 0x09, 0x50}};
static const int SHIL_EXTRALARGE_SP = 0x00000002;
static const int SHIL_JUMBO_SP = 0x00000004;

class IconStore {
public:
    IconStore() : gdiplus_token_(0) {
        Gdiplus::GdiplusStartupInput si;
        Gdiplus::GdiplusStartup(&gdiplus_token_, &si, nullptr);
    }
    ~IconStore() {
        clear_all();
        if (gdiplus_token_) Gdiplus::GdiplusShutdown(gdiplus_token_);
    }

    // popup=true uses 48x48 source (方案 A: lower popup cache footprint);
    // main panel tiles use Jumbo 256x256.
    // 与 Python 版一致：一律取系统 Shell 图标（HICON），图片文件不在这里转 GDI+ 对象；
    // 自定义 img: 图片由 Launcher::draw_picture 用 GDI+ 内存流直接绘制。
    HICON icon(const std::wstring& path, bool popup = false) {
        if (path.empty()) return nullptr;
        std::lock_guard<std::mutex> lk(mtx_);
        auto& cache = popup ? popup_cache_ : main_cache_;
        auto& order = popup ? popup_order_ : main_order_;
        auto& limit = popup ? popup_limit_ : main_limit_;
        auto it = cache.find(path);
        if (it != cache.end()) return it->second;
        HICON h = load(path, popup);
        if (!h) return nullptr;
        // 主面板只画 59px，缓存 256px Jumbo 太浪费；降到 96px 再缓存，
        // 失败时保留原图标，不会丢图标。弹层仍用 48px 源。
        if (!popup) {
            HICON small = downscale(h, 96);
            if (small) { DestroyIcon(h); h = small; }
        }
        cache[path] = h;
        order.push_back(path);
        while ((int)order.size() > limit) {
            HICON old = cache[order.front()];
            if (old) DestroyIcon(old);
            cache.erase(order.front());
            order.pop_front();
        }
        return h;
    }

    void clear_popup() {
        std::lock_guard<std::mutex> lk(mtx_);
        for (auto& kv : popup_cache_) if (kv.second) DestroyIcon(kv.second);
        popup_cache_.clear();
        popup_order_.clear();
    }
    void clear_all() {
        std::lock_guard<std::mutex> lk(mtx_);
        for (auto& kv : main_cache_) if (kv.second) DestroyIcon(kv.second);
        for (auto& kv : popup_cache_) if (kv.second) DestroyIcon(kv.second);
        main_cache_.clear(); main_order_.clear();
        popup_cache_.clear(); popup_order_.clear();
    }

private:
    ULONG_PTR gdiplus_token_;
    std::mutex mtx_;
    std::unordered_map<std::wstring, HICON> main_cache_, popup_cache_;
    std::list<std::wstring> main_order_, popup_order_;
    static const int main_limit_ = 64;
    static const int popup_limit_ = 64;

    // 用 DrawIconEx 缩放到 32bpp DIB，再经 GDI+ 生成 HICON；
    // 避开 GDI+ 从 HICON 直接构造位图的坑，并保持透明通道。
    static HICON downscale(HICON src, int px) {
        if (!src) return nullptr;
        HDC screen = GetDC(nullptr);
        if (!screen) return nullptr;
        BITMAPINFO bi;
        ZeroMemory(&bi, sizeof(bi));
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = px;
        // top-down DIB：bits 的第一行是图像顶行，与 GDI+ 正 stride 一致；
        // 用正高度会建成 bottom-up DIB，导致缩放到 96px 的图标上下颠倒。
        bi.bmiHeader.biHeight = -px;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP bm = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        HDC dc = bm ? CreateCompatibleDC(screen) : nullptr;
        ReleaseDC(nullptr, screen);
        if (!bm || !dc || !bits) {
            if (bm) DeleteObject(bm);
            if (dc) DeleteDC(dc);
            return nullptr;
        }
        HGDIOBJ old = SelectObject(dc, bm);
        BOOL ok = DrawIconEx(dc, 0, 0, src, px, px, 0, nullptr, DI_NORMAL);
        SelectObject(dc, old);
        DeleteDC(dc);
        if (!ok) { DeleteObject(bm); return nullptr; }
        Gdiplus::Bitmap bmp(px, px, px * 4, PixelFormat32bppARGB, (BYTE*)bits);
        HICON out = nullptr;
        if (bmp.GetHICON(&out) != Gdiplus::Ok || !out) { DeleteObject(bm); return nullptr; }
        DeleteObject(bm);
        return out;
    }

    static IImageList* image_list(int which) {
        IImageList* il = nullptr;
        if (SUCCEEDED(SHGetImageList(which, IID_IImageList_SP, (void**)&il)) && il) return il;
        return nullptr;
    }

    static HICON from_index(int idx, int which) {
        if (idx < 0) return nullptr;
        HICON h = nullptr;
        IImageList* il = image_list(which);
        if (il) {
            il->GetIcon(idx, ILD_TRANSPARENT, &h);
            il->Release();
        }
        return h;
    }

    HICON load(const std::wstring& path, bool popup) {
        HICON h = nullptr;
        int which = popup ? SHIL_EXTRALARGE_SP : SHIL_JUMBO_SP;
        bool is_virtual = (path.size() > 3 && path.substr(0, 3) == L"::{") ||
                          (path.size() > 6 && _wcsnicmp(path.c_str(), L"shell:", 6) == 0);
        if (is_virtual) {
            PIDLIST_ABSOLUTE pidl = nullptr;
            DWORD attr = 0;
            if (SUCCEEDED(SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, &attr)) && pidl) {
                SHFILEINFOW sfi;
                ZeroMemory(&sfi, sizeof(sfi));
                if (SHGetFileInfoW((LPCWSTR)pidl, 0, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX | SHGFI_PIDL))
                    h = from_index(sfi.iIcon, which);
                if (!h) {
                    SHFILEINFOW sfi2;
                    ZeroMemory(&sfi2, sizeof(sfi2));
                    if (SHGetFileInfoW((LPCWSTR)pidl, 0, &sfi2, sizeof(sfi2),
                                       SHGFI_ICON | SHGFI_PIDL | SHGFI_LARGEICON))
                        h = sfi2.hIcon;
                }
                CoTaskMemFree(pidl);
            }
        } else if (file_exists(path.c_str())) {
            SHFILEINFOW sfi;
            ZeroMemory(&sfi, sizeof(sfi));
            if (SHGetFileInfoW(path.c_str(), 0, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX))
                h = from_index(sfi.iIcon, which);
        }
        if (!h && !is_virtual) {
            SHFILEINFOW sfi2;
            ZeroMemory(&sfi2, sizeof(sfi2));
            if (SHGetFileInfoW(path.c_str(), 0, &sfi2, sizeof(sfi2), SHGFI_ICON | SHGFI_LARGEICON))
                h = sfi2.hIcon;
        }
        return h;
    }
};

} // namespace sp
