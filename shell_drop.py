# -*- coding: utf-8 -*-
"""Shell 虚拟项拖放接收（此电脑 / 回收站 / 控制面板 等 PIDL 项目）。

背景：
- 普通文件/文件夹可直接用 WM_DROPFILES 拿路径；
- 资源管理器里的「此电脑」等系统文件属于 Shell 虚拟项（只有 PIDL），
  必须注册 COM IDropTarget，从 IDataObject 读 CFSTR_SHELLIDLIST(IDA) 才能拿到。

关键设计（为什么不用 ctypes 回调实现 IDropTarget）：
- Python 3.13 下，ctypes 回调（WINFUNCTYPE）作为 COM 接口方法被 OLE 在
  DispatchMessage 过程中同步重入时，会触发无法捕获的
    Fatal Python error: _PyThreadState_Attach: non-NULL old thread state
  整个进程崩溃。
- 这里用一小段运行时生成的 x64 原生桩代码实现 IDropTarget 的全部 7 个方法。
  桩代码不进入 Python；Drop 时在调用现场（跨进程 OLE 的代理只在此刻可用）
  用 IDataObject::GetData 取出 CFSTR_SHELLIDLIST / CF_HDROP 的 HGLOBAL，
  复制到本进程后 PostMessageW(hwnd, WM_SHELL_DROP, kind, block)。
  窗口线程收到消息后只用普通 Win32 调用解析 HGLOBAL，不碰任何 COM 代理、
  不注册任何 Python 回调，因此不会触发上述崩溃。

对外 API：
    WM_SHELL_DROP                   自定义窗口消息（wParam=1 shell / 2 hdrop，
                                    lParam=GlobalAlloc 块，内含 STGMEDIUM）
    register(hwnd, msg)             注册（自动 OleInitialize）
    unregister(hwnd)
    consume(wparam, lparam)         窗口过程收到 WM_SHELL_DROP 时调用，返回
                                    {"shell":[{name,value,shellParsing,...}], "files":[path]}
                                    并在内部释放 STGMEDIUM 与消息块
"""
import ctypes
import os
import struct
import uuid
from ctypes import wintypes

u = ctypes.windll.user32
ole32 = ctypes.windll.ole32
shell32 = ctypes.windll.shell32
kernel32 = ctypes.windll.kernel32

# ---------- 常量 ----------
WM_SHELL_DROP_DEFAULT = 0x8000 + 30   # WM_APP + 30
CF_HDROP = 15
TYMED_HGLOBAL = 1
DVASPECT_CONTENT = 1
DROPEFFECT_COPY = 1
S_OK = 0
E_NOINTERFACE = 0x80004002
E_POINTER = 0x80004003

SIGDN_NORMALDISPLAY = 0
SIGDN_DESKTOPABSOLUTEPARSING = 0x80028000

MEM_COMMIT = 0x1000
MEM_RESERVE = 0x2000
PAGE_READWRITE = 0x04
PAGE_EXECUTE_READ = 0x20
GMEM_ZEROINIT = 0x0040

KIND_SHELLIDLIST = 1
KIND_HDROP = 2

# ---------- 结构 / 函数签名 ----------
class GUID(ctypes.Structure):
    _fields_ = [("Data1", ctypes.c_ulong), ("Data2", ctypes.c_ushort),
                ("Data3", ctypes.c_ushort), ("Data4", ctypes.c_ubyte * 8)]


class FORMATETC(ctypes.Structure):
    _fields_ = [("cfFormat", ctypes.c_ushort), ("ptd", ctypes.c_void_p),
                ("dwAspect", ctypes.c_int), ("lindex", ctypes.c_int),
                ("tymed", ctypes.c_int)]


class STGMEDIUM(ctypes.Structure):
    _fields_ = [("tymed", ctypes.c_int), ("hGlobal", ctypes.c_void_p),
                ("pUnkForRelease", ctypes.c_void_p)]


class POINTL(ctypes.Structure):
    _fields_ = [("x", ctypes.c_long), ("y", ctypes.c_long)]


kernel32.VirtualAlloc.argtypes = [ctypes.c_void_p, ctypes.c_size_t,
                                  wintypes.DWORD, wintypes.DWORD]
kernel32.VirtualAlloc.restype = ctypes.c_void_p
kernel32.VirtualFree.argtypes = [ctypes.c_void_p, ctypes.c_size_t, wintypes.DWORD]
kernel32.VirtualProtect.argtypes = [ctypes.c_void_p, ctypes.c_size_t,
                                    wintypes.DWORD, ctypes.POINTER(wintypes.DWORD)]
kernel32.VirtualProtect.restype = wintypes.BOOL
kernel32.FlushInstructionCache.argtypes = [wintypes.HANDLE, ctypes.c_void_p, ctypes.c_size_t]
kernel32.FlushInstructionCache.restype = wintypes.BOOL
kernel32.GetCurrentProcess.restype = wintypes.HANDLE
kernel32.GlobalAlloc.argtypes = [wintypes.UINT, ctypes.c_size_t]
kernel32.GlobalAlloc.restype = ctypes.c_void_p
kernel32.GlobalLock.argtypes = [ctypes.c_void_p]
kernel32.GlobalLock.restype = ctypes.c_void_p
kernel32.GlobalUnlock.argtypes = [ctypes.c_void_p]
kernel32.GlobalUnlock.restype = wintypes.BOOL
kernel32.GlobalFree.argtypes = [ctypes.c_void_p]
kernel32.GlobalFree.restype = ctypes.c_void_p

ole32.OleInitialize.argtypes = [ctypes.c_void_p]
ole32.OleInitialize.restype = ctypes.c_long
ole32.RegisterDragDrop.argtypes = [wintypes.HWND, ctypes.c_void_p]
ole32.RegisterDragDrop.restype = ctypes.c_long
ole32.RevokeDragDrop.argtypes = [wintypes.HWND]
ole32.RevokeDragDrop.restype = ctypes.c_long
ole32.ReleaseStgMedium.argtypes = [ctypes.POINTER(STGMEDIUM)]
ole32.ReleaseStgMedium.restype = None
ole32.CoTaskMemFree.argtypes = [ctypes.c_void_p]
ole32.CoTaskMemFree.restype = None

u.RegisterClipboardFormatW.argtypes = [wintypes.LPCWSTR]
u.RegisterClipboardFormatW.restype = wintypes.UINT

shell32.SHGetNameFromIDList.argtypes = [ctypes.c_void_p, ctypes.c_int,
                                        ctypes.POINTER(ctypes.c_void_p)]
shell32.SHGetNameFromIDList.restype = ctypes.c_long
shell32.SHGetPathFromIDListW.argtypes = [ctypes.c_void_p, wintypes.LPWSTR]
shell32.SHGetPathFromIDListW.restype = wintypes.BOOL

CF_SHELLIDLIST = u.RegisterClipboardFormatW("Shell IDList Array")   # 系统注册名：Shell IDList Array（IDList 连写，0xC097）

_log = lambda m: None


def set_logger(fn):
    global _log
    if fn:
        _log = fn


# ============================================================
# 极简 x64 机器码生成
# ============================================================
class _Asm:
    """够用即可的 x64 汇编器：仅支持本文件用到的指令与 rel32 跳转。"""
    def __init__(self):
        self.code = bytearray()
        self.labels = {}
        self.fix = []

    def label(self, name):
        self.labels[name] = len(self.code)

    def raw(self, hx):
        self.code += bytes.fromhex(hx)

    def imm64(self, prefix_hex, value):
        self.code += bytes.fromhex(prefix_hex) + struct.pack("<Q", value & 0xFFFFFFFFFFFFFFFF)

    def jcc(self, opcode_hex, label):
        self.code += bytes.fromhex(opcode_hex) + b"\x00\x00\x00\x00"
        self.fix.append((len(self.code) - 4, label))

    def jmp(self, label):
        self.code += b"\xE9\x00\x00\x00\x00"
        self.fix.append((len(self.code) - 4, label))

    def finalize(self):
        for pos, label in self.fix:
            target = self.labels[label]
            rel = target - (pos + 4)
            struct.pack_into("<i", self.code, pos, rel)
        return bytes(self.code)


def _guid_qwords(guid_str):
    """GUID 字符串 → 内存表示的前后两个 8 字节（小端 QWORD）。"""
    b = uuid.UUID(guid_str.strip("{}")).bytes_le
    return struct.unpack("<QQ", b)


# ============================================================
# 原生 IDropTarget 桩
# ============================================================
_IID_IDROPTARGET = _guid_qwords("00000122-0000-0000-C000-000000000046")
_IID_IUNKNOWN = _guid_qwords("00000000-0000-0000-C000-000000000046")

# 对象内存布局（64 字节，Python 持有生命周期）
OBJ_VTBL = 0       # void*  -> 原生 vtable
OBJ_REF = 8        # LONG   refcount
OBJ_HWND = 16      # HWND   （8 字节）
OBJ_MSG = 24       # UINT   自定义窗口消息
OBJ_CF_SHELL = 32  # UINT   CFSTR_SHELLIDLIST 的格式号
OBJ_SIZE = 64

_CODE = None       # (base, vtbl_addr, func_addrs) 常驻可执行内存


def _build_code(post_msg_addr, gmem_alloc_addr):
    """生成 QI / AddRef / Release / DragEnter / DragOver / DragLeave / Drop。

    IDropTarget vtable 顺序：0 QI, 1 AddRef, 2 Release, 3 DragEnter,
    4 DragOver, 5 DragLeave, 6 Drop。
    """
    # ---- QueryInterface(this=rcx, riid=rdx, ppv=r8) ----
    a = _Asm()
    a.raw("4D85C0")                       # test r8, r8
    a.jcc("0F84", "ret_ptr")              # jz ret_ptr
    a.raw("488B02")                       # mov rax, [rdx]
    a.imm64("49B9", _IID_IDROPTARGET[0])  # mov r9, K1
    a.raw("4C39C8")                       # cmp rax, r9
    a.jcc("0F85", "try_unk")
    a.raw("488B4208")                     # mov rax, [rdx+8]
    a.imm64("49B9", _IID_IDROPTARGET[1])  # mov r9, K2
    a.raw("4C39C8")
    a.jcc("0F85", "try_unk")
    a.jmp("match")
    a.label("try_unk")
    a.raw("488B02")
    a.imm64("49B9", _IID_IUNKNOWN[0])
    a.raw("4C39C8")
    a.jcc("0F85", "not_found")
    a.raw("488B4208")
    a.imm64("49B9", _IID_IUNKNOWN[1])
    a.raw("4C39C8")
    a.jcc("0F85", "not_found")
    a.label("match")
    a.raw("498908")                       # mov [r8], rcx
    a.raw("83410801")                     # add dword [rcx+8], 1
    a.raw("31C0")                         # xor eax, eax
    a.raw("C3")
    a.label("not_found")
    a.raw("49C70000000000")               # mov qword [r8], 0
    a.raw("B802400080")                   # mov eax, E_NOINTERFACE
    a.raw("C3")
    a.label("ret_ptr")
    a.raw("B803400080")                   # mov eax, E_POINTER
    a.raw("C3")
    qi = a.finalize()

    # ---- AddRef(this=rcx) ----
    addref = bytes.fromhex(
        "8B4108"          # mov eax, [rcx+8]
        "83C001"          # add eax, 1
        "894108"          # mov [rcx+8], eax
        "C3"
    )

    # ---- Release(this=rcx) ----
    release = bytes.fromhex(
        "8B4108"          # mov eax, [rcx+8]
        "83E801"          # sub eax, 1
        "894108"          # mov [rcx+8], eax
        "C3"
    )

    def emit_pick_effect(a, tag):
        """r10 = DWORD* pdwEffect。必须从源允许的集合里挑一个回报：
        优先 COPY(1)，其次 LINK(4)，再次 MOVE(2)，都不允许则 NONE(0)。
        桌面虚拟项（此电脑等）源只允许 LINK|MOVE(0x6)，硬报 COPY 会被 OLE
        直接判为无效并触发 DragLeave，永远到不了 Drop。"""
        a.raw("418B02")                   # mov eax, [r10]
        a.raw("89C2")                     # mov edx, eax
        a.raw("83E201")                   # and edx, 1   COPY?
        a.jcc("0F85", tag + "_copy")
        a.raw("89C2")                     # mov edx, eax
        a.raw("83E204")                   # and edx, 4   LINK?
        a.jcc("0F85", tag + "_link")
        a.raw("89C2")                     # mov edx, eax
        a.raw("83E202")                   # and edx, 2   MOVE?
        a.jcc("0F85", tag + "_move")
        a.raw("31D2")                     # xor edx, edx  NONE
        a.jmp(tag + "_set")
        a.label(tag + "_copy")
        a.raw("BA01000000")               # mov edx, DROPEFFECT_COPY
        a.jmp(tag + "_set")
        a.label(tag + "_link")
        a.raw("BA04000000")               # mov edx, DROPEFFECT_LINK
        a.jmp(tag + "_set")
        a.label(tag + "_move")
        a.raw("BA02000000")               # mov edx, DROPEFFECT_MOVE
        a.label(tag + "_set")
        a.raw("418912")                   # mov [r10], edx

    # ---- DragEnter(this, pDataObj, grf, pt, pdwEffect=[rsp+0x28]) ----
    a = _Asm()
    a.raw("4C8B542428")   # mov r10, [rsp+0x28]
    a.raw("4D85D2")       # test r10, r10
    a.jcc("0F84", "skip")
    emit_pick_effect(a, "de")
    a.label("skip")
    a.raw("31C0")
    a.raw("C3")
    dragenter = a.finalize()

    # ---- DragOver(this, grf, pt, pdwEffect=r9) ----
    a = _Asm()
    a.raw("4D89CA")       # mov r10, r9
    a.raw("4D85D2")       # test r10, r10
    a.jcc("0F84", "skip")
    emit_pick_effect(a, "do")
    a.label("skip")
    a.raw("31C0")
    a.raw("C3")
    dragover = a.finalize()

    # ---- DragLeave(this) ----
    dragleave = bytes.fromhex("31C0C3")

    # ---- Drop(this=rcx, pDataObj=rdx, grf=r8, pt=r9, pdwEffect=[rsp+0x28]) ----
    # 栈帧（sub rsp,0x60 之后）：
    #   [rsp+0x00..0x1F] 影子空间
    #   [rsp+0x20..0x3F] FORMATETC
    #   [rsp+0x40..0x57] STGMEDIUM
    # 寄存器：rsi=this, rbx=pDataObj, rdi=kind(1 shell / 2 hdrop)
    a = _Asm()
    a.raw("4C8B542428")   # mov r10, [rsp+0x28]  pdwEffect
    a.raw("4885D2")       # test rdx, rdx
    a.jcc("0F84", "ret0")
    a.raw("53")           # push rbx
    a.raw("56")           # push rsi
    a.raw("57")           # push rdi
    a.raw("4883EC60")     # sub rsp, 0x60
    a.raw("4889CE")       # mov rsi, rcx
    a.raw("4889D3")       # mov rbx, rdx
    a.raw("4D85D2")       # test r10, r10
    a.jcc("0F84", "noeff")
    emit_pick_effect(a, "dr")
    a.label("noeff")

    def zero_fmt_stg(a):
        a.raw("31C0")                    # xor eax, eax
        for off in ("20", "28", "30", "38"):
            a.raw("48894424" + off)      # mov [rsp+off], rax  (zero FORMATETC)
        for off in ("40", "48", "50"):
            a.raw("48894424" + off)      # mov [rsp+off], rax  (zero STGMEDIUM)

    def set_fmt_rest(a):
        # dwAspect=DVASPECT_CONTENT(1) @0x30, lindex=-1 @0x34, tymed=TYMED_HGLOBAL(1) @0x38
        a.raw("C744243001000000")
        a.raw("C7442434FFFFFFFF")
        a.raw("C744243801000000")

    def call_get_data(a, fail_label):
        a.raw("488B03")                  # mov rax, [rbx]         vtable
        a.raw("488B4018")                # mov rax, [rax+0x18]    vtable[3] GetData
        a.raw("4889D9")                  # mov rcx, rbx
        a.raw("488D542420")              # lea rdx, [rsp+0x20]    &FORMATETC
        a.raw("4C8D442440")              # lea r8,  [rsp+0x40]    &STGMEDIUM
        a.raw("FFD0")                    # call rax
        a.raw("85C0")                    # test eax, eax
        a.jcc("0F85", fail_label)        # jnz fail
        a.raw("48837C244800")            # cmp qword [rsp+0x48], 0  (stg.hGlobal)
        a.jcc("0F84", fail_label)        # je fail

    # --- 1) CF_HDROP（真实文件/文件夹：直接给完整路径，最可靠）---
    # 必须优先：资源管理器子文件夹里拖出的项，其 CFSTR_SHELLIDLIST 的
    # 父 PIDL 链较长，Python 侧解析取名字会失败（parsed 0），但同一份
    # 数据里的 CF_HDROP 带着正确文件系统路径。若仍按旧顺序先取 CIDA，
    # 就会解析出 0 项并把整次拖放丢掉——表现为「桌面能拖、文件夹不能拖」。
    zero_fmt_stg(a)
    a.raw("C74424200F000000")            # mov dword [rsp+0x20], 15
    set_fmt_rest(a)
    call_get_data(a, "try_shellidlist")
    a.raw("BF02000000")                  # mov edi, 2  (kind=2 hdrop)
    a.jmp("deliver")

    # --- 2) CFSTR_SHELLIDLIST（此电脑/回收站等虚拟项：只有 PIDL，无文件路径）---
    a.label("try_shellidlist")
    zero_fmt_stg(a)
    a.raw("8B4620")                      # mov eax, [rsi+0x20]   cf = CF_SHELLIDLIST
    a.raw("89442420")                    # mov [rsp+0x20], eax
    set_fmt_rest(a)
    call_get_data(a, "ret_cleanup")
    a.raw("BF01000000")                  # mov edi, 1  (kind=1 shell)

    # --- 3) 复制 STGMEDIUM 到本进程块并投递窗口消息 ---
    a.label("deliver")
    a.raw("B940000000")                  # mov ecx, GMEM_ZEROINIT
    a.raw("BA20000000")                  # mov edx, 32
    a.imm64("48B8", gmem_alloc_addr)     # mov rax, GlobalAlloc
    a.raw("FFD0")                        # call rax
    a.raw("4885C0")                      # test rax, rax
    a.jcc("0F84", "ret_cleanup")
    a.raw("488B542440")                  # mov rdx, [rsp+0x40]
    a.raw("488910")                      # mov [rax], rdx
    a.raw("488B542448")                  # mov rdx, [rsp+0x48]
    a.raw("48895008")                    # mov [rax+8], rdx
    a.raw("488B542450")                  # mov rdx, [rsp+0x50]
    a.raw("48895010")                    # mov [rax+0x10], rdx
    a.raw("48C7401800000000")            # mov qword [rax+0x18], 0
    a.raw("4989C1")                      # mov r9, rax            lParam = block
    a.raw("488B4E10")                    # mov rcx, [rsi+0x10]    hwnd
    a.raw("8B5618")                      # mov edx, [rsi+0x18]    msg
    a.raw("4189F8")                      # mov r8d, edi           wParam = kind
    a.imm64("48B8", post_msg_addr)       # mov rax, PostMessageW
    a.raw("FFD0")                        # call rax

    a.label("ret_cleanup")
    a.raw("4883C460")                    # add rsp, 0x60
    a.raw("5F")                          # pop rdi
    a.raw("5E")                          # pop rsi
    a.raw("5B")                          # pop rbx
    a.label("ret0")
    a.raw("31C0")                        # xor eax, eax
    a.raw("C3")                          # ret
    drop = a.finalize()

    # IDropTarget vtable 顺序：DragLeave 在 Drop 之前
    funcs = [qi, addref, release, dragenter, dragover, dragleave, drop]
    blob = bytearray()
    offsets = []
    for f in funcs:
        while len(blob) % 8:
            blob.append(0xCC)
        offsets.append(len(blob))
        blob += f
    while len(blob) % 8:
        blob.append(0x00)
    vtbl_off = len(blob)
    for off in offsets:
        blob += struct.pack("<Q", off)
    return bytes(blob), vtbl_off, offsets


def _ensure_code():
    """生成并常驻可执行代码页。返回 (base, vtbl_addr, func_addrs)。"""
    global _CODE
    if _CODE is not None:
        return _CODE
    post_addr = ctypes.cast(u.PostMessageW, ctypes.c_void_p).value
    gmem_addr = ctypes.cast(kernel32.GlobalAlloc, ctypes.c_void_p).value
    blob, vtbl_off, offsets = _build_code(post_addr, gmem_addr)
    size = 4096
    base = kernel32.VirtualAlloc(None, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE)
    if not base:
        raise OSError("VirtualAlloc failed")
    buf = bytearray(blob)
    for i, off in enumerate(offsets):
        struct.pack_into("<Q", buf, vtbl_off + 8 * i, base + off)
    ctypes.memmove(base, bytes(buf), len(buf))
    old = wintypes.DWORD()
    if not kernel32.VirtualProtect(base, size, PAGE_EXECUTE_READ, ctypes.byref(old)):
        raise OSError("VirtualProtect failed")
    kernel32.FlushInstructionCache(kernel32.GetCurrentProcess(), base, len(buf))
    vtbl_addr = base + vtbl_off
    addrs = [base + off for off in offsets]
    _CODE = (base, vtbl_addr, addrs)
    return _CODE


_TARGETS = {}   # hwnd -> {"obj": buffer, "obj_addr": int, "msg": int}


def register(hwnd, msg=WM_SHELL_DROP_DEFAULT, cache_dir=""):
    """在 hwnd 上注册原生 IDropTarget。成功返回 True。"""
    hwnd = int(hwnd)
    msg = int(msg)
    if hwnd in _TARGETS:
        return True
    try:
        ole32.OleInitialize(None)
    except Exception:
        pass
    try:
        _base, vtbl_addr, _addrs = _ensure_code()
        buf = ctypes.create_string_buffer(OBJ_SIZE)
        struct.pack_into("<Q", buf, OBJ_VTBL, vtbl_addr)
        struct.pack_into("<i", buf, OBJ_REF, 1)
        struct.pack_into("<Q", buf, OBJ_HWND, hwnd)
        struct.pack_into("<I", buf, OBJ_MSG, msg)
        struct.pack_into("<I", buf, OBJ_CF_SHELL, CF_SHELLIDLIST & 0xFFFF)
        obj_addr = ctypes.addressof(buf)
        hr = ole32.RegisterDragDrop(hwnd, ctypes.c_void_p(obj_addr))
        if hr != 0:
            _log("shell_drop RegisterDragDrop hr=0x%08x" % (hr & 0xFFFFFFFF))
            return False
        _TARGETS[hwnd] = {"obj": buf, "obj_addr": obj_addr, "msg": msg}
        return True
    except Exception as e:
        _log("shell_drop register failed: %r" % (e,))
        return False


def unregister(hwnd):
    hwnd = int(hwnd)
    if hwnd in _TARGETS:
        try:
            ole32.RevokeDragDrop(hwnd)
        except Exception:
            pass
        _TARGETS.pop(hwnd, None)


# ============================================================
# HGLOBAL 数据解析（窗口线程普通调用，无 COM 代理 / 无回调）
# ============================================================
def _pidl_items(cida_ptr):
    """从 CIDA 拆出每个绝对 PIDL（parent + child 拼接）。返回 bytes 列表。"""
    base = int(cida_ptr)
    n = ctypes.c_uint32.from_address(base).value
    if n <= 0 or n > 256:
        return []
    parent_off = ctypes.c_uint32.from_address(base + 4).value
    parent = base + parent_off
    plen = 0
    while plen < 32768:
        cb = ctypes.c_ushort.from_address(parent + plen).value
        if cb == 0:
            break
        if cb & 1 or cb > 0x4000:
            return []
        plen += cb
    out = []
    for i in range(1, n + 1):
        child_off = ctypes.c_uint32.from_address(base + 4 + 4 * i).value
        child = base + child_off
        clen = 0
        while clen < 32768:
            cb = ctypes.c_ushort.from_address(child + clen).value
            if cb == 0:
                break
            if cb & 1 or cb > 0x4000:
                return out
            clen += cb
        # 绝对 PIDL = parent(不含终止符) + child(含终止符)
        pb = ctypes.string_at(parent, plen)
        cb_bytes = ctypes.string_at(child, clen + 2)
        out.append(pb + cb_bytes)
    return out


def _pidl_name(pidl_bytes, sigdn):
    buf = ctypes.create_string_buffer(pidl_bytes, len(pidl_bytes))
    pb = ctypes.cast(buf, ctypes.c_void_p)
    ptr = ctypes.c_void_p()
    hr = shell32.SHGetNameFromIDList(pb, sigdn, ctypes.byref(ptr))
    if hr == 0 and ptr.value:
        try:
            return ctypes.wstring_at(ptr.value) or ""
        finally:
            ole32.CoTaskMemFree(ptr)
    if sigdn == SIGDN_DESKTOPABSOLUTEPARSING:
        out = ctypes.create_unicode_buffer(1024)
        if shell32.SHGetPathFromIDListW(pb, out):
            return out.value
    return ""


def _parse_shell_hglobal(hglobal):
    """读取 HGLOBAL 中的 CIDA，返回虚拟项条目列表。"""
    pidls = []
    ptr = kernel32.GlobalLock(hglobal)
    if not ptr:
        _log("shell_drop GlobalLock(CIDA) failed")
        return []
    try:
        pidls = _pidl_items(ptr)
    finally:
        kernel32.GlobalUnlock(hglobal)
    items = []
    for pb in pidls:
        try:
            name = _pidl_name(pb, SIGDN_NORMALDISPLAY)
            parsing = _pidl_name(pb, SIGDN_DESKTOPABSOLUTEPARSING)
            if not name and not parsing:
                continue
            items.append({
                "name": name or parsing,
                "kind": "shell",
                "value": parsing,
                "icon": "ph:folder",
                "iconPath": parsing,   # 供启动器用 SHParseDisplayName 取真实图标
                "shellParsing": parsing,
            })
        except Exception as e:
            _log("shell_drop parse pidl failed: %r" % (e,))
    _log("shell_drop parsed %d shell item(s)" % len(items))
    return items


def _parse_dropfiles_hglobal(hglobal):
    """读取 HGLOBAL 中的 DROPFILES，返回文件路径列表。"""
    paths = []
    ptr = kernel32.GlobalLock(hglobal)
    if not ptr:
        _log("shell_drop GlobalLock(DROPFILES) failed")
        return []
    try:
        p = int(ptr)
        off = ctypes.c_uint32.from_address(p).value
        wide = ctypes.c_uint32.from_address(p + 16).value
        pos = p + off
        for _ in range(4096):
            if wide:
                s = ctypes.wstring_at(pos)
                step = (len(s) + 1) * 2
            else:
                raw = ctypes.string_at(pos)
                s = raw.decode("mbcs", "replace")
                step = len(raw) + 1
            if not s:
                break
            paths.append(s)
            pos += step
    finally:
        kernel32.GlobalUnlock(hglobal)
    return paths


def consume(wparam, lparam):
    """处理 WM_SHELL_DROP 的消息块。

    wParam: KIND_SHELLIDLIST(1) / KIND_HDROP(2)
    lparam: 原生 Drop 用 GlobalAlloc 分配的 32 字节块，前三字段是 STGMEDIUM
    返回 {"shell": [dict...], "files": [path...]}，内部释放 STGMEDIUM 和块。
    """
    res = {"shell": [], "files": []}
    block = int(lparam or 0)
    kind = int(wparam or 0)
    if not block:
        return res
    med = STGMEDIUM.from_address(block)
    try:
        if kind == KIND_SHELLIDLIST and med.hGlobal:
            for it in _parse_shell_hglobal(med.hGlobal):
                v = str(it.get("value") or "")
                low = v.lower()
                # 真实文件/文件夹（解析名是已存在的文件系统路径）走普通文件拖入逻辑；
                # 只有「此电脑/回收站」这类虚拟项（::{GUID} / shell:）才当 shell 项。
                if v and not v.startswith("::{") and not low.startswith("shell:") and os.path.exists(v):
                    res["files"].append(v)
                else:
                    res["shell"].append(it)
        elif kind == KIND_HDROP and med.hGlobal:
            res["files"] = _parse_dropfiles_hglobal(med.hGlobal)
        _log("shell_drop consume kind=%d -> files=%d shell=%d" %
             (kind, len(res["files"]), len(res["shell"])))
    except Exception as e:
        _log("shell_drop consume failed: %r" % (e,))
    finally:
        try:
            ole32.ReleaseStgMedium(ctypes.cast(block, ctypes.POINTER(STGMEDIUM)))
        except Exception:
            pass
        try:
            kernel32.GlobalFree(block)
        except Exception:
            pass
    return res
