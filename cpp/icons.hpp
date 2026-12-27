#pragma once
#include "store.hpp"
#include "geom.hpp"
#include <windows.h>
#include <gdiplus.h>
#include <shlobj.h>
#include <commoncontrols.h>
#include <unordered_map>
#include <list>
#include <mutex>
#include <algorithm>
#include <vector>
#include <cstring>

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

    // 图标边缘轻度柔化：DrawIconEx 写入 32bpp DIB 的是预乘 BGRA（已实测），
    // 直接对四通道做 3x3 高斯 [1,2,1]^2/16，连做 passes 遍，把 1px 硬过渡
    // 拉宽到约 2px，不追求锐度，专门消除深色半透明面板上图标边缘的硬锯齿。
    static void soften_bgra(void* bits, int w, int h, int passes = 2) {
        if (!bits || w < 3 || h < 3 || passes < 1) return;
        const size_t n = (size_t)w * h * 4;
        std::vector<unsigned char> a(n), b(n);
        std::memcpy(a.data(), bits, n);
        for (int p = 0; p < passes; ++p) {
            const unsigned char* in = a.data();
            unsigned char* out = b.data();
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    int s0 = 0, s1 = 0, s2 = 0, s3 = 0, sw = 0;
                    for (int dy = -1; dy <= 1; ++dy) {
                        int yy = y + dy;
                        if (yy < 0 || yy >= h) continue;
                        int ky = (dy == 0) ? 2 : 1;
                        for (int dx = -1; dx <= 1; ++dx) {
                            int xx = x + dx;
                            if (xx < 0 || xx >= w) continue;
                            int k = ky * ((dx == 0) ? 2 : 1);
                            const unsigned char* q = in + ((size_t)yy * w + xx) * 4;
                            s0 += k * q[0]; s1 += k * q[1];
                            s2 += k * q[2]; s3 += k * q[3];
                            sw += k;
                        }
                    }
                    unsigned char* d = out + ((size_t)y * w + x) * 4;
                    d[0] = (unsigned char)((s0 + sw / 2) / sw);
                    d[1] = (unsigned char)((s1 + sw / 2) / sw);
                    d[2] = (unsigned char)((s2 + sw / 2) / sw);
                    d[3] = (unsigned char)((s3 + sw / 2) / sw);
                }
            }
            a.swap(b);
        }
        std::memcpy(bits, a.data(), n);
    }

    // DrawIconEx 到 32bpp DIB 输出的是预乘 BGRA；GDI+ 的 ARGB 位图与 GetHICON
    // 需要非预乘像素，柔化后反预乘一次，避免半透明边缘被当成暗色描边。
    static void unpremultiply_bgra(void* bits, int w, int h) {
        if (!bits || w <= 0 || h <= 0) return;
        unsigned char* p = (unsigned char*)bits;
        const int total = w * h;
        for (int i = 0; i < total; ++i, p += 4) {
            int a = p[3];
            if (a <= 0 || a == 255) continue;
            for (int c = 0; c < 3; ++c) {
                int v = (p[c] * 255 + a / 2) / a;
                p[c] = (unsigned char)(v > 255 ? 255 : v);
            }
        }
    }

    // 非阻塞查询：绘制线程只读缓存，绝不在 WM_PAINT 里同步调用 Shell 图标加载，
    // 防止坏/慢的 Shell 图标扩展把弹层卡成白块。
    HICON cached(const std::wstring& path, bool popup = false) {
        if (path.empty()) return nullptr;
        std::unique_lock<std::mutex> lk(mtx_, std::try_to_lock);
        if (!lk.owns_lock()) return nullptr;
        auto& cache = popup ? popup_cache_ : main_cache_;
        auto it = cache.find(path);
        return it != cache.end() ? it->second : nullptr;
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
        // 主面板只画约 59px，缓存 256px Jumbo 太浪费；高质量降到 96px 再缓存，
        // 配合 HALFTONE 去锯齿即可，不追求过高源分辨率，失败时保留原图标。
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
        int old_stretch = begin_halftone(dc);
        BOOL ok = DrawIconEx(dc, 0, 0, src, px, px, 0, nullptr, DI_NORMAL);
        end_halftone(dc, old_stretch);
        SelectObject(dc, old);
        DeleteDC(dc);
        if (!ok) { DeleteObject(bm); return nullptr; }
        // 柔化图标边缘：预乘域做高斯避免透明边缘发黑，再反预乘交给 GDI+ 生成 HICON
        soften_bgra(bits, px, px, 2);
        unpremultiply_bgra(bits, px, px);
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
