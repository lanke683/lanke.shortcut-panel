# -*- coding: utf-8 -*-
"""捷径面板 — Win顺 常驻插件。

两层界面：
  1) 启动器：纯 Win32 自绘无边框窗口（launcher_win.py），图标磁贴网格、单击即开、
     自由拖动缩放、拖到屏幕边缘贴边隐藏、鼠标靠近滑出。整块是客户区、拖动自己处理，
     因此 Windows Aero Snap 永不触发，也不碰系统分屏设置。
  2) 管理窗（MANAGE_ID）：右键菜单/齿轮进入，hostUi 渲染，放增删改和分类管理。

启动器在独立线程跑消息循环；主线程留给 winshun.serve()。窗口线程调 plugin.tool()
由 SDK 支持。数据：dataDir/shortcuts.json。

拖放：普通文件/文件夹走 WM_DROPFILES；此电脑/回收站等 Shell 虚拟项走
shell_drop.py 的原生 IDropTarget 桩（按源允许的效果回报 COPY/LINK/MOVE，
用系统注册名 "Shell IDList Array" 取 CIDA）。
"""
import base64
import json
import os
import re
import shutil
import threading
import uuid
from urllib.parse import quote
import winshun
import launcher_win
import icon_grid

MANAGE_ID = "manage"         # 管理窗口（hostUi）
FORM_ID = "form"             # 新建/编辑表单窗口
SETTINGS_ID = "settings"     # 插件设置窗口（hostUi）
HELP_ID = "script_help"      # 执行脚本自带帮助窗口
PLUGIN_DIR = os.path.dirname(os.path.abspath(__file__))
DATA_FILE = "shortcuts.json"
WINDOW_FILE = "window.json"   # 窗口位置记忆（与分类数据分离，单独保存）
STYLE_FILE = "style.json"     # 图标/文字样式记忆：防止宿主重启后回退默认值

KINDS = ("app", "folder", "url", "action", "shell", "search")
KIND_LABEL = {"app": "程序/文件", "folder": "文件夹", "url": "网址",
              "action": "运行程序", "shell": "系统文件",
              "search": "搜索框", "script": "执行脚本", "hotkey": "快捷键"}
KIND_ICON = {"app": "ph:app-window", "folder": "ph:folder",
             "url": "ph:globe-hemisphere", "action": "ph:terminal",
             "shell": "ph:desktop", "search": "ph:search", "script": "ph:terminal",
             "hotkey": "ph:terminal"}

# 执行脚本：对齐「执行脚本（文件）」的类型与编码选项
SCRIPT_TYPES = [
    ("CMD_K", "CMD命令（完成后保留窗口）"),
    ("CMD_C", "CMD命令（完成后关闭窗口）"),
    ("CMD_H", "CMD命令（隐藏命令行窗口）"),
    ("BAT", "BAT批处理脚本(.bat)"),
    ("CMD_F", "CMD批处理脚本(.cmd)"),
    ("PS", "PowerShell脚本(.ps1)"),
    ("AHK", "AutoHotKey脚本(.ahk)"),
    ("CUSTOM", "自定义脚本类型"),
]
SCRIPT_ENCODINGS = [
    ("utf-8", "UTF8（有BOM）"),
    ("UTF8-NOBOM", "UTF8（无BOM）"),
    ("utf-16", "UTF-16 LE"),
    ("utf-16BE", "UTF-16 BE"),
    ("us-ascii", "ASCII"),
    ("utf-7", "UTF7"),
    ("utf-32", "UTF32"),
    ("default", "系统默认（gb2312）"),
]
_SCRIPT_CODECS = {
    "utf-8": "utf-8-sig", "UTF8-NOBOM": "utf-8", "utf-16": "utf-16",
    "utf-16BE": "utf-16-be", "us-ascii": "ascii", "utf-7": "utf-7",
    "utf-32": "utf-32", "default": "mbcs",
}
_SCRIPT_EXTS = {"BAT": ".bat", "CMD_F": ".cmd", "PS": ".ps1", "AHK": ".ahk"}


def log(msg):
    winshun.debug("[shortcut-panel] " + str(msg))


# ---------------- 数据层 ----------------

def data_path(plugin):
    return os.path.join(plugin.data_dir or winshun.data_dir(), DATA_FILE)


def script_dir(plugin):
    """脚本磁贴的临时脚本目录：放 data_dir，避免明文脚本残留在系统临时目录。"""
    p = os.path.join(plugin.data_dir or winshun.data_dir(), "scripts")
    os.makedirs(p, exist_ok=True)
    return p


def cleanup_old_scripts(plugin, max_age_sec=86400):
    """启动时清理超过一天的临时脚本，避免无限堆积。"""
    import time as _time
    d = script_dir(plugin)
    now = _time.time()
    for fn in os.listdir(d):
        if not fn.startswith("shortcut_script_"):
            continue
        p = os.path.join(d, fn)
        try:
            if now - os.path.getmtime(p) > max_age_sec:
                os.remove(p)
        except Exception:
            pass


def default_data():
    # 第一个分类即「初始面板」主界面，不再以「常用」归类；其余分类才是收藏夹（弹层查看）
    return {
        "current": "cat_default",
        "categories": [
            {"id": "cat_default", "name": "初始面板", "items": [
                {"id": "it_notepad", "name": "记事本", "kind": "app", "value": "notepad.exe", "icon": "ph:note"},
                {"id": "it_explorer", "name": "此电脑", "kind": "folder", "value": "shell:MyComputerFolder", "icon": "ph:desktop"},
                {"id": "it_bing", "name": "必应搜索", "kind": "url", "value": "https://www.bing.com", "icon": "ph:globe"},
            ]}
        ],
    }


# 数据文件读写锁：serve 线程与启动器线程都可能读写 shortcuts.json，
# 单次 I/O 加锁避免读到写一半的临时文件、两个写操作互相覆盖。
_DATA_LOCK = threading.RLock()


def load_data(plugin):
    path = data_path(plugin)
    with _DATA_LOCK:
        try:
            with open(path, "r", encoding="utf-8") as f:
                data = json.load(f)
            if not isinstance(data, dict) or not isinstance(data.get("categories"), list):
                raise ValueError("bad shape")
            if not data["categories"]:
                raise ValueError("empty categories")
            for c in data["categories"]:
                c.setdefault("items", [])
            return data
        except FileNotFoundError:
            data = default_data()
            save_data(plugin, data)
            return data
        except Exception as e:
            # 文件损坏：先改名留底，再用默认数据，避免下次保存把用户原文件覆盖掉
            log("load_data failed: %r, using defaults" % (e,))
            try:
                if os.path.exists(path):
                    import time as _t
                    bad = "%s.bad-%s" % (path, _t.strftime("%Y%m%d-%H%M%S"))
                    os.replace(path, bad)
                    log("bad data file renamed to: %s" % os.path.basename(bad))
            except Exception as e2:
                log("rename bad data failed: %r" % (e2,))
            return default_data()


def save_data(plugin, data):
    path = data_path(plugin)
    with _DATA_LOCK:
        try:
            os.makedirs(os.path.dirname(path), exist_ok=True)
            tmp = path + ".tmp"
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump(data, f, ensure_ascii=False, indent=2)
            os.replace(tmp, path)
            return True
        except Exception as e:
            log("save_data failed: %r" % (e,))
            return False


def window_path(plugin):
    return os.path.join(plugin.data_dir or winshun.data_dir(), WINDOW_FILE)


def load_window(plugin):
    """读取上次窗口状态 {x,y,w,h,mode,edge}；无效返回 None。兼容旧格式（无 mode）。"""
    try:
        with open(window_path(plugin), "r", encoding="utf-8") as f:
            w = json.load(f)
        if isinstance(w, dict) and all(k in w for k in ("x", "y", "w", "h")):
            return {"x": int(w["x"]), "y": int(w["y"]),
                    "w": int(w["w"]), "h": int(w["h"]),
                    "mode": w.get("mode", "free"),
                    "edge": w.get("edge")}
    except Exception:
        pass
    return None


def save_window(plugin, x, y, w, h, mode="free", edge=""):
    path = window_path(plugin)
    try:
        os.makedirs(os.path.dirname(path), exist_ok=True)
        tmp = path + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump({"x": int(x), "y": int(y), "w": int(w), "h": int(h),
                       "mode": mode, "edge": edge}, f)
        os.replace(tmp, path)
    except Exception as e:
        log("save_window failed: %r" % (e,))


def new_id(prefix):
    return prefix + "_" + uuid.uuid4().hex[:10]


def find_cat(data, cid):
    for c in data["categories"]:
        if c.get("id") == cid:
            return c
    return None


def find_item(data, iid):
    for c in data["categories"]:
        for it in c.get("items", []):
            if it.get("id") == iid:
                return c, it
    return None, None


# ---------------- 添加功能公共方法 ----------------

def append_items(plugin, fields_list, do_refresh=True):
    """把一个或多个条目加到当前分类，并刷新启动器。"""
    data = load_data(plugin)
    cat = find_cat(data, data.get("current")) or data["categories"][0]
    cat.setdefault("items", [])
    for fields in fields_list:
        cat["items"].append(dict(id=new_id("it"), **fields))
    save_data(plugin, data)
    if do_refresh:
        reload_ui(plugin)


def notice(plugin, text, tone="info"):
    try:
        plugin.ui_notice(text, tone=tone, id=MANAGE_ID)
    except Exception:
        try:
            plugin.ui_notice(text, tone=tone)
        except Exception:
            pass


# ---------------- 管理窗（hostUi） ----------------

def build_card(item):
    iid = item.get("id", "")
    name = item.get("name") or "(未命名)"
    kind = item.get("kind", "app")
    value = item.get("value", "")
    icon = str(item.get("icon") or "").strip()
    ph = icon if icon.startswith("ph:") else KIND_ICON.get(kind, "ph:app-window")
    return {
        "type": "card",
        "title": name,
        "subtitle": "%s · %s" % (KIND_LABEL.get(kind, kind), value[:60]),
        "children": [
            {"type": "button", "id": "edit__" + iid, "text": "编辑", "variant": "subtle", "tabFocus": False},
            {"type": "button", "id": "del__" + iid, "text": "删除", "variant": "danger", "tabFocus": False},
        ],
    }


def build_tab_body(cat, plugin):
    items = cat.get("items", [])
    cards = [build_card(it) for it in items]
    grid = {
        "type": "row", "id": "grid__" + cat.get("id", ""), "wrap": True,
        "spacing": 12, "padding": 4,
        "children": cards or [
            {"type": "empty", "text": "这一分类还没有条目，点下方「新建条目」添加。"}
        ],
    }
    cid = cat.get("id", "")
    manage = {"type": "row", "spacing": 8, "children": [
        {"type": "button", "id": "newitem__" + cid, "text": "＋ 新建条目", "variant": "primary", "tabFocus": False},
        {"type": "button", "id": "rcat__" + cid, "text": "重命名分类", "variant": "subtle", "tabFocus": False},
        {"type": "button", "id": "delcat__" + cid, "text": "删除分类", "variant": "danger", "tabFocus": False},
    ]}
    return {"type": "column", "spacing": 12, "children": [grid, manage]}


def build_manage_body(data, plugin):
    tabs = [
        {"id": c.get("id", ""), "title": c.get("name", "分类"), "body": build_tab_body(c, plugin)}
        for c in data["categories"]
    ]
    return {
        "type": "column", "spacing": 14,
        "children": [
            {"type": "banner", "tone": "info", "title": "管理捷径",
             "text": "这里整理条目与分类。启动器上右键可添加/置顶/贴边；单击磁贴直接打开。"},
            {"type": "tabs", "id": "cats", "tabs": tabs,
             "current": data.get("current", tabs[0]["id"])},
        ],
    }


def open_manage(plugin):
    data = load_data(plugin)
    result = plugin.open_ui(
        "管理捷径", build_manage_body(data, plugin), id=MANAGE_ID,
        width=min(480 + columns(plugin) * 150, 1500), height=620,
        resizable=True, scrollable=True, closeOnEscape=True, focus=True,
        alwaysOnTop=bool(plugin.settings.get("alwaysOnTop", False)),
        footer={"actions": [
            {"type": "button", "id": "newcat", "text": "＋ 新建分类", "icon": "ph:plus", "tabFocus": False},
            {"type": "button", "id": "refresh", "text": "刷新", "icon": "ph:arrow-clockwise", "tabFocus": False},
            {"type": "button", "text": "关闭", "close": True, "tabFocus": False},
        ]},
    )
    log("manage open result=%r" % (result,))
    return result


# ---------------- 表单（新建 / 编辑） ----------------

FORM_STATE = {}

# 内置常用图标：互联网/系统常见场景，值为 ic:<emoji>，启动器用 Segoe UI Emoji 彩色绘制。
# 首项空值表示「不改动」，避免打开编辑窗时误覆盖已有图标。
ICON_PRESETS = [
    ("", "（不选择）"),
    ("ic:🌐", "🌐 网页/浏览器"),
    ("ic:🔍", "🔍 搜索"),
    ("ic:✉️", "✉️ 邮件"),
    ("ic:💬", "💬 聊天/微信"),
    ("ic:📺", "📺 视频/B站"),
    ("ic:🎵", "🎵 音乐"),
    ("ic:🎮", "🎮 游戏"),
    ("ic:📷", "📷 图片/相机"),
    ("ic:📁", "📁 文件夹"),
    ("ic:📄", "📄 文档"),
    ("ic:📚", "📚 书籍/阅读"),
    ("ic:🛒", "🛒 购物/电商"),
    ("ic:💰", "💰 金融/交易"),
    ("ic:📈", "📈 股票/行情"),
    ("ic:🤖", "🤖 AI/助手"),
    ("ic:💻", "💻 编程/开发"),
    ("ic:☁️", "☁️ 云盘"),
    ("ic:⭐", "⭐ 收藏"),
    ("ic:🔧", "🔧 工具/设置"),
    ("ic:📌", "📌 置顶/标记"),
    ("ic:🚀", "🚀 启动/加速"),
    ("ic:🗺️", "🗺️ 地图/导航"),
    ("ic:📰", "📰 新闻/资讯"),
    ("ic:🖥️", "🖥️ 电脑/系统"),
    ("ic:🎬", "🎬 影视"),
]

# 互联网公司品牌图标：最常见的全球前十（真实 logo，随插件附带）。
# 值为 img:<绝对路径>，启动时按实际存在的文件生成，插件移动位置也不会失效。
_BRAND_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "brand_icons")
_BRAND_LOGOS = [
    ("google", "Google"), ("microsoft", "Microsoft"), ("apple", "Apple"),
    ("amazon", "Amazon"), ("meta", "Meta"), ("youtube", "YouTube"),
    ("github", "GitHub"), ("openai", "OpenAI"), ("netflix", "Netflix"),
    ("x_twitter", "X"),
    # 搜索引擎（国内 + 海外，保持不变）
    ("bing", "必应 Bing"), ("sogou", "搜狗搜索"), ("so360", "360搜索"),
    ("shenma", "神马搜索"), ("quark", "夸克搜索"), ("toutiao", "头条搜索"),
    ("sohu", "搜狐搜索"), ("hao123", "hao123 导航"),
    ("yahoo", "雅虎 Yahoo"), ("duckduckgo", "DuckDuckGo"), ("yandex", "Yandex"),
    ("ecosia", "Ecosia"), ("brave", "Brave 搜索"), ("startpage", "Startpage"),
    ("qwant", "Qwant"), ("ask", "Ask.com"), ("mojeek", "Mojeek"),
    ("wikipedia_cn", "维基百科"),
]
ICON_PRESETS += [
    ("img:" + os.path.join(_BRAND_DIR, fn + ".png"), "◆ " + name)
    for fn, name in _BRAND_LOGOS
    if os.path.exists(os.path.join(_BRAND_DIR, fn + ".png"))
]

# Windows 官方常用文件图标：从当前系统提取真实图标导出为 PNG（system_icons/）。
# 值为 img:<绝对路径>，与品牌图标同样按实际存在的文件生成。
_SYSTEM_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "system_icons")
_SYSTEM_ICONS = [
    ("folder", "文件夹"), ("txt", "文本文档"), ("pdf", "PDF 文档"),
    ("word", "Word 文档"), ("excel", "Excel 表格"), ("ppt", "PPT 演示"),
    ("image", "图片文件"), ("music", "音乐文件"), ("video", "视频文件"),
    ("zip", "压缩包"), ("exe", "应用程序"), ("html", "网页文件"),
    ("code", "代码文件"), ("csv", "CSV 表格"), ("font", "字体文件"),
    ("drive", "磁盘驱动器"),
]
ICON_PRESETS += [
    ("img:" + os.path.join(_SYSTEM_DIR, fn + ".png"), "▣ " + name)
    for fn, name in _SYSTEM_ICONS
    if os.path.exists(os.path.join(_SYSTEM_DIR, fn + ".png"))
]

# 原始内置项快照（emoji+品牌+系统）：删除清单变化时能从这份完整列表重建。
# 不能从会被过滤修改的 ICON_PRESETS 取 base，否则被删的内置图标永久回不来。
_ICON_BUILTIN_BASE = list(ICON_PRESETS)

# 用户自定义图标库：在图标选择器里用「选择图片」选过的本地图片，会复制一份到这里，
# 重启后仍出现在图标选择器中。扫描目录生成 presets，和品牌/系统图标同一套机制。
#
# 【重要】必须放 data 目录，不能放插件目录：往插件目录复制图片会触发 Win顺
# 开发者模式监控 → 杀插件进程重启 → 图标选择器被连同进程一起杀掉而"自动关闭"。
# 与删除清单同理，写 data 目录从不触发重载。
_USER_ICON_DIR = os.path.join(winshun.data_dir(), "user_icons")
_USER_ICON_EXTS = (".png", ".jpg", ".jpeg", ".gif", ".bmp", ".ico")

# 图标删除清单：整个图标库（内置 emoji/品牌/系统 + 用户本地图）都能在图标选择器里删。
#
# 【重要】清单必须放 data 目录，绝不能放插件目录、也绝不能删插件目录里的物理文件：
# Win顺 开发者模式会监控插件目录，一旦目录内文件被新增/修改/删除，立刻杀掉插件
# 进程并重启。删除图标时若写插件目录的 deleted_icons.json 或删 brand_icons/*.png，
# 宿主就会重载插件，而图标选择器是插件进程里的窗口——进程被杀，窗口瞬间消失，
# 表现为"点删除后选择器自动关闭"，且抓不到任何关窗消息（进程直接没了）。
# 改为纯逻辑删除：只在 data 目录记清单，图标从库里过滤掉、不再可选，物理文件
# 原样保留（用户看不见也用不上，不影响任何功能）。宿主不重载，选择器就不会关。
#
# data 目录通过 winshun.data_dir() 获取（环境变量 WS_DATA_DIR），模块加载时即可调用，
# 与 style.json / window.json 同一位置，写这里从不触发重载。用相对路径做标识，
# 插件移动位置后依然有效。
_DELETED_ICONS_FILE = os.path.join(winshun.data_dir(), "deleted_icons.json")


def _icon_key(value):
    """图标的稳定标识：img: 用相对插件目录的路径（统一正斜杠、小写），ic: 用原值。
    这样插件换位置、路径大小写变化都不会让删除清单失效。"""
    v = str(value or "").strip()
    if not v:
        return ""
    if v.startswith("img:"):
        p = v[4:].strip()
        try:
            rel = os.path.relpath(os.path.abspath(p), PLUGIN_DIR).replace("\\", "/")
            if not rel.startswith(".."):
                return "img:" + rel.lower()
        except Exception:
            pass
        return "img:" + os.path.basename(p).lower()
    return v


def _load_deleted_icons():
    """读删除清单，返回标识 set。文件不存在或损坏都当空清单。"""
    try:
        if os.path.isfile(_DELETED_ICONS_FILE):
            d = json.load(open(_DELETED_ICONS_FILE, encoding="utf-8"))
            if isinstance(d, dict):
                return set(str(x) for x in d.get("deleted", []) if x)
            if isinstance(d, list):
                return set(str(x) for x in d if x)
    except Exception:
        pass
    return set()


def _save_deleted_icons(keys):
    try:
        json.dump({"deleted": sorted(keys)}, open(_DELETED_ICONS_FILE, "w", encoding="utf-8"),
                  ensure_ascii=False, indent=2)
        return True
    except Exception as e:
        log("save deleted icons failed: %r" % (e,))
        return False


def delete_icon(value):
    """从图标库删除一个图标（value 为 ICON_PRESETS 里的值）。返回是否成功。

    纯逻辑删除：只在 data 目录的删除清单里记一笔，图标随即从图标库过滤掉、
    不再出现在选择器里。所有图标（内置品牌/系统、用户本地图、emoji）一视同仁，
    一律不动物理文件——删插件目录里的文件会触发 Win顺 开发者模式重载插件，
    导致图标选择器被连同进程一起杀掉而"自动关闭"。物理文件原样保留，用户
    看不见也用不上，不影响任何功能。已引用该图标的磁贴照常显示。
    """
    key = _icon_key(value)
    if not key:
        return False
    deleted = _load_deleted_icons()
    deleted.add(key)
    if not _save_deleted_icons(deleted):
        return False
    refresh_icon_presets()
    return True


def _user_icon_presets():
    """扫描 user_icons/ 生成 [(img:<绝对路径>, 显示名), ...]，按名称排序。"""
    out = []
    try:
        os.makedirs(_USER_ICON_DIR, exist_ok=True)
        names = sorted(os.listdir(_USER_ICON_DIR))
    except Exception:
        return out
    for fn in names:
        if not fn.lower().endswith(_USER_ICON_EXTS):
            continue
        full = os.path.join(_USER_ICON_DIR, fn)
        if not os.path.isfile(full):
            continue
        label = os.path.splitext(fn)[0]
        # 去掉存档时加的序号前缀（形如 "03_"），让显示名更干净
        label = re.sub(r"^\d+_", "", label)
        out.append(("img:" + full, "★ " + label))
    return out


def refresh_icon_presets():
    """重建 ICON_PRESETS：内置项 + user_icons/ 最新内容，并套用删除清单过滤。
    原地更新，两处选择器共享同一列表。删除过的图标（内置或本地）不再作为候选出现。"""
    deleted = _load_deleted_icons()
    merged = list(_ICON_BUILTIN_BASE) + _user_icon_presets()
    # 过滤掉删除清单里的图标；「（不选择）」空值项始终保留
    ICON_PRESETS[:] = [e for e in merged if not (e[0] and _icon_key(e[0]) in deleted)]
    return ICON_PRESETS


# 模块加载时也读入已存档的本地图标
refresh_icon_presets()


def _archive_local_icon(path):
    """把本地图片复制进 user_icons/，返回副本绝对路径；失败返回空串。
    文件名加递增序号前缀，避免同名覆盖，也保证排序稳定。"""
    try:
        path = str(path or "").strip().strip('"')
        if not path or not os.path.isfile(path):
            return ""
        ext = os.path.splitext(path)[1].lower()
        if ext not in _USER_ICON_EXTS:
            return ""
        os.makedirs(_USER_ICON_DIR, exist_ok=True)
        stem = os.path.splitext(os.path.basename(path))[0] or "icon"
        # 找下一个可用序号
        n = 1
        while True:
            fn = "%02d_%s%s" % (n, stem, ext)
            dst = os.path.join(_USER_ICON_DIR, fn)
            if not os.path.exists(dst):
                break
            n += 1
            if n > 999:
                return ""
        shutil.copyfile(path, dst)
        return dst
    except Exception as e:
        log("archive local icon failed: %r" % (e,))
        return ""


def open_item_form(plugin, mode, cat_id, item=None):
    kind = (item or {}).get("kind", "app")
    body = {"type": "column", "spacing": 12, "children": [
        {"type": "input", "id": "f_name", "label": "名称", "value": (item or {}).get("name", ""),
         "placeholder": "磁贴上显示的名字", "live": True},
        {"type": "column", "spacing": 4, "children": [
            {"type": "text", "text": "图标（可选）", "variant": "body"},
            {"type": "row", "spacing": 8, "children": [
                {"type": "input", "id": "f_icon",
                 "value": (item or {}).get("icon", ""),
                 "placeholder": "点右侧按钮选图标，或手动填 img:/ic:/ph: 值",
                 "live": True, "fill": True},
                {"type": "button", "id": "f_iconpickbtn", "text": "🖼 选择图标",
                 "variant": "subtle", "tabFocus": False},
            ]},
        ]},
        {"type": "column", "spacing": 4, "children": [
            {"type": "text", "text": "自定义图片图标", "variant": "body"},
            {"type": "row", "spacing": 8, "children": [
                {"type": "input", "id": "f_iconfile", "value": "",
                 "placeholder": "点右侧按钮选本地图片", "live": True, "fill": True},
                {"type": "button", "id": "f_iconpickfile", "text": "🖼 选择图片",
                 "variant": "subtle", "tabFocus": False},
            ]},
        ]},
        {"type": "text", "text": "点「选择图标」打开图标选择器，内置场景图标 + 主流公司 logo，选中即填到上方图标栏；也可选本地图片。图标栏的值可手动改。",
         "variant": "caption", "tone": "muted"},
        {"type": "settingRow", "title": "类型", "control": {
            "type": "choice", "id": "f_kind", "value": kind,
            "options": [{"value": k, "title": KIND_LABEL[k]} for k in KINDS] +
                       ([{"value": "hotkey", "title": "快捷键"}]
                        if kind == "hotkey" and "hotkey" not in KINDS else [])}},
        {"type": "input", "id": "f_value", "label": "内容",
         "value": (item or {}).get("value", ""),
         "placeholder": "程序路径 / 文件夹路径 / http 网址", "live": True},
        {"type": "text", "text": "提示：程序填路径或名称（如 notepad.exe）；文件夹填路径；网址以 http 开头。",
         "variant": "caption", "tone": "muted"},
    ]}
    token = new_id("f")
    FORM_STATE[token] = {"mode": mode, "cat": cat_id, "item": item}
    plugin.open_ui(
        "新建条目" if mode == "newitem" else "编辑条目",
        body, id=FORM_ID, width=520, height=560, resizable=False,
        footer={"actions": [
            {"type": "button", "id": "form_cancel__" + token, "text": "取消", "close": True, "tabFocus": False},
            {"type": "button", "id": "form_save__" + token, "text": "保存", "variant": "primary", "tabFocus": False},
        ]},
    )


def open_cat_form(plugin, mode, cat=None):
    cat_icon = (cat or {}).get("icon", "")
    body = {"type": "column", "spacing": 12, "children": [
        {"type": "input", "id": "f_catname", "label": "分类名称",
         "value": (cat or {}).get("name", ""), "placeholder": "例如：工作 / 娱乐", "live": True},
        {"type": "column", "spacing": 4, "children": [
            {"type": "text", "text": "图标（可选）", "variant": "body"},
            {"type": "row", "spacing": 8, "children": [
                {"type": "input", "id": "f_icon",
                 "value": cat_icon,
                 "placeholder": "点右侧按钮选图标，或手动填 img:/ic:/ph: 值",
                 "live": True, "fill": True},
                {"type": "button", "id": "f_iconpickbtn", "text": "🖼 选择图标",
                 "variant": "subtle", "tabFocus": False},
            ]},
        ]},
        {"type": "column", "spacing": 4, "children": [
            {"type": "text", "text": "自定义图片图标", "variant": "body"},
            {"type": "row", "spacing": 8, "children": [
                {"type": "input", "id": "f_iconfile", "value": "",
                 "placeholder": "点右侧按钮选本地图片", "live": True, "fill": True},
                {"type": "button", "id": "f_iconpickfile", "text": "🖼 选择图片",
                 "variant": "subtle", "tabFocus": False},
            ]},
        ]},
        {"type": "text", "text": "点「选择图标」打开图标选择器，内置场景图标 + 主流公司 logo，选中即填到上方图标栏；留空则显示默认文件夹图标。",
         "variant": "caption", "tone": "muted"},
    ]}
    token = new_id("f")
    FORM_STATE[token] = {"mode": mode, "cat": (cat or {}).get("id", ""), "item": cat}
    plugin.open_ui(
        "新建分类" if mode == "newcat" else "编辑",
        body, id=FORM_ID, width=520, height=520, resizable=False,
        footer={"actions": [
            {"type": "button", "id": "form_cancel__" + token, "text": "取消", "close": True, "tabFocus": False},
            {"type": "button", "id": "form_save__" + token, "text": "保存", "variant": "primary", "tabFocus": False},
        ]},
    )


# ---------------- 动作执行 ----------------

def _as_bool(v):
    if isinstance(v, bool):
        return v
    return str(v).strip().lower() in ("1", "true", "yes", "on")


def _script_codec(key):
    return _SCRIPT_CODECS.get(key, "mbcs")


def _normalize_crlf(text):
    """统一成 Windows CRLF：cmd.exe 对纯 LF 的批处理解析不稳定。"""
    return str(text or "").replace("\r\n", "\n").replace("\r", "\n").replace("\n", "\r\n")


def _quote_win_arg(s):
    s = str(s or "")
    if not s:
        return ""
    if len(s) >= 2 and s[0] == '"' and s[-1] == '"':
        return s
    return '"%s"' % s if (" " in s or "\t" in s) else s


def _shell_exec(file, params, workdir, show, verb):
    try:
        r = launcher_win.shell32.ShellExecuteW(None, verb, file, params or None,
                                               workdir or None, show)
        rc = int(r or 0)
        if rc <= 32:
            log("script ShellExecute failed code=%s file=%s" % (rc, str(file)[:120]))
    except Exception as e:
        log("script ShellExecute error: %r" % (e,))


def run_script_item(plugin, item):
    """按「执行脚本（文件）」规则运行脚本磁贴。"""
    content = str(item.get("script") or "")
    if not content.strip():
        log("run_script_item: empty script")
        return
    stype = str(item.get("scriptType") or "CMD_K")
    workdir = str(item.get("workdir") or "").strip() or os.path.join(
        os.environ.get("USERPROFILE") or os.path.expanduser("~"), "Desktop")
    admin = _as_bool(item.get("admin"))
    params = str(item.get("params") or "").strip()
    # 隐藏窗口不支持管理员运行（与同类工具限制一致）
    show = 0 if stype == "CMD_H" else 1
    verb = "open" if stype == "CMD_H" else ("runas" if admin else "open")

    if stype in ("CMD_K", "CMD_C", "CMD_H"):
        line = " & ".join(x.strip() for x in content.splitlines() if x.strip())
        switch = {"CMD_K": "/K", "CMD_C": "/C", "CMD_H": "/c"}[stype]
        _shell_exec("cmd.exe", "%s %s" % (switch, line), workdir, show, verb)
        return

    ext = _SCRIPT_EXTS.get(stype) or str(item.get("ext") or ".txt")
    if not ext.startswith("."):
        ext = "." + ext
    path = os.path.join(script_dir(plugin),
                        "shortcut_script_%s%s" % (uuid.uuid4().hex[:8], ext))
    try:
        with open(path, "w", encoding=_script_codec(item.get("encoding")),
                  newline="") as f:
            f.write(_normalize_crlf(content))
    except Exception as e:
        log("script write failed: %r" % (e,))
        notice(plugin, "脚本写入失败，请检查「文件编码」设置：%s" % e, "error")
        return

    # 不再定时删除：长脚本可能运行超过 2 分钟，定时删会导致中途失败。
    # 改由启动时 cleanup_old_scripts() 清理过期文件。
    qpath = _quote_win_arg(path)
    runner = str(item.get("runner") or "").strip()
    argtpl = str(item.get("argTemplate") or "%FILE%").strip() or "%FILE%"
    if stype == "PS" and not runner:
        exe = shutil.which("pwsh.exe") or "powershell.exe"
        line = "-NoProfile -ExecutionPolicy Unrestricted -File %s" % qpath
        if params:
            line += " " + params
        _shell_exec(exe, line, workdir, show, verb)
        return
    if runner:
        line = argtpl.replace("%FILE%", qpath)
        if params:
            line += " " + params
        _shell_exec(runner, line, workdir, show, verb)
        return
    _shell_exec(path, params, workdir, show, verb)


def run_item(plugin, item):
    kind = item.get("kind", "app")
    value = str(item.get("value", "")).strip()
    if kind != "script" and not value:
        log("run_item: empty value")
        return
    try:
        if kind == "script":
            run_script_item(plugin, item)
        elif kind == "shell":
            # Shell 虚拟项（此电脑/回收站等）：必须用 ShellExecute 打开 shell 路径
            ok = launcher_win.open_shell(value)
            if not ok:
                log("open_shell failed: %s" % value[:120])
        elif kind in ("app", "folder", "action"):
            r = plugin.tool("run_line", line=value)
            if isinstance(r, dict) and r.get("error"):
                log("run_line failed: %r" % (r["error"],))
        elif kind == "url":
            if not (value.startswith("http://") or value.startswith("https://") or value.startswith("mailto:")):
                value = "https://" + value
            r = plugin.tool("open_url", url=value)
            if isinstance(r, dict) and r.get("error"):
                log("open_url failed: %r" % (r["error"],))
        elif kind == "text":
            plugin.tool("clipboard_copy", text=value)
            log("copied text: %s" % value[:30])
        elif kind == "search":
            # 搜索框：弹输入框，确认后把关键词填进模板用浏览器打开
            open_search_box(plugin, item)
        elif kind == "hotkey":
            # 快捷键磁贴：模拟发出录制时存下的组合键
            launcher_win.send_hotkey(value)
    except Exception as e:
        log("run_item failed: %r" % (e,))


def open_search_box(plugin, item):
    """搜索型磁贴：弹输入框，确认后把关键词 URL 编码填入模板，用浏览器打开。
    value 是带 {q} 占位符的网址模板，如 https://search.bilibili.com/all?keyword={q}
    没有 {q} 时退化为把关键词拼在末尾。"""
    name = item.get("name") or "搜索"
    template = str(item.get("value", "")).strip()
    if not template:
        log("search item has no template")
        return
    token = new_id("f")
    FORM_STATE[token] = {"mode": "search", "template": template}
    plugin.open_ui(
        name,
        {"type": "column", "spacing": 10, "children": [
            {"type": "input", "id": "sb_q", "label": "请输入内容", "value": "",
             "placeholder": "输入关键词后按 Enter 搜索", "live": True},
            {"type": "text", "text": "提示：按 Enter 即可快速确认，也可点下方「确认」",
             "variant": "caption", "tone": "muted", "tabFocus": False},
        ]},
        id=FORM_ID, width=480, height=180, resizable=False, focus=True,
        footer={"actions": [
            {"type": "button", "id": "form_cancel__" + token, "text": "取消",
             "close": True, "tabFocus": False},
            {"type": "button", "id": "form_save__" + token, "text": "确认",
             "variant": "primary", "tabFocus": False},
        ]},
    )


def columns(plugin):
    try:
        n = int(plugin.settings.get("columns", 4))
    except (TypeError, ValueError):
        n = 4
    return max(2, min(8, n))


def _setting_int(plugin, key, default, lo, hi):
    try:
        v = int(plugin.settings.get(key, default))
    except (TypeError, ValueError):
        v = default
    return max(lo, min(hi, v))


def icon_gap(plugin):
    """图标间距（px）：相邻图标边缘间的空隙。默认 44，对应旧的 76px 格子。"""
    return _setting_int(plugin, "iconGap", 44, 42, 160)


def icon_size(plugin):
    return _setting_int(plugin, "iconSize", 40, 16, 96)


def name_size(plugin):
    return _setting_int(plugin, "nameSize", 15, 9, 32)


def alpha_pct(plugin):
    """面板透明度百分比 0-100：兼容旧的 0-255 存储值。"""
    try:
        x = float(plugin.settings.get("panelAlpha", 92))
    except (TypeError, ValueError, AttributeError):
        x = 92
    if x > 100:            # 旧格式 0-255 折回百分比
        x = x / 255.0 * 100.0
    return max(0, min(100, int(round(x))))


def tile_alpha(plugin):
    """磁贴选中实心块透明度百分比 0-100（越大越不透明），默认 92。"""
    try:
        v = float(plugin.settings.get("tileAlpha", 92))
    except (TypeError, ValueError, AttributeError):
        v = 92
    if v > 100:            # 兼容旧的 0-255 存储
        v = v / 255.0 * 100.0
    return max(0, min(100, int(round(v))))


def panel_corner(plugin):
    """面板四角圆润度（主屏基准像素，越大越圆润），默认 40，范围 4-160。"""
    return _setting_int(plugin, "panelCorner", 40, 4, 160)


# ---------------- 样式本地记忆 ----------------
# 宿主配置（WinShun.ini）虽然会保存这些值，但重启/重载时宿主偶尔会下发
# 不完整或带默认值的 settingsChanged，把图标字号、文字字号冲回默认。
# 这里在插件自己的 dataDir 再存一份，启动时用它校正，保证用户设过的值不丢。

STYLE_KEYS = ("iconGap", "iconSize", "nameSize", "panelAlpha", "tileAlpha", "panelCorner")


def style_path(plugin):
    return os.path.join(plugin.data_dir or winshun.data_dir(), STYLE_FILE)


def load_style(plugin):
    try:
        with open(style_path(plugin), "r", encoding="utf-8") as f:
            d = json.load(f)
        return d if isinstance(d, dict) else {}
    except Exception:
        return {}


def save_style(plugin, style):
    try:
        with open(style_path(plugin), "w", encoding="utf-8") as f:
            json.dump(style, f, ensure_ascii=False, indent=2)
    except Exception as e:
        log("save style failed: %r" % (e,))


STYLE_DEFAULTS = {"iconGap": "44", "iconSize": "40", "nameSize": "15",
                  "panelAlpha": "92", "tileAlpha": "92", "panelCorner": "40"}


def restore_style(plugin, settings=None):
    """外观设置的唯一权威是本地 style.json。

    宿主设置页的外观项已删除，这些值只由右键设置窗写入。宿主的 settingsChanged
    可能缺键、或带 manifest 默认值；旧逻辑用「下发值等于默认值」去猜是不是宿主
    回退，结果把用户主动改回默认值也误判成回退，保存后又被冲回旧值。
    这里直接以本地记忆为准，宿主下发只用于首次升级补齐。
    """
    s = plugin.settings
    if s is None:
        return
    local = load_style(plugin)
    changed = False
    for key in STYLE_KEYS:
        if key in local:
            v = local[key]               # 本地记忆优先，用户改回默认值也不会被冲掉
        elif key in s:
            v = s[key]                   # 本地没记过（旧配置升级）：纳入记忆
            local[key] = v
            changed = True
        elif isinstance(settings, dict) and key in settings:
            v = settings[key]
            local[key] = v
            changed = True
        else:
            continue
        if str(s.get(key)) != str(v):
            s[key] = v
            changed = True
    if changed:
        save_style(plugin, local)
    return changed


# ---------------- 插件设置窗（hostUi） ----------------

def _choice(id_, title, value, options):
    return {"type": "settingRow", "title": title, "control": {
        "type": "choice", "id": id_, "value": str(value),
        "options": [{"value": str(v), "title": t} for v, t in options]}}


def _slider(id_, title, value, lo, hi, step=1, unit="px"):
    """数值滑块：settingRow 显示标题；control 用 fill:false 的 row 包住滑块，
    让滑块按自然宽度渲染，数字框紧跟滑块条，中间不留一大段空隙。"""
    return {"type": "settingRow", "title": title, "control": {
        "type": "row", "fill": False, "spacing": 8, "children": [
            {"type": "slider", "id": id_, "value": int(value), "min": int(lo),
             "max": int(hi), "step": int(step), "decimals": 0, "unit": unit, "live": True}
        ]}}


# 步进控件：输入框 + −/+ 按钮（hostUi 无现成 spinbox，用三个控件拼）。
# key 沿用原滑块 id（底层设置的仍是 iconGap/iconSize/nameSize），只改显示形式。
# (下限, 上限, 每次加减量)：图标宽度/高度 ±3，字体大小 ±1，面板圆角 ±3。
STEPPERS = {
    "s_gap": (42, 160, 3),     # 图标宽度（原图标间距），底层 iconGap
    "s_icon": (16, 96, 3),     # 图标高度（原图标大小），底层 iconSize
    "s_name": (9, 32, 1),      # 字体大小（原名称文字大小），底层 nameSize
    "s_corner": (4, 160, 3),   # 面板圆角，底层 panelCorner
}

# 设置窗当前值缓存：宿主 click 事件携带的 values 是点击瞬间的快照，
# update_ui() 写回输入框不会同步进该快照；步进按钮和「保存」统一以本缓存为准，
# 否则连续加减会每次都从旧值起算，保存也会把旧值写回去。
SETTINGS_UI_VALUES = {}


def _stepper(id_, title, value, lo, hi, unit="px"):
    """输入框 + −/+ 按钮；输入框手改走 change 事件，按钮点击走 handle_click 的 _dec/_inc 分支。"""
    return {"type": "settingRow", "title": title, "control": {
        "type": "row", "fill": False, "spacing": 6, "children": [
            {"type": "input", "id": id_, "value": str(int(value)), "width": 88,
             "inputMode": "numeric"},
            {"type": "button", "id": id_ + "_dec", "text": "−", "tabFocus": False},
            {"type": "button", "id": id_ + "_inc", "text": "+", "tabFocus": False},
        ]}}


def open_settings_ui(plugin):
    """右键菜单「插件设置」：渲染一个设置窗，保存走 plugin.update_settings。"""
    s = plugin.settings
    # 每次打开都用已保存值重置缓存，避免上次预览过但没保存的值带进新窗口
    SETTINGS_UI_VALUES.clear()
    SETTINGS_UI_VALUES.update({
        "s_gap": str(icon_gap(plugin)),
        "s_icon": str(icon_size(plugin)),
        "s_name": str(name_size(plugin)),
        "s_corner": str(panel_corner(plugin)),
        "s_alpha": str(alpha_pct(plugin)),
        "s_tilealpha": str(tile_alpha(plugin)),
        "s_top": "1" if s.get("alwaysOnTop", False) else "0",
        "s_dock": str(s.get("dockEdge", "auto") or "auto"),
    })
    body = {"type": "column", "spacing": 14, "children": [
        {"type": "banner", "tone": "info", "title": "插件设置",
         "text": "调整启动器的外观与贴边行为，保存后立即生效。"},
        _stepper("s_gap", "图标宽度", icon_gap(plugin), 42, 160),
        _stepper("s_icon", "图标高度", icon_size(plugin), 16, 96),
        _stepper("s_name", "字体大小", name_size(plugin), 9, 32),
        _stepper("s_corner", "面板圆角", panel_corner(plugin), 4, 160),
        _choice("s_top", "面板置顶",
                "1" if s.get("alwaysOnTop", False) else "0",
                [("0", "关闭"), ("1", "开启")]),
        _choice("s_dock", "贴边隐藏",
                str(s.get("dockEdge", "auto") or "auto"),
                [("auto", "开启（拖到哪边贴哪边）"), ("off", "关闭（自由浮动）")]),
        _slider("s_alpha", "面板透明度", alpha_pct(plugin), 0, 100, 1, "%"),
        _slider("s_tilealpha", "磁贴背景透明度", tile_alpha(plugin), 0, 100, 1, "%"),
    ]}
    result = plugin.open_ui(
        "插件设置", body, id=SETTINGS_ID,
        width=460, height=700, resizable=False, focus=True,
        # 设置窗固定置顶并激活：宿主 open_ui 默认不置顶，弹出来会被别的程序挡住。
        # 这里不能跟随面板的 alwaysOnTop 设置——设置窗本来就该浮在面板之上。
        alwaysOnTop=True, activate=True,
        footer={"actions": [
            {"type": "button", "id": "settings_save", "text": "保存",
             "variant": "primary", "tabFocus": False},
            {"type": "button", "text": "取消", "close": True, "tabFocus": False},
        ]},
    )
    log("settings ui open result=%r" % (result,))
    # 设置窗打开期间面板保持显示：置位后 launcher 的定时器跳过自动收起，
    # 避免鼠标移到设置窗上操作（如拖动滑块）时面板被贴边收走。
    if LAUNCHER is not None:
        try:
            LAUNCHER.set_settings_open(True)
        except Exception as e:
            log("set_settings_open(True) failed: %r" % (e,))
    return result


def _ui_int(values, key, default):
    """hostUi 滑块值可能是 float/str/int，统一转成整数字符串。"""
    try:
        return str(int(float(values.get(key, default))))
    except (TypeError, ValueError):
        return str(default)


def save_settings_ui(plugin, values):
    values = values or {}
    alpha = str(max(0, min(100, int(float(values.get("s_alpha", alpha_pct(plugin)))))))
    style = {
        "iconGap": _ui_int(values, "s_gap", icon_gap(plugin)),
        "iconSize": _ui_int(values, "s_icon", icon_size(plugin)),
        "nameSize": _ui_int(values, "s_name", name_size(plugin)),
        "panelAlpha": alpha,
        "tileAlpha": _ui_int(values, "s_tilealpha", tile_alpha(plugin)),
        "panelCorner": _ui_int(values, "s_corner", panel_corner(plugin)),
    }
    # 先落本地记忆，再写宿主配置：update_settings 可能同步触发 settingsChanged，
    # 若此时本地还是旧值，restore_style 会用旧值补齐 plugin.settings，把刚设的值冲回去。
    local = load_style(plugin)
    local.update(style)
    save_style(plugin, local)
    try:
        plugin.update_settings(dict(style, **{
            "alwaysOnTop": str(values.get("s_top", "0")) == "1",
            "dockEdge": str(values.get("s_dock", "auto")),
        }))
    except Exception as e:
        log("save settings failed: %r" % (e,))
    try:
        plugin.close_ui(id=SETTINGS_ID)
    except Exception:
        pass
    # 主动 close_ui 不一定回调 on_ui_event 的 close，这里显式恢复面板自动收起规则
    if LAUNCHER is not None:
        try:
            LAUNCHER.set_settings_open(False)
        except Exception as e:
            log("set_settings_open(False) on save failed: %r" % (e,))


# ---------------- 右键「添加」：常用操作项 ----------------

def _open_quick_form(plugin, title, children, state, width=520, height=300):
    token = new_id("f")
    FORM_STATE[token] = state
    plugin.open_ui(
        title, {"type": "column", "spacing": 12, "children": children},
        id=FORM_ID, width=width, height=height, resizable=False, focus=True,
        footer={"actions": [
            {"type": "button", "id": "form_cancel__" + token, "text": "取消",
             "close": True, "tabFocus": False},
            {"type": "button", "id": "form_save__" + token, "text": "保存",
             "variant": "primary", "tabFocus": False},
        ]},
    )


def edit_item(plugin, item):
    if item:
        if item.get("kind") == "script":
            open_script_form(plugin, "edit_script", item)
        else:
            open_item_form(plugin, "edititem", "", item)


def open_rename_form(plugin, mode, ref):
    """右键重命名：只改名称的轻量表单，磁贴与收藏夹共用。"""
    token = new_id("f")
    name = (ref or {}).get("name", "")
    title = "重命名收藏夹" if mode == "renamecatlight" else "重命名"
    FORM_STATE[token] = {"mode": mode, "ref": ref}
    plugin.open_ui(
        title,
        {"type": "column", "spacing": 10, "children": [
            {"type": "input", "id": "rn_name", "label": "名称", "value": name,
             "placeholder": "输入新名称", "live": True},
        ]},
        id=FORM_ID, width=360, height=150, resizable=False,
        footer={"actions": [
            {"type": "button", "id": "form_cancel__" + token, "text": "取消",
             "close": True, "tabFocus": False},
            {"type": "button", "id": "form_save__" + token, "text": "保存",
             "variant": "primary", "tabFocus": False},
        ]},
    )


def rename_item(plugin, item):
    if item:
        open_rename_form(plugin, "renameitem", item)


def rename_category(plugin, ref):
    if ref:
        open_rename_form(plugin, "renamecatlight", ref)


def rename_apply(plugin, ref, name, is_cat=False):
    """就地重命名落盘：ref 是显示条目的引用，只改名字，其余字段不动。"""
    name = str(name or "").strip()
    if not name or not ref:
        return
    data = load_data(plugin)
    if is_cat:
        cat = find_cat(data, ref.get("_cat") or ref.get("id", ""))
        if cat:
            cat["name"] = name
    else:
        _, item = find_item(data, ref.get("id", ""))
        if item:
            item["name"] = name
    save_data(plugin, data)
    reload_ui(plugin)


def delete_item(plugin, item):
    """右键磁贴删除：只更新数据+重绘，不动窗口尺寸。"""
    if not item:
        return
    data = load_data(plugin)
    cat, found = find_item(data, item.get("id", ""))
    if not cat or not found:
        return
    cat["items"] = [x for x in cat["items"] if x.get("id") != found.get("id")]
    save_data(plugin, data)
    reload_ui(plugin)
    notice(plugin, "已删除：%s" % (found.get("name") or "(未命名)"))


def delete_category(plugin, ref):
    """右键收藏夹磁贴删除：删掉整个分类及其中所有条目。至少保留一个分类。"""
    cid = (ref or {}).get("_cat", "")
    if not cid:
        return
    data = load_data(plugin)
    cats = data.get("categories") or []
    if len(cats) <= 1:
        notice(plugin, "至少要保留一个收藏夹", "warn")
        return
    target = None
    for c in cats:
        if c.get("id") == cid:
            target = c
            break
    if not target:
        return
    name = target.get("name") or "收藏夹"
    count = len(target.get("items") or [])
    data["categories"] = [c for c in cats if c.get("id") != cid]
    if data.get("current") == cid:
        data["current"] = data["categories"][0].get("id", "")
    save_data(plugin, data)
    reload_ui(plugin)
    notice(plugin, "已删除收藏夹：%s（含 %d 个条目）" % (name, count))


def edit_category(plugin, ref):
    """右键收藏夹磁贴「编辑」：改名称 + 换图标。"""
    cid = (ref or {}).get("_cat", "")
    data = load_data(plugin)
    cat = find_cat(data, cid)
    if cat:
        open_cat_form(plugin, "renamecat", cat)


def add_category(plugin):
    """添加收藏夹 = 新建一个分类；保存后作为文件夹磁贴出现在初始面板。"""
    open_cat_form(plugin, "newcat")


def add_action(plugin):
    """运行程序：从本机选一个程序文件，点击磁贴时启动它（显示程序原本的图标）。"""
    _open_quick_form(plugin, "运行程序", [
        {"type": "input", "id": "aa_name", "label": "名称", "value": "",
         "placeholder": "磁贴上显示的名字，选好程序后会自动填", "live": True},
        {"type": "input", "id": "aa_cmd", "label": "程序路径", "value": "",
         "placeholder": "点下面的按钮选择程序", "live": True},
        {"type": "button", "id": "aa_pick", "text": "选择程序…", "tabFocus": False},
        {"type": "text", "text": "选择电脑里的程序，选中后自动填好名称和路径，保存后点磁贴即可启动。",
         "variant": "caption", "tone": "muted"},
    ], {"mode": "add_action"}, height=340)


def add_shortcut(plugin):
    """添加快捷键：弹出可见录制窗口，录下一组按键生成磁贴；点击磁贴即发出这组键。"""
    def _done(combo):
        if not combo:
            return
        append_items(plugin, [{"name": combo, "kind": "hotkey",
                               "value": combo, "icon": "ph:terminal"}])
        notice(plugin, "已添加快捷键磁贴：%s" % combo, tone="info")
    # 录制窗口阻塞跑消息循环，放后台线程；完成后回调 _done 生成磁贴。
    def _worker():
        try:
            launcher_win.open_record_dialog(_done, timeout=15.0)
        except Exception as e:
            log("record hotkey dialog failed: %r" % (e,))
    threading.Thread(target=_worker, daemon=True).start()


def _icon_preview_source(icon):
    """把图标值转成 hostUi image 能显示的源：小图片内嵌，其余用默认脚本图。"""
    icon = str(icon or "").strip()
    if not icon.startswith("img:"):
        return "script_icon.png"
    path = icon[4:].strip()
    if not path or not os.path.isfile(path):
        return "script_icon.png"
    try:
        ext = os.path.splitext(path)[1].lower()
        mime = {".png": "image/png", ".jpg": "image/jpeg",
                ".jpeg": "image/jpeg", ".gif": "image/gif",
                ".webp": "image/webp"}.get(ext)
        if mime and os.path.getsize(path) <= 512 * 1024:
            with open(path, "rb") as fp:
                raw = fp.read()
            return "data:%s;base64,%s" % (mime, base64.b64encode(raw).decode("ascii"))
    except Exception:
        pass
    return "script_icon.png"


def open_script_help(plugin):
    """执行脚本的帮助：插件自带说明，不跳外部网页。"""
    body = {"type": "column", "spacing": 10, "children": [
        {"type": "section", "title": "脚本内容", "note": "直接写命令或代码。", "children": [
            {"type": "text", "text": "CMD 类型多行会用 & 拼成一行；其他类型会先写入临时文件再执行。",
             "variant": "caption", "tone": "muted"},
        ]},
        {"type": "section", "title": "脚本类型", "note": "按实际需要选一种。", "children": [
            {"type": "text", "text": "CMD 命令（保留窗口 / 关闭窗口 / 隐藏窗口）、BAT 批处理、CMD 文件、PowerShell、AutoHotKey、自定义脚本类型。",
             "variant": "caption", "tone": "muted"},
        ]},
        {"type": "section", "title": "文件编码", "note": "临时脚本按所选编码写入。", "children": [
            {"type": "text", "text": "可选 UTF8（有/无 BOM）、UTF-16、ASCII、系统默认等；中文乱码时换一种编码试试。",
             "variant": "caption", "tone": "muted"},
        ]},
        {"type": "section", "title": "工作目录与管理员", "note": "执行环境。", "children": [
            {"type": "text", "text": "工作目录留空则用桌面/资源管理器当前目录；勾选管理员会请求提权，隐藏窗口模式不支持提权。",
             "variant": "caption", "tone": "muted"},
        ]},
        {"type": "section", "title": "自定义脚本类型", "note": "只有脚本类型选「自定义」时才填。", "children": [
            {"type": "text", "text": "指定扩展名、执行软件；命令行参数模板里用 %FILE% 代表临时脚本路径，还可追加脚本参数。",
             "variant": "caption", "tone": "muted"},
        ]},
    ]}
    plugin.open_ui(
        "执行脚本帮助", body, id=HELP_ID,
        width=560, height=460, resizable=True, scrollable=True, focus=True,
        footer={"actions": [
            {"type": "button", "text": "关闭", "close": True, "tabFocus": False},
        ]},
    )


def open_script_form(plugin, mode, item=None):
    """执行脚本专用表单：左右两栏，布局对齐同类「执行脚本（文件）」编辑器。"""
    it = item or {}
    token = new_id("f")
    FORM_STATE[token] = {"mode": mode, "item": it}

    # 自定义脚本类型参数：只有选「自定义」时才显示，与同类工具一致，窗口保持紧凑
    custom_visible = str(it.get("scriptType", "CMD_K")) == "CUSTOM"
    custom = {"type": "section", "id": "sc_custom", "title": "自定义脚本类型",
              "note": "仅当脚本类型选「自定义」时填写", "visible": custom_visible,
              "children": [
                  {"type": "input", "id": "sc_ext", "label": "扩展名",
                   "value": it.get("ext", ".txt"), "placeholder": "如 .vbs / .py", "live": True},
                  {"type": "input", "id": "sc_runner", "label": "使用指定软件",
                   "value": it.get("runner", ""), "placeholder": "如 cscript.exe；留空则按文件关联执行",
                   "live": True},
                  {"type": "input", "id": "sc_argtpl", "label": "命令行参数模板（%FILE%）",
                   "value": it.get("argTemplate", "%FILE%"), "placeholder": "%FILE% 代表临时脚本路径",
                   "live": True},
                  {"type": "input", "id": "sc_params", "label": "脚本参数",
                   "value": it.get("params", ""), "placeholder": "追加到命令行", "live": True},
              ]}

    def field(label, control):
        """左标签 + 拉满剩余宽度的控件，比 settingRow 更容易填满整行。"""
        return {"type": "row", "spacing": 8, "children": [
            {"type": "text", "text": label, "variant": "body"},
            dict(control, fill=True),
        ]}

    left = {
        "type": "split", "orientation": "vertical", "ratio": 0.55, "fill": True,
        "first": {
            "type": "textarea", "id": "sc_content", "label": "脚本内容",
            "value": it.get("script", ""), "mono": True, "live": True, "fill": True,
            "placeholder": "直接写脚本代码；CMD 类型多行会用 & 拼成一行",
        },
        "second": {
            "type": "column", "spacing": 8, "children": [
                field("脚本类型", {
                    "type": "choice", "id": "sc_type", "live": True,
                    "value": it.get("scriptType", "CMD_K"),
                    "options": [{"value": v, "title": t} for v, t in SCRIPT_TYPES]}),
                field("文件编码", {
                    "type": "choice", "id": "sc_encoding",
                    "value": it.get("encoding", "default"),
                    "options": [{"value": v, "title": t} for v, t in SCRIPT_ENCODINGS]}),
                field("工作目录", {
                    "type": "input", "id": "sc_workdir",
                    "value": it.get("workdir", ""), "live": True,
                    "placeholder": "留空则用桌面"}),
                {"type": "checkbox", "id": "sc_admin", "label": "用管理员身份运行",
                 "value": bool(it.get("admin", False))},
                {"type": "text",
                 "text": "脚本内容自动写入临时文件后执行。除 CMD 命令外，其他文件请确保系统能运行该文件或指定执行软件。",
                 "variant": "caption", "tone": "muted"},
            ]
        },
    }
    right = {
        "type": "column", "spacing": 8, "children": [
            {"type": "image", "id": "sc_icon_preview",
             "source": _icon_preview_source(it.get("icon", "")),
             "fit": "contain", "width": 96, "height": 96},
            # 宿主 image 组件不支持点击，之前用负间距(-96)把透明按钮叠在图标上，
            # 会让 RowLayout 布局计算异常、整张表单构建失败而弹不出来。
            # 改成图标下方的普通按钮，点它同样能直接换图标。
            {"type": "button", "id": "sc_iconpick", "text": "更换图标",
             "variant": "subtle", "tooltip": "点击更换图标", "tabFocus": False},
            {"type": "input", "id": "sc_icon", "value": str(it.get("icon", "") or "ph:terminal"),
             "live": True, "visible": False},
            {"type": "input", "id": "sc_name", "label": "标题",
             "value": it.get("name", ""), "placeholder": "磁贴上显示的名字", "live": True},
            {"type": "input", "id": "sc_desc", "label": "功能/用途说明",
             "value": it.get("desc", ""), "placeholder": "写清楚这脚本干什么", "live": True},
        ]
    }

    result = plugin.open_ui(
        "编辑脚本" if mode == "edit_script" else "执行脚本",
        {"type": "column", "spacing": 8, "children": [
            {"type": "row", "spacing": 10, "children": [left, right]},
            custom,
        ]},
        id=FORM_ID, width=560, height=320, resizable=True, focus=True,
        scrollable=True, padding=10,
        footer={"actions": [
            {"type": "button", "id": "sc_help", "text": "查看帮助",
             "variant": "subtle", "tabFocus": False},
            {"type": "button", "id": "form_save__" + token, "text": "保存",
             "variant": "primary", "tabFocus": False},
            {"type": "button", "id": "form_cancel__" + token, "text": "取消",
             "close": True, "tabFocus": False},
        ]},
    )
    log("script form open result=%r" % (result,))


def add_script(plugin):
    open_script_form(plugin, "add_script")


# 常用搜索引擎预设：(键, 名称, 带 {q} 占位符的网址模板)
SEARCH_PRESETS = [
    ("bilibili", "搜哔哩", "https://search.bilibili.com/all?keyword={q}"),
    ("baidu", "百度搜索", "https://www.baidu.com/s?wd={q}"),
    ("google", "搜谷歌", "https://www.google.com/search?q={q}"),
    ("bing", "搜必应", "https://www.bing.com/search?q={q}"),
    ("youtube", "搜YouTube", "https://www.youtube.com/results?search_query={q}"),
    ("douyin", "抖音搜索", "https://www.douyin.com/search/{q}"),
    ("zhihu", "知乎搜索", "https://www.zhihu.com/search?type=content&q={q}"),
    ("github", "搜GitHub", "https://github.com/search?q={q}"),
    ("custom", "自定义", ""),
]


def add_search(plugin):
    """添加搜索磁贴：选常用引擎自动填好，或自己改网址；{q} 代表关键词。"""
    first = SEARCH_PRESETS[0]
    _open_quick_form(plugin, "添加网址搜索", [
        {"type": "choice", "id": "as_preset", "label": "常用引擎", "value": first[0],
         "live": True,
         "options": [{"value": k, "title": n} for k, n, _ in SEARCH_PRESETS]},
        {"type": "input", "id": "as_name", "label": "名称", "value": first[1],
         "placeholder": "磁贴上显示的名字", "live": True},
        {"type": "input", "id": "as_url", "label": "搜索网址", "value": first[2],
         "placeholder": "网址里用 {q} 代表关键词", "live": True},
        {"type": "text", "text": "说明：{q} 是关键词占位符。点击磁贴后输入关键词，按 Enter 即可搜索；选「常用引擎」会自动填好，也可自行修改网址。",
         "variant": "caption", "tone": "muted"},
    ], {"mode": "add_search"}, height=400)


def on_drop_shell(plugin, items):
    """拖入 Shell 虚拟项（此电脑/回收站等）：整条字段原样保存，图标用已导出的 ico。"""
    fields = []
    for raw in items or []:
        name = str(raw.get("name") or "").strip()
        parsing = str(raw.get("value") or raw.get("shellParsing") or "").strip()
        if not name or not parsing:
            continue
        fields.append({
            "name": name,
            "kind": "shell",
            "value": parsing,
            "icon": raw.get("icon") or "ph:folder",
            "iconPath": raw.get("iconPath") or parsing,   # 虚拟项用解析名（::{GUID}/shell:）取真实图标
            "shellParsing": parsing,
        })
    if not fields:
        return
    append_items(plugin, fields)          # 内部走 reload_ui，不重置窗口尺寸
    notice(plugin, "已拖入 %d 项" % len(fields))


def on_drop_files(plugin, paths):
    """从桌面/资源管理器拖入文件和文件夹：整条路径原样保存，图标用系统真实图标。

    iconPath 指向真实路径，启动器绘制时取该路径的 Shell 图标；name 取文件名原样显示。
    文件夹/程序都可单击打开，和删除入口与手动添加完全一致。
    """
    fields = []
    for raw in paths or []:
        path = str(raw or "").strip().strip('"')
        if not path or not os.path.exists(path):
            log("drop ignored (not found): %s" % path[:120])
            continue
        is_dir = os.path.isdir(path)
        name = os.path.basename(path.rstrip("\\/")) or path
        fields.append({
            "name": name,
            "kind": "folder" if is_dir else "app",
            "value": path,
            "icon": "ph:folder" if is_dir else "",
            "iconPath": path,   # 真实图标来源；绘制时按此取系统图标
        })
    if not fields:
        return
    append_items(plugin, fields)          # 内部走 reload_ui，不重置窗口尺寸
    notice(plugin, "已拖入 %d 项" % len(fields))


# ---------------- 自绘启动器 ----------------

LAUNCHER = None


def _on_tab(cid):
    try:
        data = load_data(PLUGIN)
        data["current"] = cid
        save_data(PLUGIN, data)
    except Exception as e:
        log("on_tab failed: %r" % (e,))


PLUGIN = None


def on_reorder(plugin, cat_id, ids):
    """磁贴拖拽排序后保存顺序；只改数据，不动窗口尺寸。"""
    data = load_data(plugin)
    data.setdefault("orders", {})[cat_id] = list(ids)
    save_data(plugin, data)


def _hooks(plugin):
    s = plugin.settings
    def dock_on():
        return str(s.get("dockEdge", "auto") or "auto") != "off"
    return {
        "log": log,
        "get_data": lambda: load_data(plugin),
        "launch": lambda item: run_item(plugin, item),
        "manage": lambda: open_manage(plugin),
        "open_settings": lambda: open_settings_ui(plugin),
        "refresh": lambda: reload_ui(plugin),
        "on_reorder": lambda cid, ids: on_reorder(plugin, cid, ids),
        "drop_files": lambda paths: on_drop_files(plugin, paths),
        "drop_shell": lambda items: on_drop_shell(plugin, items),
        "data_dir": plugin.data_dir or winshun.data_dir(),
        # 右键「添加」4 项
        "edit_item": lambda item: edit_item(plugin, item),
        "rename_item": lambda item: rename_item(plugin, item),
        "rename_category": lambda ref: rename_category(plugin, ref),
        "rename_apply": lambda ref, name, is_cat: rename_apply(plugin, ref, name, is_cat),
        "delete_item": lambda item: delete_item(plugin, item),
        "delete_category": lambda ref: delete_category(plugin, ref),
        "edit_category": lambda ref: edit_category(plugin, ref),
        "add_category": lambda: add_category(plugin),
        "add_action": lambda: add_action(plugin),
        "add_shortcut": lambda: add_shortcut(plugin),
        "add_script": lambda: add_script(plugin),
        "add_search": lambda: add_search(plugin),
        "newitem": lambda: open_item_form(plugin, "newitem",
                                          (load_data(plugin).get("current") or load_data(plugin)["categories"][0]["id"])),
        "on_tab": _on_tab,
        "get_window": lambda: load_window(plugin),
        "save_window": lambda x, y, w, h, mode, edge: save_window(plugin, x, y, w, h, mode, edge),
        "on_top_changed": lambda v: plugin.update_settings({"alwaysOnTop": bool(v)}),
        "on_dock_changed": lambda v: plugin.update_settings({"dockEdge": "auto" if v else "off"}),
        "columns": columns(plugin),
        "iconGap": icon_gap(plugin),
        "iconSize": icon_size(plugin),
        "nameSize": name_size(plugin),
        "alpha": s.get("panelAlpha", 92),
        "tileAlpha": tile_alpha(plugin),
        "panelCorner": panel_corner(plugin),
        "topmost": bool(s.get("alwaysOnTop", False)),
        "dock_on": dock_on(),
    }


def ensure_launcher(plugin):
    global LAUNCHER, PLUGIN
    PLUGIN = plugin
    launcher_win._hk_log.fn = log   # 快捷键录制/发出辅助函数复用主日志
    if LAUNCHER is None:
        LAUNCHER = launcher_win.Launcher(plugin, _hooks(plugin))
        LAUNCHER.start()
    return LAUNCHER


def open_panel(plugin):
    """显示启动器（兼容旧调用点）。"""
    l = ensure_launcher(plugin)
    l.show()
    return {"open": True}


def refresh_ui(plugin):
    """重排尺寸 + 重绘，仅在用户主动「刷新」或列数变化时用。"""
    if LAUNCHER is not None:
        LAUNCHER.refresh()
    try:
        plugin.update_ui(id=MANAGE_ID, body=build_manage_body(load_data(plugin), plugin))
    except Exception as e:
        log("refresh manage skipped: %r" % (e,))


def reload_ui(plugin):
    """增删条目后只更新数据+重绘，不重置用户手动调好的窗口尺寸。"""
    if LAUNCHER is not None:
        LAUNCHER.reload()
    try:
        plugin.update_ui(id=MANAGE_ID, body=build_manage_body(load_data(plugin), plugin))
    except Exception:
        pass


# ---------------- 协议回调 ----------------

import time as _time


def on_initialized(plugin):
    # 清理上次运行残留的临时脚本（超过一天），避免明文脚本堆积
    try:
        cleanup_old_scripts(plugin)
    except Exception as e:
        log("cleanup scripts failed: %r" % (e,))
    # 先用本地样式记忆校正宿主下发的值，再创建 launcher，确保启动即用户设定值
    try:
        restore_style(plugin)
    except Exception as e:
        log("restore style on init failed: %r" % (e,))
    log("initialized caps=%r settings=%r dataDir=%r" % (
        plugin.capabilities, plugin.settings, plugin.data_dir))
    try:
        l = ensure_launcher(plugin)
        if not plugin.settings.get("autoOpen", True):
            l.hide()
        log("launcher ready autoOpen=%s" % plugin.settings.get("autoOpen", True))
    except Exception as e:
        log("launcher init failed: %r" % (e,))


def on_show_settings(plugin):
    # 插件卡片右上角的「设置」按钮：直接弹出带滑块的插件设置窗，
    # 而不是只把面板打开（面板本来常驻，那样看起来像“没起作用”）。
    open_settings_ui(plugin)


def on_ui_event(event, plugin):
    typ = event.get("type")
    cid = event.get("id") or ""
    values = event.get("values") or {}
    # 设置窗控件变化统一记入缓存：宿主 click 的 values 快照不会带上 update_ui 的新值，
    # 连续步进和保存都必须读这里，而不是读事件快照。
    if cid in SETTINGS_UI_VALUES:
        raw = event.get("value")
        if raw is None:
            raw = values.get(cid, "")
        SETTINGS_UI_VALUES[cid] = str(raw)
    # 搜索框回车：Win顺 对输入框回车发 submit，id 是输入框 sb_q 而非确认按钮。
    # 这里等价转成一次「确认」点击，复用同一条提交/关闭链路；其它表单不受影响。
    if typ == "submit" and (cid == "sb_q" or "sb_q" in values):
        vv = dict(values)
        if not str(vv.get("sb_q", "")).strip():
            vv["sb_q"] = event.get("value", "")
        for tok, st in list(FORM_STATE.items()):
            if st.get("mode") == "search":
                try:
                    handle_click(plugin, "form_save__" + tok, vv)
                except Exception as e:
                    log("search submit failed: %r" % (e,))
                return
    if typ in ("click", "submit", "chromeAction"):
        try:
            handle_click(plugin, cid, values)
        except Exception as e:
            log("ui event failed: %r" % (e,))
    elif typ == "change" and cid == "sc_type":
        # 执行脚本：选「自定义脚本类型」才显示那组参数，其余类型隐藏，保持窗口紧凑
        try:
            key = event.get("value")
            if key is None:
                key = values.get(cid, "")
            plugin.update_ui(id=FORM_ID,
                             patch={"sc_custom": {"visible": str(key) == "CUSTOM"}})
        except Exception as e:
            log("script type patch failed: %r" % (e,))
    elif typ == "change" and cid == "as_preset":
        # 添加搜索：选常用引擎后，名称和网址都要跟着变。
        # 宿主 UI 改输入框的值必须用 update_ui(values=...)，ui_patch 改的是节点属性。
        try:
            key = event.get("value")
            if key is None:
                key = values.get("as_preset", "")
            key = str(key)
            pre = next((p for p in SEARCH_PRESETS if p[0] == key), None)
            if pre:
                plugin.update_ui(id=FORM_ID,
                                 values={"as_name": pre[1], "as_url": pre[2]})
        except Exception as e:
            log("search preset patch failed: %r" % (e,))
    elif typ == "change" and cid == "f_iconfile":
        # 手动填图片路径时同步写回「图标」输入框；点「选择图片」按钮时由按钮回调写入。
        # 常用图标走图标选择器按钮（f_iconpickbtn），不在这里处理。
        try:
            val = event.get("value")
            if val is None:
                val = values.get(cid, "")
            val = str(val or "").strip()
            if val:
                plugin.update_ui(id=FORM_ID, values={"f_icon": "img:" + val})
        except Exception as e:
            log("icon file patch failed: %r" % (e,))
    elif typ == "change" and cid in ("s_gap", "s_icon", "s_name", "s_alpha", "s_tilealpha", "s_corner"):
        # 拖动滑块/改步进输入框即时预览：只改面板显示，不写设置（点保存才持久化）
        try:
            if LAUNCHER is not None:
                val = int(float(SETTINGS_UI_VALUES.get(cid, event.get("value", 0)) or 0))
                if cid == "s_gap":
                    LAUNCHER.set_style(gap=val)
                elif cid == "s_icon":
                    LAUNCHER.set_style(icon=val)
                elif cid == "s_name":
                    LAUNCHER.set_style(name=val)
                elif cid == "s_tilealpha":
                    LAUNCHER.set_tile_alpha(val)
                elif cid == "s_corner":
                    LAUNCHER.set_corner(val)
                else:  # s_alpha：面板透明度百分比 0-100，set_alpha 内部换算成 Win32 alpha
                    LAUNCHER.set_alpha(val)
        except Exception as e:
            log("slider preview failed: %r" % (e,))
    elif typ == "tab":
        cur = event.get("value") or event.get("tab") or cid
        if cur:
            data = load_data(plugin)
            if find_cat(data, cur):
                data["current"] = cur
                save_data(plugin, data)
    elif typ == "close":
        # 设置窗关闭：恢复面板的正常自动收起规则（打开期间曾被暂停）。
        if cid == SETTINGS_ID and LAUNCHER is not None:
            try:
                LAUNCHER.set_settings_open(False)
            except Exception as e:
                log("set_settings_open(False) failed: %r" % (e,))
        if cid == SETTINGS_ID and LAUNCHER is not None:
            # 取消/直接关窗：滑块预览过但没保存，把面板还原到已保存的设置值
            try:
                want_g = icon_gap(plugin)
                want_i = icon_size(plugin)
                want_n = name_size(plugin)
                if (want_g != LAUNCHER.icon_gap or want_i != LAUNCHER.icon_size or
                        want_n != LAUNCHER.name_size):
                    LAUNCHER.set_style(gap=want_g, icon=want_i, name=want_n)
                # 透明度也预览过：还原到已保存值（百分比口径）
                LAUNCHER.set_alpha(alpha_pct(plugin))
                LAUNCHER.set_tile_alpha(tile_alpha(plugin))
                LAUNCHER.set_corner(panel_corner(plugin))
            except Exception as e:
                log("slider revert failed: %r" % (e,))
        if cid == SETTINGS_ID:
            SETTINGS_UI_VALUES.clear()
        FORM_STATE.pop(cid, None)


def handle_click(plugin, cid, values):
    if not cid:
        return
    # 步进控件 −/+ 按钮：读输入框当前值 → ±步进 → 钳制 → 写回输入框 + 即时预览。
    # 不写 plugin.settings（点保存才持久化），与滑块预览行为一致。
    if cid.endswith("_dec") or cid.endswith("_inc"):
        base = cid.rsplit("_", 1)[0]
        if base in STEPPERS:
            lo, hi, step = STEPPERS[base]
            vv = values or {}
            raw = SETTINGS_UI_VALUES.get(base, vv.get(base, 0))
            try:
                cur = int(float(raw or 0))
            except (TypeError, ValueError):
                cur = 0
            if cur <= 0:   # 输入框空/0：给个合理起点再加减
                cur = {"s_gap": icon_gap, "s_icon": icon_size,
                       "s_name": name_size, "s_corner": panel_corner}[base](plugin)
            new = cur + (step if cid.endswith("_inc") else -step)
            new = max(lo, min(hi, new))
            SETTINGS_UI_VALUES[base] = str(new)
            try:
                plugin.update_ui(id=SETTINGS_ID, values={base: str(new)})
            except Exception as e:
                log("stepper writeback failed: %r" % (e,))
            try:
                if LAUNCHER is not None:
                    if base == "s_gap":
                        LAUNCHER.set_style(gap=new)
                    elif base == "s_icon":
                        LAUNCHER.set_style(icon=new)
                    elif base == "s_corner":
                        LAUNCHER.set_corner(new)
                    else:
                        LAUNCHER.set_style(name=new)
            except Exception as e:
                log("stepper preview failed: %r" % (e,))
            return
    if cid == "settings_save":
        # 宿主 click 的 values 可能还是打开窗口时的旧快照，以缓存覆盖后再保存
        merged = dict(values or {})
        merged.update(SETTINGS_UI_VALUES)
        save_settings_ui(plugin, merged)
        return
    if cid == "refresh":
        reload_ui(plugin)
        return
    if cid == "newcat":
        open_cat_form(plugin, "newcat")
        return
    if cid == "f_iconpickbtn":
        # 图标选择器必须放到后台线程弹：on_ui_event 回调跑在 serve() 线程，
        # 宿主会一直等回调返回（界面转圈）；模态循环阻塞此线程会与宿主互锁。
        # 后台线程选中后再调 update_ui 写回（SDK 的 tool() 支持跨线程调用）。
        cur = str((values or {}).get("f_icon", "") or "").strip()
        alpha = plugin.settings.get("panelAlpha", 92)
        def _pick_worker():
            try:
                # 打开前先刷新：把之前用「选择本地图标」归档的新图并入图标库
                refresh_icon_presets()
                picked = icon_grid.pick_icon(ICON_PRESETS, cur, alpha=alpha,
                                             local_saver=_archive_local_icon,
                                             deleter=delete_icon)
                if picked:
                    plugin.update_ui(id=FORM_ID, values={"f_icon": picked})
            except Exception as e:
                log("icon grid pick failed: %r" % (e,))
        threading.Thread(target=_pick_worker, daemon=True).start()
        return
    if cid == "aa_pick":
        # 运行程序：选本机可执行文件。对话框放后台线程，避免阻塞宿主 UI 回调。
        def _program_worker():
            try:
                flt = ("程序 (*.exe;*.bat;*.cmd;*.com;*.msi;*.scr;*.pif;*.lnk)\0"
                       "*.exe;*.bat;*.cmd;*.com;*.msi;*.scr;*.pif;*.lnk\0"
                       "快捷方式 (*.lnk)\0*.lnk\0所有文件\0*.*\0\0")
                # Windows 桌面是「用户桌面 + 公共桌面」的合并视图，但文件对话框
                # 一次只能打开一个目录。默认落到程序快捷方式更多的那个桌面，
                # 否则像 Chrome / WorkBuddy / 同花顺这些都在公共桌面的程序全看不到。
                exts = (".lnk", ".exe", ".bat", ".cmd", ".com", ".msi", ".scr", ".pif")
                user_desktop = os.path.join(
                    os.environ.get("USERPROFILE") or os.path.expanduser("~"), "Desktop")
                public_desktop = os.path.join(
                    os.environ.get("PUBLIC") or r"C:\Users\Public", "Desktop")

                def _prog_count(d):
                    try:
                        return sum(1 for n in os.listdir(d) if n.lower().endswith(exts))
                    except Exception:
                        return -1

                uc, pc = _prog_count(user_desktop), _prog_count(public_desktop)
                initial = public_desktop if pc > uc else user_desktop
                # 预填目标目录里第一个真实存在的文件路径，强制对话框跳到该目录
                # （只设 initial_dir 会被「上次目录」覆盖；预填目录路径又会触发
                #  FNERR_INVALIDFILENAME，必须是一个真实文件的完整路径）。
                prefill = ""
                try:
                    for _n in sorted(os.listdir(initial)):
                        if _n.lower().endswith(exts):
                            _p = os.path.join(initial, _n)
                            if os.path.isfile(_p):
                                prefill = _p
                                break
                except Exception:
                    pass
                path = launcher_win.pick_file(title="选择程序", flt=flt,
                                              initial_dir=initial, prefill=prefill)
                if not path:
                    return
                path = str(path).strip().strip('"')
                name = os.path.basename(path.rstrip("\\/")) or path
                # 名称自动填文件名（去掉扩展名更干净），路径原样保留
                stem = os.path.splitext(name)[0] or name
                plugin.update_ui(id=FORM_ID, values={
                    "aa_cmd": path, "aa_name": stem})
            except Exception as e:
                log("program pick failed: %r" % (e,))
        threading.Thread(target=_program_worker, daemon=True).start()
        return
    if cid == "f_iconpickfile":
        # 自定义图片：原生对话框同样放后台线程，避免阻塞宿主 UI 回调
        def _file_worker():
            try:
                flt = ("图片 (*.png;*.jpg;*.jpeg;*.gif;*.bmp;*.ico)\0"
                       "*.png;*.jpg;*.jpeg;*.gif;*.bmp;*.ico\0所有文件\0*.*\0\0")
                path = launcher_win.pick_file(title="选择图片", flt=flt)
                if path:
                    path = str(path).strip().strip('"')
                    # 复制一份进用户图标库：以后打开图标选择器能直接再选，原图删了也不影响。
                    saved = _archive_local_icon(path)
                    if saved:
                        refresh_icon_presets()
                        # 表单里也用副本路径，避免原图挪走后磁贴图标失效
                        icon_path = saved
                    else:
                        # 归档失败（如格式不支持）仍按原路径用，保证基本功能不受影响
                        icon_path = path
                    plugin.update_ui(id=FORM_ID, values={
                        "f_iconfile": icon_path, "f_icon": "img:" + icon_path})
            except Exception as e:
                log("icon file pick failed: %r" % (e,))
        threading.Thread(target=_file_worker, daemon=True).start()
        return
    if cid == "sc_iconpick":
        # 脚本表单右侧图标：点图标方块直接换图标，同样放后台线程弹选择器。
        cur = str((values or {}).get("sc_icon", "") or "").strip()
        alpha = plugin.settings.get("panelAlpha", 92)
        def _script_icon_worker():
            try:
                # 打开前先刷新：把之前用「选择本地图标」归档的新图并入图标库
                refresh_icon_presets()
                picked = icon_grid.pick_icon(ICON_PRESETS, cur, alpha=alpha,
                                             local_saver=_archive_local_icon,
                                             deleter=delete_icon)
                if picked:
                    plugin.update_ui(id=FORM_ID, values={"sc_icon": picked}, patch={
                        "sc_icon_preview": {"source": _icon_preview_source(picked)}})
            except Exception as e:
                log("script icon pick failed: %r" % (e,))
        threading.Thread(target=_script_icon_worker, daemon=True).start()
        return
    if cid == "sc_help":
        open_script_help(plugin)
        return
    if cid.startswith("form_save__"):
        token = cid.split("__", 1)[1]
        st = FORM_STATE.pop(token, None)
        if not st:
            return
        save_form(plugin, st, values or {})
        try:
            plugin.close_ui(id=FORM_ID)
        except Exception:
            pass
        reload_ui(plugin)
        return
    if cid.startswith("form_cancel__"):
        FORM_STATE.pop(cid.split("__", 1)[1], None)
        return

    data = load_data(plugin)
    if cid.startswith("edit__"):
        _, item = find_item(data, cid.split("__", 1)[1])
        if item:
            open_item_form(plugin, "edititem", "", item)
    elif cid.startswith("del__"):
        cat, item = find_item(data, cid.split("__", 1)[1])
        if cat and item:
            cat["items"] = [x for x in cat["items"] if x.get("id") != item["id"]]
            save_data(plugin, data)
            reload_ui(plugin)
    elif cid.startswith("newitem__"):
        open_item_form(plugin, "newitem", cid.split("__", 1)[1])
    elif cid.startswith("rcat__"):
        cat = find_cat(data, cid.split("__", 1)[1])
        if cat:
            open_cat_form(plugin, "renamecat", cat)
    elif cid.startswith("delcat__"):
        cid2 = cid.split("__", 1)[1]
        if len(data["categories"]) <= 1:
            plugin.ui_notice("至少保留一个分类", tone="warn", id=MANAGE_ID)
            return
        data["categories"] = [c for c in data["categories"] if c.get("id") != cid2]
        if data.get("current") == cid2 or not find_cat(data, data.get("current", "")):
            data["current"] = data["categories"][0]["id"]
        save_data(plugin, data)
        reload_ui(plugin)


def save_form(plugin, st, values):
    data = load_data(plugin)
    mode = st.get("mode")
    if mode == "search":
        q = str(values.get("sb_q", "")).strip()
        if q:
            template = st.get("template", "")
            enc = quote(q)
            url = template.replace("{q}", enc) if "{q}" in template else template + enc
            r = plugin.tool("open_url", url=url)
            if isinstance(r, dict) and r.get("error"):
                log("search open_url failed: %r" % (r["error"],))
        return
    if mode in ("newitem", "edititem"):
        name = str(values.get("f_name", "")).strip()
        value = str(values.get("f_value", "")).strip()
        icon = str(values.get("f_icon", "")).strip()
        kind = str(values.get("f_kind", "app"))
        # hotkey 磁贴不在可新建的 KINDS 下拉里，但编辑时必须保留其类型，
        # 否则改图标/名称后会被强制改成 app，value 变成程序路径，点击就坏了。
        if kind not in KINDS and kind != "hotkey":
            kind = "app"
        fields = {"name": name or "(未命名)", "value": value, "kind": kind, "icon": icon}
        if mode == "edititem":
            _, item = find_item(data, (st.get("item") or {}).get("id", ""))
            if not item:
                return
            item.update(fields)
            # 拖入条目靠 iconPath 显示真实图标：编辑后同步到新路径，避免图标错位
            if item.get("iconPath"):
                item["iconPath"] = value
        else:
            cat = find_cat(data, st.get("cat")) or data["categories"][0]
            cat.setdefault("items", []).append(dict(id=new_id("it"), **fields))
    elif mode in ("newcat", "renamecat"):
        name = str(values.get("f_catname", "")).strip()
        if not name:
            return
        icon = str(values.get("f_icon", "")).strip()
        if mode == "renamecat":
            cat = find_cat(data, st.get("cat"))
            if cat:
                cat["name"] = name
                cat["icon"] = icon
        else:
            cid = new_id("cat")
            data["categories"].append({"id": cid, "name": name, "icon": icon, "items": []})
            # 主界面恒为初始面板，新建收藏夹不切换整屏（收藏夹只走弹层查看）
    elif mode in ("renameitem", "renamecatlight"):
        # 右键「重命名」轻量表单：只改名称，其它字段一律不碰
        name = str(values.get("rn_name", "")).strip()
        if not name:
            return
        ref = st.get("ref") or {}
        if mode == "renameitem":
            _, item = find_item(data, ref.get("id", ""))
            if item:
                item["name"] = name
        else:
            cat = find_cat(data, ref.get("_cat") or ref.get("id", ""))
            if cat:
                cat["name"] = name
    elif mode == "add_action":
        cmd = str(values.get("aa_cmd", "")).strip().strip('"')
        if cmd:
            name = str(values.get("aa_name", "")).strip() or (
                os.path.splitext(os.path.basename(cmd.rstrip("\\/")))[0] or cmd[:12])
            # 走 app 类型 + iconPath：和拖入文件一致，单击用 run_line 启动，
            # 磁贴显示程序原本的系统图标（用户若另选图标，img:/ic: 仍优先）。
            append_items(plugin, [{"name": name, "kind": "app",
                                   "value": cmd, "icon": "",
                                   "iconPath": cmd}], do_refresh=False)
        return
    elif mode in ("add_script", "edit_script"):
        fields = {
            "kind": "script",
            "name": str(values.get("sc_name", "")).strip() or "脚本",
            "desc": str(values.get("sc_desc", "")).strip(),
            "script": str(values.get("sc_content", "")),
            "scriptType": str(values.get("sc_type", "CMD_K") or "CMD_K"),
            "encoding": str(values.get("sc_encoding", "default") or "default"),
            "workdir": str(values.get("sc_workdir", "")).strip(),
            "admin": _as_bool(values.get("sc_admin", False)),
            "ext": str(values.get("sc_ext", "")).strip() or ".txt",
            "runner": str(values.get("sc_runner", "")).strip(),
            "argTemplate": str(values.get("sc_argtpl", "%FILE%") or "%FILE%"),
            "params": str(values.get("sc_params", "")).strip(),
            "icon": str(values.get("sc_icon", "") or
                        (st.get("item") or {}).get("icon", "") or "ph:terminal"),
        }
        if mode == "edit_script":
            _, item = find_item(data, (st.get("item") or {}).get("id", ""))
            if item:
                item.update(fields)
                save_data(plugin, data)
        else:
            append_items(plugin, [fields], do_refresh=False)
        return
    elif mode == "add_search":
        url = str(values.get("as_url", "")).strip()
        if url:
            if "{q}" not in url:
                url = url + "{q}"
            name = str(values.get("as_name", "")).strip() or "搜索"
            append_items(plugin, [{"name": name, "kind": "search",
                                   "value": url, "icon": "ph:search"}], do_refresh=False)
        return
    save_data(plugin, data)


def on_settings(settings, plugin):
    """设置窗口改动的回调。

    注意：面板自己点置顶图标也会 update_settings -> 回调到这里。
    这里绝不能无条件 refresh()，否则会把用户手调过的窗口尺寸重置回
    _layout_size()；也不能用 settings 里的旧值反向 set_topmost，
    否则刚点掉的置顶会被立刻设回去。
    """
    # 宿主重启/重载可能下发默认样式：先用本地记忆纠正，避免字号被冲回默认
    try:
        restore_style(plugin, settings)
    except Exception as e:
        log("restore style on settings failed: %r" % (e,))
    try:
        if LAUNCHER is not None:
            # 以 plugin.settings 为权威来源：回调的 settings 参数可能只是被改字段的增量，
            # 直接读它会把没带的字段（如 panelAlpha）误当作默认值重置。
            s = plugin.settings if plugin.settings is not None else settings

            # 任何设置变化都只重绘内容，绝不改窗口尺寸。
            # 大框尺寸只认用户手动拖拽（WM_NCHITTEST / 拖动），设置项一律不碰。
            want_cols = columns(plugin)
            want_gap = icon_gap(plugin)
            want_icon = icon_size(plugin)
            want_name = name_size(plugin)
            cols_changed = want_cols != LAUNCHER.columns
            style_changed = (want_gap != LAUNCHER.icon_gap or
                             want_icon != LAUNCHER.icon_size or
                             want_name != LAUNCHER.name_size)
            if cols_changed:
                LAUNCHER.columns = want_cols
            LAUNCHER.set_alpha(s.get("panelAlpha", 92))
            want_tilealpha = tile_alpha(plugin)
            if want_tilealpha != LAUNCHER.tile_alpha_pct:
                LAUNCHER.set_tile_alpha(want_tilealpha)
            want_corner = panel_corner(plugin)
            if want_corner != LAUNCHER.base_corner:
                LAUNCHER.set_corner(want_corner)
            if style_changed:
                # 间距/图标/文字大小变化：重建字体 + 重绘，窗口尺寸保持不变
                LAUNCHER.set_style(gap=want_gap, icon=want_icon, name=want_name)
            else:
                # 列数 / 透明度变化：只重绘，不碰尺寸
                LAUNCHER.redraw()

            # 置顶：面板自己 1.5 秒内刚切过就跳过，避免回环用旧值覆盖
            want_top = bool(s.get("alwaysOnTop", False))
            if _time.time() - getattr(LAUNCHER, "_self_top_at", 0.0) >= 1.5:
                if want_top != LAUNCHER.topmost:
                    LAUNCHER.set_topmost(want_top)

            # 贴边：只在状态真的变化时应用
            want_dock = str(s.get("dockEdge", "auto") or "auto") != "off"
            if want_dock != LAUNCHER.dock_on:
                LAUNCHER.set_dock(want_dock)
                if not want_dock and LAUNCHER.mode == "docked":
                    LAUNCHER._leave_dock()
        # 不能调 refresh_ui()：它内部会 LAUNCHER.refresh() 重置窗口尺寸
    except Exception as e:
        log("settings refresh failed: %r" % (e,))


def on_shutdown(plugin):
    try:
        if LAUNCHER is not None:
            LAUNCHER.quit()
    except Exception:
        pass
    try:
        plugin.close_ui(all_windows=True)
    except Exception:
        pass


def on_query(q, plugin):
    return [winshun.item("open", "打开捷径面板", "回车打开图标磁贴启动器",
                         icon="ph:app-window", data=q.text)]


def on_action(a, plugin):
    open_panel(plugin)
    return [winshun.hide()]


winshun.serve(
    on_query,
    on_action=on_action,
    on_initialized=on_initialized,
    on_show_settings=on_show_settings,
    on_ui_event=on_ui_event,
    on_settings=on_settings,
    on_shutdown=on_shutdown,
    name="lanke.shortcut-panel",
)
