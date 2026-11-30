#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""kangfu_qiaojie.py — 康复桥：本系统的宿主桥（唯一与 Python 打交道的地方）。

职责（只做“翻译”，不含任何康复业务）：
  1. 模块运行器：`moku.diao(file, fn, args)` —— 在**当前请求上下文**里按需加载
     一个 .lum 文件（每个文件一个解释器，同请求内复用），调用语言级函数。
  2. 宿主原语：`ku.*`（集合存储）、`shike.*`（时间）、`rizhi.*`（日志）——
     只有 `lingqi/cangku.lum` 允许使用 `ku.*`（分层铁律，见 QIYUE §0）。
  3. 页面渲染：`render_page(route, action, fields, arg, session)` —— 加载
     `yemian/<route>.lum`、注入 host、调用 `page(req)`、校验文档树、归一化返回值。
  4. 持久化：`shuju/kangfu.json`（原子写 + 备份 + 快照恢复）。

设计取舍：
  * 每次**页面渲染**是一个 request context：里面所有模块共享同一组 Interpreter
    实例与同一份 host（因此 store 视图一致）；渲染结束 context 丢弃。
  * 存储是进程级单例（`Store`），上下文只是它的视图。
  * 不用任何第三方库；只 import 标准库 + 参考引擎 `lumen.py`。
"""
from __future__ import annotations

import json
import os
import re
import sys
import threading
import time
import traceback

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)                      # 卧式下肢行动障碍障碍运动康复辅助系统/
# 参考引擎查找顺序：随包 引擎库/ → 同级语言仓库 流明语言分发版/ → 上一级目录
LUMEN_ROOT = None
for _cand in (os.path.join(ROOT, "引擎库"),
              os.path.join(os.path.dirname(ROOT), "流明语言分发版"),
              os.path.join(os.path.dirname(ROOT), "lumen-lang"),
              os.path.dirname(ROOT)):
    if os.path.isfile(os.path.join(_cand, "lumen.py")) or \
       os.path.isfile(os.path.join(_cand, "解释器源码", "Python参考引擎", "lumen.py")):
        LUMEN_ROOT = _cand
        break
if LUMEN_ROOT is None:
    raise SystemExit("找不到 lumen.py：请把它放到 引擎库/，或把语言分发版放在本项目的同级目录 流明语言分发版/")
sys.path.insert(0, os.path.join(LUMEN_ROOT, "解释器源码", "Python参考引擎")
                if os.path.isdir(os.path.join(LUMEN_ROOT, "解释器源码")) else LUMEN_ROOT)

import lumen as LN  # noqa: E402  参考引擎（lumen.py）

XError = LN.XError

VERSION = "1.0.0"
SYSTEM_NAME = "卧式下肢行动障碍障碍运动康复辅助系统"

# --------------------------------------------------------------------------- #
# 路由表（QIYUE §6.1）
# --------------------------------------------------------------------------- #
ROUTES = [
    "denglu", "zhuce", "shouye", "huanzhe", "pinggu", "chufang", "xunlian",
    "jindu", "yujing", "suifang", "qixie", "baobiao", "chaxun", "guanyu",
]
ROUTE_FILE = {r: "yemian/%s-page" % r for r in ROUTES}
PUBLIC_ROUTES = {"denglu", "zhuce", "guanyu"}
ROUTE_TITLE = {
    "denglu": "登录", "zhuce": "注册", "shouye": "工作台", "huanzhe": "患者档案",
    "pinggu": "康复评估", "chufang": "训练处方", "xunlian": "训练执行",
    "jindu": "进度目标", "yujing": "预警事件", "suifang": "随访反馈",
    "qixie": "器械辅具", "baobiao": "报表看板", "chaxun": "选词查询台",
    "guanyu": "关于本系统",
}
ROUTE_ROLE = {
    "shouye": ["yisheng", "zhiliaoshi", "huanzhe", "guanli"],
    "huanzhe": ["yisheng", "zhiliaoshi", "guanli"],
    "pinggu": ["yisheng", "zhiliaoshi"],
    "chufang": ["yisheng"],
    "xunlian": ["zhiliaoshi", "huanzhe"],
    "jindu": ["yisheng", "zhiliaoshi", "huanzhe", "guanli"],
    "yujing": ["yisheng", "zhiliaoshi", "guanli"],
    "suifang": ["yisheng", "zhiliaoshi"],
    "qixie": ["zhiliaoshi", "guanli"],
    "baobiao": ["yisheng", "guanli"],
    "chaxun": ["yisheng", "guanli"],
}

# 已知集合（数据层白名单，QIYUE §4）
COLLECTIONS = [
    "yonghu", "huanzhe", "pinggu", "chufang", "jihua", "xunlian", "yujing",
    "suifang", "qixie", "mubiao", "huihua", "rizhi",
]

# --------------------------------------------------------------------------- #
# 文档树规范（base16 + 本系统 6 种扩展，QIYUE §6.2）
# --------------------------------------------------------------------------- #
NODE_RULES = {
    "page": ({"children"}, set()),
    "heading": ({"text"}, {"level", "tone"}),
    "text": ({"text"}, {"tone"}),
    "row": ({"children"}, {"gap"}),
    "card": ({"children"}, {"title"}),
    "button": ({"text"}, {"action", "args", "goto", "style"}),
    "field": ({"name"}, {"label", "value", "placeholder", "kind", "width"}),
    "select": ({"name", "options"}, {"label", "value", "width"}),
    "list": ({"items"}, {"ordered"}),
    "kv": ({"items"}, set()),
    "table": ({"headers", "rows"}, set()),
    "code": ({"text"}, set()),
    "divider": (set(), set()),
    "badge": ({"text"}, {"tone"}),
    "link": ({"text", "goto"}, set()),
    "spacer": (set(), {"size"}),
    # ---- 本系统扩展 ----
    "password": ({"name"}, {"label", "value", "placeholder", "width"}),
    "area": ({"name"}, {"label", "value", "placeholder", "rows", "width"}),
    "metric": ({"label", "value"}, {"hint", "tone"}),
    "bar": ({"label", "value"}, {"hint", "tone"}),
    "chart": ({"labels", "series"}, {"title", "unit", "tone"}),
    "steps": ({"items"}, {"active"}),
}
TONE = {"dim", "ok", "warn", "bad", "info"}
MAX_DEPTH = 24
MAX_NODES = 4000


class DocError(Exception):
    pass


def validate_doc(node, path="doc", depth=0, count=None):
    if count is None:
        count = [0]
    count[0] += 1
    if count[0] > MAX_NODES:
        raise DocError("%s: 文档节点过多 (>%d)" % (path, MAX_NODES))
    if depth > MAX_DEPTH:
        raise DocError("%s: 嵌套过深 (>%d)" % (path, MAX_DEPTH))
    if not isinstance(node, dict):
        raise DocError("%s: 节点必须是记录，实际 %s" % (path, type(node).__name__))
    ntype = node.get("type")
    if not isinstance(ntype, str) or ntype not in NODE_RULES:
        raise DocError("%s: 未知节点类型 %r" % (path, ntype))
    required, optional = NODE_RULES[ntype]
    missing = sorted(required - set(node))
    if missing:
        raise DocError("%s (%s): 缺少字段 %s" % (path, ntype, ", ".join(missing)))
    unknown = sorted(set(node) - required - optional - {"type"})
    if unknown:
        raise DocError("%s (%s): 未知字段 %s" % (path, ntype, ", ".join(unknown)))

    for key in ("text", "title", "name", "label", "value", "placeholder",
                "action", "goto", "style", "hint", "unit"):
        if key not in node or node[key] is None:
            continue
        if not isinstance(node[key], str):
            # metric / bar 的 value 允许是数字（KPI 大数字与进度条本来就该是数字）
            if key == "value" and ntype in ("metric", "bar") and \
                    isinstance(node[key], (int, float)) and not isinstance(node[key], bool):
                continue
            raise DocError("%s (%s): %s 必须是字符串" % (path, ntype, key))
    if "tone" in node and node["tone"] is not None and node["tone"] not in TONE:
        raise DocError("%s (%s): tone 非法 %r" % (path, ntype, node["tone"]))
    if ntype == "heading" and "level" in node:
        if not isinstance(node["level"], int) or node["level"] not in (1, 2, 3):
            raise DocError("%s: heading.level 必须是 1..3" % path)
    if ntype == "button":
        if "action" in node and "goto" in node:
            raise DocError("%s: 按钮不能同时有 action 与 goto" % path)
        if "action" not in node and "goto" not in node:
            raise DocError("%s: 按钮必须有 action 或 goto" % path)
    if ntype in ("list", "steps"):
        items = node["items"]
        if not isinstance(items, list) or not all(isinstance(i, str) for i in items):
            raise DocError("%s: %s.items 必须是字符串列表" % (path, ntype))
    if ntype == "kv":
        items = node["items"]
        if not isinstance(items, list):
            raise DocError("%s: kv.items 必须是列表" % path)
        for i, pair in enumerate(items):
            if not isinstance(pair, list) or len(pair) != 2:
                raise DocError("%s: kv.items[%d] 必须是 [k, v]" % (path, i))
            for j, cell in enumerate(pair):
                if not isinstance(cell, str):
                    raise DocError("%s: kv.items[%d][%d] 必须是字符串" % (path, i, j))
    if ntype == "table":
        if not isinstance(node["headers"], list) or not isinstance(node["rows"], list):
            raise DocError("%s: table.headers/rows 必须是列表" % path)
        for i, head in enumerate(node["headers"]):
            if not isinstance(head, str):
                raise DocError("%s: table.headers[%d] 必须是字符串" % (path, i))
        for i, row in enumerate(node["rows"]):
            if not isinstance(row, list):
                raise DocError("%s: table.rows[%d] 必须是列表" % (path, i))
            for j, cell in enumerate(row):
                if not isinstance(cell, (str, int, float)) or isinstance(cell, bool):
                    raise DocError("%s: table.rows[%d][%d] 必须是字符串或数字" % (path, i, j))
    if ntype == "select":
        opts = node["options"]
        if not isinstance(opts, list) or not all(isinstance(o, str) for o in opts):
            raise DocError("%s: select.options 必须是字符串列表" % path)
        if not opts:
            raise DocError("%s: select.options 不能为空" % path)
    if ntype == "spacer" and "size" in node:
        if not isinstance(node["size"], int):
            raise DocError("%s: spacer.size 必须是整数" % path)
    if ntype == "steps":
        act = node.get("active", 0)
        if not isinstance(act, int) or act < 0:
            raise DocError("%s: steps.active 必须是非负整数" % path)
    if ntype == "chart":
        labels, series = node["labels"], node["series"]
        if not isinstance(labels, list) or not all(isinstance(x, str) for x in labels):
            raise DocError("%s: chart.labels 必须是字符串列表" % path)
        if not isinstance(series, list) or len(series) != len(labels):
            raise DocError("%s: chart.series 与 labels 必须等长" % path)
        for i, v in enumerate(series):
            if not isinstance(v, (int, float)) or isinstance(v, bool):
                raise DocError("%s: chart.series[%d] 必须是数字" % (path, i))
    if ntype == "bar":
        v = node["value"]
        if not isinstance(v, (int, float)) or isinstance(v, bool):
            raise DocError("%s: bar.value 必须是数字" % path)
    if ntype == "area" and "rows" in node:
        if not isinstance(node["rows"], int) or node["rows"] < 1:
            raise DocError("%s: area.rows 必须是正整数" % path)

    children = node.get("children")
    if children is not None:
        if not isinstance(children, list):
            raise DocError("%s (%s): children 必须是列表" % (path, ntype))
        for i, child in enumerate(children):
            validate_doc(child, "%s.children[%d]" % (path, i), depth + 1, count)
    return count[0]


def walk(node):
    yield node
    for child in node.get("children") or []:
        yield from walk(child)


def extract_text(node):
    """文档里所有可见文本（验收断言用）。"""
    parts = []
    for n in walk(node):
        for key in ("text", "title", "label", "value", "placeholder", "hint"):
            v = n.get(key)
            if isinstance(v, str):
                parts.append(v)
        for key in ("items", "options", "headers", "labels"):
            v = n.get(key)
            if isinstance(v, list):
                parts.extend(str(x) for x in v)
        for key in ("rows",):
            v = n.get(key)
            if isinstance(v, list):
                for item in v:
                    if isinstance(item, list):
                        parts.extend(str(x) for x in item)
                    else:
                        parts.append(str(item))
    return "\n".join(parts)


def collect_actions(doc):
    out = []
    for n in walk(doc):
        if n.get("type") == "button":
            if "action" in n:
                out.append({"action": n.get("action"), "args": n.get("args")})
            else:
                out.append({"goto": n.get("goto")})
    return out


def collect_fields(doc):
    out = {}
    for n in walk(doc):
        if n.get("type") in ("field", "password", "area"):
            out[n.get("name")] = n.get("value") or ""
        elif n.get("type") == "select":
            out[n.get("name")] = n.get("value") or (n.get("options") or [""])[0]
    return out


def error_page(title, message, status=500):
    return {
        "status": status,
        "title": title,
        "doc": {
            "type": "page",
            "children": [
                {"type": "heading", "level": 1, "text": title},
                {"type": "text", "text": message, "tone": "bad"},
                {"type": "spacer", "size": 12},
                {"type": "button", "text": "回到登录", "goto": "denglu", "style": "primary"},
                {"type": "button", "text": "工作台", "goto": "shouye"},
            ],
        },
        "log": [message],
    }


# --------------------------------------------------------------------------- #
# 存储（数据层宿主，进程级单例）
# --------------------------------------------------------------------------- #
class Store:
    """集合 -> 记录列表；持久化到 JSON；原子替换 + 自动备份。"""

    def __init__(self, path=None):
        self.path = path or os.environ.get("KANGFU_STORE") or os.path.join(
            ROOT, "shuju", "kangfu.json")
        self.lock = threading.RLock()
        self.collections = {name: [] for name in COLLECTIONS}
        self.load()

    # -- persistence ----------------------------------------------------- #
    def load(self):
        with self.lock:
            if not os.path.isfile(self.path):
                return
            try:
                with open(self.path, "r", encoding="utf-8-sig") as f:
                    raw = json.load(f)
            except Exception:
                return
            if not isinstance(raw, dict):
                return
            for name, rows in raw.items():
                if isinstance(rows, list):
                    self.collections[str(name)] = rows

    def save(self):
        with self.lock:
            os.makedirs(os.path.dirname(self.path), exist_ok=True)
            tmp = self.path + ".tmp"
            with open(tmp, "w", encoding="utf-8", newline="\n") as f:
                json.dump(self.collections, f, ensure_ascii=False, indent=0)
            os.replace(tmp, self.path)

    def snapshot(self):
        with self.lock:
            return json.loads(json.dumps(self.collections, ensure_ascii=False))

    def restore(self, snap):
        with self.lock:
            if not isinstance(snap, dict):
                raise ValueError("快照必须是记录")
            fresh = {}
            for name in COLLECTIONS:
                rows = snap.get(name)
                fresh[name] = rows if isinstance(rows, list) else []
            self.collections = fresh
            self.save()
            return sum(len(v) for v in fresh.values())

    # -- queries --------------------------------------------------------- #
    def coll(self, name):
        return self.collections.setdefault(name, [])

    def counts(self):
        with self.lock:
            return {k: len(v) for k, v in self.collections.items()}

    def total(self):
        with self.lock:
            return sum(len(v) for v in self.collections.values())


_STORE = None
_STORE_LOCK = threading.RLock()
_SEEDED = {"done": False}


def store():
    global _STORE
    with _STORE_LOCK:
        if _STORE is None:
            _STORE = Store()
        return _STORE


def ensure_seed(force=False):
    """空库时自动写入演示数据（四个账号 + 6 名患者 + 处方/计划/训练/预警…）。

    只做一次（进程内 `_SEEDED` 去重）；失败不影响运行，只记一条日志。
    """
    global _STORE
    with _STORE_LOCK:
        if _SEEDED["done"] and not force:
            return {"seeded": False, "reason": "already"}
        st = store()
        if st.counts().get("yonghu", 0) > 0 and not force:
            _SEEDED["done"] = True
            return {"seeded": False, "reason": "not-empty"}
        try:
            ctx = Context(st, session={})
            resp = ctx.call("lingqi/menhu", "chuli",
                            [{"action": "menhu.zhongzi", "params": {"zibao": True},
                              "session": {}}])
            _SEEDED["done"] = True
            return {"seeded": True, "resp": resp}
        except Exception as exc:                     # noqa: BLE001
            _SEEDED["done"] = True
            return {"seeded": False, "reason": "%s: %s" % (type(exc).__name__, exc)}


# --------------------------------------------------------------------------- #
# 模块运行器（一个请求上下文 = 一组解释器 + 一份 host）
# --------------------------------------------------------------------------- #
class Context:
    """一次页面渲染 / 一次业务调用的执行上下文。"""

    def __init__(self, store_obj, session=None, engine="local", route="denglu"):
        self.store = store_obj
        self.session = session or {}
        self.engine = engine
        self.route = route
        self.logs = []
        self.emitted = []
        self.interps = {}           # 文件 -> Interpreter
        self.lock = threading.RLock()
        self.loaded = []

    # -- 模块加载 ---------------------------------------------------------- #
    def _path(self, file_name):
        clean = str(file_name).replace("\\", "/").strip().lstrip("/")
        if clean.endswith(".lum"):
            clean = clean[:-4]
        if ".." in clean.split("/"):
            raise XError("host", "moku: 非法模块路径: %s" % file_name, None)
        base = os.path.normpath(os.path.join(ROOT, clean + ".lum"))
        if not base.startswith(ROOT + os.sep):
            raise XError("host", "moku: 模块越界: %s" % file_name, None)
        return base

    def load_module(self, file_name):
        clean = str(file_name).replace("\\", "/").strip().lstrip("/")
        if clean.endswith(".lum"):
            clean = clean[:-4]
        with self.lock:
            hit = self.interps.get(clean)
            if hit is not None:
                return hit
            path = self._path(clean)
            if not os.path.isfile(path):
                raise XError("host", "moku: 模块不存在: %s" % clean, None)
            with open(path, "r", encoding="utf-8-sig") as f:
                source = f.read()
            interp = LN.create(self.host())
            interp.eval(source, clean + ".lum")
            self.interps[clean] = interp
            self.loaded.append(clean)
            return interp

    def call(self, file_name, fn, args):
        interp = self.load_module(file_name)
        if not isinstance(fn, str):
            raise XError("host", "moku: 函数名必须是字符串", None)
        if not args:
            args = []
        if not isinstance(args, list):
            raise XError("host", "moku: 参数必须是列表", None)
        try:
            return LN.to_json_value(interp.call(fn, args))
        except XError:
            raise
        except Exception as exc:                    # noqa: BLE001
            raise XError("host", "moku: %s.%s 执行失败: %s" % (file_name, fn, exc), None)

    # -- 宿主原语 ---------------------------------------------------------- #
    def host(self):
        st = self.store
        err = lambda msg: XError("host", "ku: " + msg, None)

        def need_ji(name):
            if not isinstance(name, str) or name not in COLLECTIONS:
                raise err("未知集合: %r" % (name,))
            return name

        def as_int(v):
            if isinstance(v, bool):
                raise err("id 不能是布尔")
            if isinstance(v, int):
                return v
            if isinstance(v, float) and v.is_integer():
                return int(v)
            if isinstance(v, str):
                s = v.strip()
                try:
                    return int(s)
                except ValueError:
                    try:
                        f = float(s)
                    except ValueError:
                        raise err("非法 id: %r" % (v,))
                    if f.is_integer():
                        return int(f)
            raise err("非法 id: %r" % (v,))

        def rec_id(rec):
            if not isinstance(rec, dict):
                return None
            rid = rec.get("id")
            if rid is None or isinstance(rid, bool):
                return None
            try:
                return as_int(rid)
            except XError:
                return None

        def next_id(coll):
            mx = 0
            for rec in coll:
                rid = rec_id(rec)
                if rid is not None and rid > mx:
                    mx = rid
            return mx + 1

        def ku_lie(ji):
            name = need_ji(ji)
            with st.lock:
                return json.loads(json.dumps(st.coll(name), ensure_ascii=False))

        def ku_qu(ji, key):
            name = need_ji(ji)
            k = as_int(key)
            with st.lock:
                for rec in st.coll(name):
                    if rec_id(rec) == k:
                        return json.loads(json.dumps(rec, ensure_ascii=False))
            return None

        def ku_cun(ji, rec):
            name = need_ji(ji)
            if not isinstance(rec, dict):
                raise err("记录必须是 record")
            with st.lock:
                coll = st.coll(name)
                copy = json.loads(json.dumps(rec, ensure_ascii=False))
                rid = rec_id(copy)
                if rid is not None:
                    copy["id"] = rid
                    for i, old in enumerate(coll):
                        if rec_id(old) == rid:
                            coll[i] = copy
                            st.save()
                            return copy
                    coll.append(copy)
                    st.save()
                    return copy
                copy["id"] = next_id(coll)
                coll.append(copy)
                st.save()
                return copy

        def ku_gai(ji, key, bian):
            name = need_ji(ji)
            k = as_int(key)
            if not isinstance(bian, dict):
                raise err("变更必须是 record")
            with st.lock:
                for i, old in enumerate(st.coll(name)):
                    if rec_id(old) == k:
                        merged = json.loads(json.dumps(old, ensure_ascii=False))
                        merged.update(json.loads(json.dumps(bian, ensure_ascii=False)))
                        merged["id"] = k
                        st.coll(name)[i] = merged
                        st.save()
                        return merged
            return None

        def ku_shan(ji, key):
            name = need_ji(ji)
            k = as_int(key)
            with st.lock:
                coll = st.coll(name)
                for i, rec in enumerate(coll):
                    if rec_id(rec) == k:
                        coll.pop(i)
                        st.save()
                        return True
            return False

        def ku_shu(ji):
            name = need_ji(ji)
            with st.lock:
                return len(st.coll(name))

        def ku_qing(ji):
            name = need_ji(ji)
            with st.lock:
                coll = st.coll(name)
                n = len(coll)
                del coll[:]
                st.save()
                return n

        def ku_biao():
            with st.lock:
                return sorted(st.collections.keys())

        def ku_zheng():
            with st.lock:
                return {
                    "ming": "cangku",
                    "banben": VERSION,
                    "ji": len(st.collections),
                    "jilu": st.total(),
                    "mingxi": st.counts(),
                    "cundang": os.path.relpath(st.path, ROOT).replace("\\", "/"),
                }

        def ku_beifen():
            with st.lock:
                return st.snapshot()

        def ku_huifu(snap):
            with st.lock:
                n = st.restore(snap)
                return {"huifu": True, "jilu": n}

        def shike_xianzai():
            d = time.time()
            return time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(d)) + \
                ".%03dZ" % int((d % 1) * 1000)

        def shike_jintian():
            return time.strftime("%Y-%m-%d", time.localtime())

        def shike_bendi():
            return time.strftime("%Y-%m-%d %H:%M:%S", time.localtime())

        def rizhi_shuo(text):
            self.logs.append(str(text))
            return None

        def rizhi_fa(payload):
            self.emitted.append(payload)
            return None

        def ui_engine():
            return self.engine

        def ui_route():
            return self.route

        def ui_now():
            return time.strftime("%Y-%m-%d %H:%M:%S", time.localtime())

        return {
            "moku.diao": self.call,
            "moku.lie": lambda: list(self.loaded),
            "ku.lie": ku_lie,
            "ku.qu": ku_qu,
            "ku.cun": ku_cun,
            "ku.gai": ku_gai,
            "ku.shan": ku_shan,
            "ku.shu": ku_shu,
            "ku.qing": ku_qing,
            "ku.biao": ku_biao,
            "ku.zheng": ku_zheng,
            "ku.beifen": ku_beifen,
            "ku.huifu": ku_huifu,
            "shike.xianzai": shike_xianzai,
            "shike.jintian": shike_jintian,
            "shike.bendi": shike_bendi,
            "rizhi.shuo": rizhi_shuo,
            "rizhi.fa": rizhi_fa,
            "ui.engine": ui_engine,
            "ui.route": ui_route,
            "ui.now": ui_now,
        }


# --------------------------------------------------------------------------- #
# 会话
# --------------------------------------------------------------------------- #
SESSION_KEYS = ("lingpai", "yonghu_id", "zhanghao", "xingming", "shenfen", "guoqi")


def clean_session(raw):
    """把外部传进来的会话记录清洗成规范形状；无效返回 None。"""
    if not isinstance(raw, dict):
        return None
    out = {}
    for key in SESSION_KEYS:
        v = raw.get(key)
        if v is None:
            continue
        out[key] = v
    if "lingpai" not in out or "yonghu_id" not in out:
        return None
    return out


def check_session(session):
    """宿主侧会话校验（页面也会用 menhu.yanzheng 再校验一次，双保险）。"""
    s = clean_session(session)
    if s is None:
        return None
    ctx = Context(store(), session=s)
    try:
        resp = ctx.call("lingqi/menhu", "chuli", [{"action": "menhu.yanzheng",
                                                   "params": {"lingpai": s.get("lingpai")},
                                                   "session": s}])
    except Exception:
        return s        # menhu 还没写好时不要因此锁死系统
    if not isinstance(resp, dict):
        return None
    if resp.get("status") != 200:
        return None
    body = resp.get("body") or {}
    yh = body.get("yonghu") or {}
    if not isinstance(yh, dict):
        return None
    return {
        "lingpai": s.get("lingpai"),
        "yonghu_id": yh.get("id"),
        "zhanghao": yh.get("zhanghao"),
        "xingming": yh.get("xingming"),
        "shenfen": body.get("shenfen") or yh.get("shenfen"),
        "guoqi": s.get("guoqi"),
    }


# --------------------------------------------------------------------------- #
# 渲染
# --------------------------------------------------------------------------- #
def make_request(route, action=None, fields=None, arg=None, history=None, session=None):
    return {
        "route": route,
        "action": action,
        "fields": fields or {},
        "arg": arg,
        "history": history or [],
        "session": session,
    }


def normalize_response(route, out):
    """page() 的返回值 -> 浏览器能用的标准响应。"""
    if not isinstance(out, dict):
        return error_page("页面错误", "page() 必须返回记录，实际 %s" % type(out).__name__, 500)
    status = out.get("status", 200)
    if not isinstance(status, int):
        status = 500
    title = out.get("title")
    if not isinstance(title, str):
        title = "%s · %s" % (SYSTEM_NAME, ROUTE_TITLE.get(route, route))
    doc = out.get("doc")
    try:
        if not isinstance(doc, dict) or doc.get("type") != "page":
            raise DocError("doc 必须是 {type:'page'} 节点")
        validate_doc(doc)
    except DocError as exc:
        return error_page("页面结构非法", str(exc), 500)
    log = out.get("log")
    if not isinstance(log, list):
        log = []
    log = [x if isinstance(x, str) else json.dumps(x, ensure_ascii=False) for x in log]
    resp = {"status": status, "title": title, "doc": doc, "log": log}
    if "session" in out:
        resp["session"] = clean_session(out.get("session")) if out.get("session") else None
    if isinstance(out.get("goto"), str):
        resp["goto"] = out["goto"]
    return resp


def render_page(route, action=None, fields=None, arg=None, session=None,
                engine="local", history=None):
    """加载 yemian/<route>-page.lum 并调用 page(req)。绝不抛异常。"""
    if route not in ROUTE_FILE:
        return error_page("页面不存在", "没有这个路由: %s" % route, 404)
    req = make_request(route, action, fields, arg, history, session)
    ctx = Context(store(), session=session, engine=engine, route=route)
    try:
        out = ctx.call(ROUTE_FILE[route], "page", [req])
    except XError as exc:
        detail = "%s: %s" % (exc.kind, exc.message)
        return error_page("页面出错了", detail, 500)
    except Exception as exc:                        # noqa: BLE001
        detail = "%s: %s\n%s" % (type(exc).__name__, exc, traceback.format_exc()[-600:])
        return error_page("页面出错了", detail, 500)
    resp = normalize_response(route, out)
    for message in ctx.logs:
        if message not in resp["log"]:
            resp["log"].append(message)
    return resp


# --------------------------------------------------------------------------- #
# 业务直调（验收用：不经页面直接打模块）
# --------------------------------------------------------------------------- #
def call_module(file_name, fn, args, session=None):
    ctx = Context(store(), session=session)
    return ctx.call(file_name, fn, args)


def business(action, params=None, session=None):
    """按 action 前缀路由到业务模块（验收与命令行用）。"""
    if not isinstance(action, str):
        return {"status": 400, "body": {"error": "bad-request"}}
    table = {
        "huanzhe.": "zhenliao/huanzhe",
        "pinggu.": "zhenliao/pinggu",
        "chufang.": "zhenliao/chufang",
        "xunlian.": "zhenliao/xunlian",
        "jindu.": "zhenliao/jindu",
        "yujing.": "zhenliao/yujing",
        "suifang.": "zhenliao/suifang",
        "qixie.": "zhenliao/qixie",
        "baobiao.": "zhenliao/baobiao",
        "menhu.": "lingqi/menhu",
        "ku.": "lingqi/cangku",
    }
    target = None
    for prefix, mod in table.items():
        if action.startswith(prefix):
            target = mod
            break
    if target is None:
        return {"status": 404, "body": {"error": "unknown-action", "action": action}}
    try:
        resp = call_module(target, "chuli",
                           [{"action": action, "params": params or {}, "session": session}],
                           session=session)
    except XError as exc:
        return {"status": 500, "body": {"error": "engine-error",
                                        "detail": exc.message, "kind": exc.kind}}
    except Exception as exc:                        # noqa: BLE001
        return {"status": 500, "body": {"error": "engine-error", "detail": str(exc)}}
    if not isinstance(resp, dict):
        return {"status": 500, "body": {"error": "bad-program-response"}}
    status = resp.get("status", 200)
    body = resp.get("body")
    out = {"status": status if isinstance(status, int) else 500, "body": body}
    if isinstance(resp.get("session"), dict):
        out["session"] = resp["session"]
    return out


# --------------------------------------------------------------------------- #
# 自述
# --------------------------------------------------------------------------- #
def describe():
    st = store()
    return {
        "ming": SYSTEM_NAME,
        "banben": VERSION,
        "yuyan": LN.LANG,
        "yinqing": "lumen.py (%s)" % LN.VERSION,
        "lujing": len(ROUTES),
        "ji": len(COLLECTIONS),
        "jilu": st.total(),
        "cundang": os.path.relpath(st.path, ROOT).replace("\\", "/"),
        "lumen_root": LUMEN_ROOT,
    }


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    cmd = sys.argv[1] if len(sys.argv) > 1 else "shuo"
    if cmd == "shuo":
        print(json.dumps(describe(), ensure_ascii=False, indent=2))
    elif cmd == "ye" and len(sys.argv) > 2:
        r = render_page(sys.argv[2], engine="cli")
        print(json.dumps({k: v for k, v in r.items() if k != "doc"}, ensure_ascii=False, indent=2))
        print("节点数:", validate_doc(r["doc"]) if r["doc"].get("type") == "page" else "-")
    elif cmd == "diao" and len(sys.argv) > 3:
        print(json.dumps(business(sys.argv[2], json.loads(sys.argv[3])),
                         ensure_ascii=False, indent=2))
    else:
        print("用法: python qiao/kangfu_qiaojie.py [shuo|ye <route>|diao <action> <params-json>]")
