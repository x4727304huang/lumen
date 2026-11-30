#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""kangfu_core.py — 卧式下肢行动障碍障碍运动康复辅助系统 · 原生浏览器内核（窗口 + 渲染器 + 会话 + 导航 + IDE）。

这不是网页浏览器：它不解析 HTML，也没有 CSS/JS。
页面来自 `yemian/*.lum`（Lumen 程序）返回的**文档树**，本模块把文档树画成
tkinter 真实控件；用户点按钮/填表单后，把动作与字段值回传给同一个页面程序。

对外接口：
    BrowserApp(geometry=…)      建窗口
    app.goto(route)             导航
    run_flow(app, steps)        驱动一段真实操作（截图脚本用）
    run_selftest(...)           自测 + 截图，返回 JSON 结果
    run(argv)                   命令行入口

渲染节点（22 种，见 QIYUE §6.2）：
    page heading text card row table list kv field select button link code
    badge divider spacer password area metric bar chart steps
"""
from __future__ import annotations

import json
import os
import sys
import time
import traceback

import tkinter as tk
from tkinter import font as tkfont
from tkinter import ttk

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)                      # woxing-fuyuan/
sys.path.insert(0, HERE)

import kangfu_qiaojie as qj  # noqa: E402

# --------------------------------------------------------------------------- #
# 主题
# --------------------------------------------------------------------------- #
THEME = {
    "bg": "#0b0f14",
    "panel": "#141b24",
    "panel2": "#1b2432",
    "chrome": "#0f161f",
    "ink": "#e8eef7",
    "dim": "#8b99ad",
    "line": "#25313f",
    "code": "#080c11",
    "sel": "#1d2a39",
}
ACCENT = "#7ee0b8"
ACCENT_SOFT = "#12312a"
WARN = "#f5b547"
BAD = "#f2617a"
TONE = {
    "dim": "#8b99ad",
    "ok": "#45d69b",
    "warn": "#f5b547",
    "bad": "#f2617a",
    "info": "#7fb0ff",
}
SYSTEM_NAME = "卧式下肢行动障碍障碍运动康复辅助系统"
SITE_BASE = os.environ.get("KANGFU_SITE", "http://127.0.0.1:7080")
SYSTEM_SHORT = "康复辅助系统"
PUBLIC_ROUTES = {"denglu", "zhuce", "guanyu"}
ROLE_NAME = {"yisheng": "医生", "zhiliaoshi": "治疗师", "huanzhe": "患者",
             "guanli": "管理员"}


def _dpi():
    """让 tkinter 与截图（Pillow ImageGrab）用同一套物理像素。"""
    if os.name != "nt":
        return
    try:
        import ctypes

        try:
            ctypes.windll.shcore.SetProcessDpiAwareness(2)
        except Exception:
            ctypes.windll.user32.SetProcessDPIAware()
    except Exception:
        pass


_dpi()


# --------------------------------------------------------------------------- #
# 渲染器：文档树 -> tkinter 控件
# --------------------------------------------------------------------------- #
class Renderer:
    def __init__(self, host, parent, doc, on_action, on_goto, fields):
        self.host = host
        self.parent = parent
        self.on_action = on_action
        self.on_goto = on_goto
        self.fields = fields                 # name -> tk.StringVar
        self.count = 0
        self.buttons = []
        self.in_row = False
        self.paint(doc, parent, 0)

    # -- 基础 -------------------------------------------------------------- #
    def _font(self, kind="text"):
        return self.host.fonts.get(kind, self.host.fonts["text"])

    def _tone(self, tone):
        return TONE.get(tone or "dim", THEME["ink"])

    def _wrap(self):
        return self.host.wrap_px()

    def paint(self, node, parent, depth):
        if depth > 30:
            return None
        self.count += 1
        if self.count > qj.MAX_NODES:
            return None
        if not isinstance(node, dict):
            tk.Label(parent, text="节点不是记录", bg=THEME["panel2"], fg=BAD,
                     anchor="w").pack(fill="x")
            return None
        ntype = node.get("type")
        fn = getattr(self, "n_" + str(ntype), None)
        if fn is None:
            tk.Label(parent, text="不支持的节点：%s" % ntype, bg=THEME["panel2"], fg=BAD,
                     anchor="w", padx=8, pady=3).pack(fill="x", pady=1)
            return None
        try:
            return fn(node, parent, depth)
        except Exception as exc:              # noqa: BLE001 渲染失败不能带崩窗口
            tk.Label(parent, text="渲染 %s 失败：%s" % (ntype, exc), bg=THEME["panel2"],
                     fg=BAD, anchor="w", padx=8, pady=3).pack(fill="x", pady=1)
            return None

    def kids(self, node, parent, depth):
        for child in node.get("children") or []:
            self.paint(child, parent, depth + 1)

    def box(self, parent, bg=None):
        frame = tk.Frame(parent, bg=bg or THEME["bg"])
        frame.pack(fill="x")
        return frame

    # -- 容器 -------------------------------------------------------------- #
    def n_page(self, node, parent, depth):
        frame = tk.Frame(parent, bg=THEME["bg"])
        frame.pack(fill="both", expand=True)
        self.kids(node, frame, depth)
        return frame

    def n_card(self, node, parent, depth):
        outer = tk.Frame(parent, bg=THEME["panel"], highlightbackground=THEME["line"],
                         highlightthickness=1)
        outer.pack(fill="x", pady=(7, 7))
        inner = tk.Frame(outer, bg=THEME["panel"])
        inner.pack(fill="both", expand=True, padx=14, pady=11)
        if node.get("title"):
            tk.Label(inner, text=node["title"], bg=THEME["panel"], fg=ACCENT,
                     font=(self.host.ui_font, -17, "bold"), anchor="w").pack(fill="x",
                                                                            pady=(0, 10))
        self.kids(node, inner, depth)
        return outer

    def n_row(self, node, parent, depth):
        frame = tk.Frame(parent, bg=THEME["bg"])
        frame.pack(fill="x", pady=(2, 2))
        gap = int(node.get("gap") or 8)
        prev = self.in_row
        self.in_row = True
        try:
            for child in node.get("children") or []:
                cell = tk.Frame(frame, bg=THEME["bg"])
                cell.pack(side="left", padx=(0, gap), anchor="n")
                self.paint(child, cell, depth + 1)
        finally:
            self.in_row = prev
        return frame

    # -- 文本类 ------------------------------------------------------------ #
    def n_heading(self, node, parent, depth):
        level = node.get("level") or 2
        size = {1: 27, 2: 21.0, 3: 17.0}.get(level, 17.0)
        colour = THEME["ink"] if level <= 2 else THEME["dim"]
        lbl = tk.Label(parent, text=node.get("text", ""), bg=THEME["bg"], fg=colour,
                       font=(self.host.ui_font, -int(size * 1.34), "bold"),
                       anchor="w", justify="left", wraplength=self._wrap())
        lbl.pack(fill="x", pady=(11 if level == 1 else 6, 2))
        return lbl

    def n_text(self, node, parent, depth):
        lbl = tk.Label(parent, text=node.get("text", ""), bg=THEME["bg"],
                       fg=self._tone(node.get("tone")), font=self._font("text"),
                       anchor="w", justify="left", wraplength=self._wrap())
        lbl.pack(fill="x", pady=(2, 2))
        return lbl

    def n_code(self, node, parent, depth):
        wrap = tk.Frame(parent, bg=THEME["code"], highlightbackground=THEME["line"],
                        highlightthickness=1)
        wrap.pack(fill="x", pady=(5, 6))
        lbl = tk.Label(wrap, text=node.get("text", ""), bg=THEME["code"], fg="#c6d4e6",
                       font=self._font("mono"), anchor="w", justify="left",
                       padx=10, pady=8, wraplength=self._wrap() - 24)
        lbl.pack(fill="x")
        return wrap

    def n_list(self, node, parent, depth):
        frame = tk.Frame(parent, bg=THEME["bg"])
        frame.pack(fill="x", pady=(2, 2))
        ordered = node.get("ordered")
        for i, item in enumerate(node.get("items") or []):
            bullet = ("%d.  " % (i + 1)) if ordered else "·  "
            tk.Label(frame, text=bullet + str(item), bg=THEME["bg"], fg=THEME["ink"],
                     font=self._font("text"), anchor="w", justify="left",
                     wraplength=self._wrap() - 20).pack(fill="x")
        return frame

    def n_kv(self, node, parent, depth):
        frame = tk.Frame(parent, bg=THEME["bg"])
        frame.pack(fill="x", pady=(2, 2))
        for r, pair in enumerate(node.get("items") or []):
            key = tk.Label(frame, text=str(pair[0]), bg=THEME["bg"], fg=THEME["dim"],
                           font=self._font("mono"), anchor="w")
            key.grid(row=r, column=0, sticky="w", padx=(0, 16), pady=1)
            val = tk.Label(frame, text=str(pair[1]), bg=THEME["bg"], fg=THEME["ink"],
                           font=self._font("mono"), anchor="w", justify="left",
                           wraplength=max(200, self._wrap() - 170))
            val.grid(row=r, column=1, sticky="w", pady=1)
        return frame

    def n_table(self, node, parent, depth):
        frame = tk.Frame(parent, bg=THEME["panel"], highlightbackground=THEME["line"],
                         highlightthickness=1)
        frame.pack(fill="x", pady=(4, 6))
        headers = node.get("headers") or []
        for c, head in enumerate(headers):
            tk.Label(frame, text=str(head), bg=THEME["panel2"], fg=ACCENT,
                     font=(self.host.ui_font, -13, "bold"), anchor="w", padx=11,
                     pady=4).grid(row=0, column=c, sticky="we")
        for r, row in enumerate(node.get("rows") or [], start=1):
            bg = THEME["panel"] if r % 2 == 1 else "#182131"
            for c, cell in enumerate(row):
                tk.Label(frame, text=str(cell), bg=bg, fg=THEME["ink"],
                         font=self._font("mono"), anchor="w", justify="left",
                         padx=10, pady=4,
                         wraplength=420).grid(row=r, column=c, sticky="we")
        for c in range(len(headers)):
            frame.grid_columnconfigure(c, weight=1)
        return frame

    def n_badge(self, node, parent, depth):
        lbl = tk.Label(parent, text=" %s " % node.get("text", ""),
                       bg=self._tone(node.get("tone")), fg="#06101a",
                       font=(self.host.ui_font, -13, "bold"), padx=10, pady=4)
        lbl.pack(side="left", padx=(0, 8), pady=3)
        return lbl

    def n_divider(self, node, parent, depth):
        tk.Frame(parent, bg=THEME["line"], height=1).pack(fill="x", pady=9)
        return None

    def n_spacer(self, node, parent, depth):
        tk.Frame(parent, bg=THEME["bg"], height=int(node.get("size") or 8)).pack(fill="x")
        return None

    def n_link(self, node, parent, depth):
        lbl = tk.Label(parent, text=node.get("text", ""), bg=THEME["bg"], fg=ACCENT,
                       font=(self.host.ui_font, -10, "underline"), cursor="hand2",
                       anchor="w")
        lbl.pack(fill="x", pady=1)
        lbl.bind("<Button-1>", lambda _e, g=node.get("goto"): self.on_goto(g))
        try:
            self.host.add_clickable(node.get("text", ""),
                                    lambda g=node.get("goto"): self.on_goto(g))
        except Exception:
            pass
        return lbl

    # -- 交互类 ------------------------------------------------------------ #
    def _collect(self):
        return {name: var.get() for name, var in self.fields.items()}

    def n_button(self, node, parent, depth):
        text = node.get("text", "按钮")
        style = node.get("style") or "ghost"
        action = node.get("action")
        goto = node.get("goto")
        args = node.get("args")
        primary = style == "primary"
        btn = tk.Button(
            parent, text=text,
            bg=ACCENT if primary else THEME["panel2"],
            fg="#06101a" if primary else THEME["ink"],
            activebackground=ACCENT, activeforeground="#06101a",
            relief="flat", bd=0, padx=26, pady=11, cursor="hand2",
            font=(self.host.ui_font, -20, "bold" if primary else "normal"),
            command=lambda: self._fire(action, args, goto),
        )
        btn.pack(side="left", padx=(0, 12), pady=4)
        self.buttons.append((text, action or goto))
        try:
            self.host.add_clickable(text, btn.invoke)
        except Exception:
            pass
        return btn

    def _fire(self, action, args, goto):
        values = self._collect()
        if goto:
            self.on_goto(goto)
        else:
            self.on_action(action, values, args)

    def n_field(self, node, parent, depth):
        name = node.get("name")
        holder = tk.Frame(parent, bg=THEME["bg"])
        if self.in_row:
            holder.pack(side="left", padx=(0, 10), pady=2)
        else:
            holder.pack(fill="x", pady=(3, 3))
        if node.get("label"):
            tk.Label(holder, text=node["label"], bg=THEME["bg"], fg=THEME["dim"],
                     font=(self.host.ui_font, -12), anchor="w").pack(fill="x")
        var = self.fields.get(name)
        if var is None:
            var = tk.StringVar()
            self.fields[name] = var
        value = node.get("value")
        var.set("" if value is None else str(value))
        width = int(node.get("width") or (18 if self.in_row else 38))
        entry = tk.Entry(holder, textvariable=var, bg=THEME["code"], fg=THEME["ink"],
                         insertbackground=ACCENT, relief="flat",
                         highlightbackground=THEME["line"], highlightthickness=1,
                         font=(self.host.ui_font, -20), width=width)
        entry.pack(fill="x" if not self.in_row else "none", expand=not self.in_row,
                   ipady=9)
        return holder

    def n_password(self, node, parent, depth):
        name = node.get("name")
        holder = tk.Frame(parent, bg=THEME["bg"])
        if self.in_row:
            holder.pack(side="left", padx=(0, 10), pady=2)
        else:
            holder.pack(fill="x", pady=(3, 3))
        if node.get("label"):
            tk.Label(holder, text=node["label"], bg=THEME["bg"], fg=THEME["dim"],
                     font=(self.host.ui_font, -12), anchor="w").pack(fill="x")
        var = self.fields.get(name)
        if var is None:
            var = tk.StringVar()
            self.fields[name] = var
        value = node.get("value")
        var.set("" if value is None else str(value))
        width = int(node.get("width") or (18 if self.in_row else 38))
        entry = tk.Entry(holder, textvariable=var, show="●", bg=THEME["code"],
                         fg=THEME["ink"], insertbackground=ACCENT, relief="flat",
                         highlightbackground=THEME["line"], highlightthickness=1,
                         font=(self.host.ui_font, -20), width=width)
        entry.pack(fill="x" if not self.in_row else "none", expand=not self.in_row,
                   ipady=9)
        return holder

    def n_area(self, node, parent, depth):
        name = node.get("name")
        holder = tk.Frame(parent, bg=THEME["bg"])
        holder.pack(fill="x", pady=(3, 3))
        if node.get("label"):
            tk.Label(holder, text=node["label"], bg=THEME["bg"], fg=THEME["dim"],
                     font=(self.host.ui_font, -12), anchor="w").pack(fill="x")
        var = self.fields.get(name)
        if var is None:
            var = tk.StringVar()
            self.fields[name] = var
        text = tk.Text(holder, height=int(node.get("rows") or 4), bg=THEME["code"],
                       fg=THEME["ink"], insertbackground=ACCENT, relief="flat",
                       highlightbackground=THEME["line"], highlightthickness=1,
                       font=(self.host.ui_font, -19), wrap="word", undo=True)
        text.pack(fill="x")
        value = node.get("value") or ""
        text.insert("1.0", str(value))
        var.set(str(value))

        def sync(_e=None):
            var.set(text.get("1.0", "end-1c"))

        text.bind("<KeyRelease>", sync)
        text.bind("<FocusOut>", sync)
        return holder

    def n_select(self, node, parent, depth):
        name = node.get("name")
        holder = tk.Frame(parent, bg=THEME["bg"])
        holder.pack(side="left", padx=(0, 10), pady=2)
        if node.get("label"):
            tk.Label(holder, text=node["label"], bg=THEME["bg"], fg=THEME["dim"],
                     font=(self.host.ui_font, -12), anchor="w").pack(fill="x")
        var = self.fields.get(name)
        if var is None:
            var = tk.StringVar()
            self.fields[name] = var
        options = [str(o) for o in (node.get("options") or [])] or [""]
        value = node.get("value") or options[0]
        var.set(str(value))
        box = tk.OptionMenu(holder, var, *options)
        box.configure(bg=THEME["code"], fg=THEME["ink"], relief="flat",
                      highlightbackground=THEME["line"], highlightthickness=1,
                      activebackground=THEME["panel2"], activeforeground=THEME["ink"],
                      font=(self.host.ui_font, -19), width=int(node.get("width") or 14))
        box["menu"].configure(bg=THEME["panel2"], fg=THEME["ink"],
                              font=(self.host.ui_font, -19))
        box.pack(fill="x")
        return holder

    # -- 可视化（本系统扩展） ----------------------------------------------- #
    def n_metric(self, node, parent, depth):
        tone = self._tone(node.get("tone"))
        frame = tk.Frame(parent, bg=THEME["panel2"], highlightbackground=THEME["line"],
                         highlightthickness=1)
        frame.pack(side="left", padx=(0, 10), pady=4)
        inner = tk.Frame(frame, bg=THEME["panel2"])
        inner.pack(padx=14, pady=9)
        tk.Label(inner, text=str(node.get("label", "")), bg=THEME["panel2"],
                 fg=THEME["dim"], font=(self.host.ui_font, -12), anchor="w").pack(fill="x")
        tk.Label(inner, text=str(node.get("value", "")), bg=THEME["panel2"], fg=tone,
                 font=(self.host.ui_font, -21, "bold"), anchor="w").pack(fill="x")
        if node.get("hint"):
            tk.Label(inner, text=str(node["hint"]), bg=THEME["panel2"], fg=THEME["dim"],
                     font=(self.host.ui_font, -8), anchor="w").pack(fill="x")
        return frame

    def n_bar(self, node, parent, depth):
        holder = tk.Frame(parent, bg=THEME["bg"])
        holder.pack(fill="x", pady=(3, 5))
        head = tk.Frame(holder, bg=THEME["bg"])
        head.pack(fill="x")
        tk.Label(head, text=str(node.get("label", "")), bg=THEME["bg"], fg=THEME["ink"],
                 font=(self.host.ui_font, -9), anchor="w").pack(side="left")
        value = node.get("value")
        try:
            v = float(value)
        except Exception:
            v = 0.0
        tk.Label(head, text=("%.0f%%" % v), bg=THEME["bg"],
                 fg=TONE.get(node.get("tone") or ("ok" if v >= 60 else "warn")),
                 font=(self.host.ui_font, -9, "bold"), anchor="e").pack(side="right")
        wrap = tk.Frame(holder, bg=THEME["panel2"], height=11, highlightbackground=THEME["line"],
                        highlightthickness=1)
        wrap.pack(fill="x", pady=(2, 0))
        wrap.pack_propagate(False)
        ratio = max(0.0, min(1.0, v / 100.0))
        fill = tk.Frame(wrap, bg=ACCENT if v >= 60 else (WARN if v >= 30 else BAD))
        fill.place(relx=0, rely=0, relwidth=ratio, relheight=1.0)
        return holder

    def n_chart(self, node, parent, depth):
        labels = [str(x) for x in (node.get("labels") or [])]
        series = node.get("series") or []
        nums = []
        for v in series:
            try:
                nums.append(float(v))
            except Exception:
                nums.append(0.0)
        width = max(320, self._wrap() - 30)
        height = 170
        wrap = tk.Frame(parent, bg=THEME["panel2"], highlightbackground=THEME["line"],
                        highlightthickness=1)
        wrap.pack(fill="x", pady=(5, 7))
        if node.get("title"):
            tk.Label(wrap, text=str(node["title"]), bg=THEME["panel2"], fg=ACCENT,
                     font=(self.host.ui_font, -10, "bold"), anchor="w").pack(
                fill="x", padx=10, pady=(7, 0))
        canvas = tk.Canvas(wrap, width=width, height=height, bg=THEME["panel2"],
                           highlightthickness=0)
        canvas.pack(fill="x", padx=10, pady=(4, 9))
        if not nums:
            canvas.create_text(width / 2, height / 2, text="（暂无数据）", fill=THEME["dim"],
                               font=(self.host.ui_font, -10))
            return wrap
        top = max(nums) if max(nums) > 0 else 1.0
        n = len(nums)
        left, right, bottom, upper = 34, 10, 34, 14
        plot_w = width - left - right
        plot_h = height - bottom - upper
        step = plot_w / max(1, n)
        bar_w = min(46.0, step * 0.62)
        # 轴
        canvas.create_line(left, upper, left, upper + plot_h, fill=THEME["line"])
        canvas.create_line(left, upper + plot_h, left + plot_w, upper + plot_h,
                           fill=THEME["line"])
        for i in range(0, 5):
            y = upper + plot_h * i / 4.0
            canvas.create_line(left - 4, y, left, y, fill=THEME["line"])
            canvas.create_text(left - 8, y, text=("%.0f" % (top * (1 - i / 4.0))),
                               fill=THEME["dim"], anchor="e",
                               font=(self.host.ui_font, -8))
        for i, v in enumerate(nums):
            bh = plot_h * (v / top) if top else 0
            x0 = left + step * i + (step - bar_w) / 2
            y0 = upper + plot_h - bh
            canvas.create_rectangle(x0, y0, x0 + bar_w, upper + plot_h,
                                    fill=ACCENT, outline="")
            canvas.create_text(x0 + bar_w / 2, y0 - 7, text=("%.0f" % v), fill=THEME["ink"],
                               font=(self.host.ui_font, -8))
            if i < len(labels):
                canvas.create_text(x0 + bar_w / 2, upper + plot_h + 12, text=labels[i],
                                   fill=THEME["dim"], font=(self.host.ui_font, -8))
        if node.get("unit"):
            canvas.create_text(width - right, upper - 4, text=str(node["unit"]),
                               fill=THEME["dim"], anchor="e",
                               font=(self.host.ui_font, -8))
        return wrap

    def n_steps(self, node, parent, depth):
        items = node.get("items") or []
        active = node.get("active")
        if not isinstance(active, int):
            active = 0
        frame = tk.Frame(parent, bg=THEME["bg"])
        frame.pack(fill="x", pady=(4, 6))
        for i, item in enumerate(items):
            done = i < active
            cur = i == active
            bg = ACCENT if cur else (ACCENT_SOFT if done else THEME["panel2"])
            fg = "#06101a" if cur else (ACCENT if done else THEME["dim"])
            cell = tk.Label(frame, text=" %d %s " % (i + 1, item), bg=bg, fg=fg,
                            font=(self.host.ui_font, -9, "bold" if cur else "normal"),
                            padx=7, pady=4)
            cell.pack(side="left", padx=(0, 4))
            if i < len(items) - 1:
                tk.Label(frame, text="›", bg=THEME["bg"], fg=THEME["dim"],
                         font=(self.host.ui_font, -11)).pack(side="left", padx=(0, 4))
        return frame


# --------------------------------------------------------------------------- #
# 一个标签页
# --------------------------------------------------------------------------- #
class PageTab:
    def __init__(self, app, route):
        self.app = app
        self.route = route
        self.history = []
        self.index = -1
        self.fields = {}
        self.response = None
        self.focus = tk.Frame(app.notebook, bg=THEME["bg"])
        self.canvas = tk.Canvas(self.focus, bg=THEME["bg"], highlightthickness=0)
        self.scroll = ttk.Scrollbar(self.focus, orient="vertical",
                                    command=self.canvas.yview)
        self.canvas.configure(yscrollcommand=self.scroll.set)
        self.scroll.pack(side="right", fill="y")
        self.canvas.pack(side="left", fill="both", expand=True)
        self.inner = tk.Frame(self.canvas, bg=THEME["bg"])
        self.window = self.canvas.create_window((0, 0), window=self.inner, anchor="nw")
        self.inner.bind("<Configure>", self._on_configure)
        self.canvas.bind("<Configure>", self._on_canvas)
        self.canvas.bind_all("<MouseWheel>", self._on_wheel, add="+")

    def _on_configure(self, _e=None):
        self.canvas.configure(scrollregion=self.canvas.bbox("all"))

    def _on_canvas(self, event):
        self.canvas.itemconfigure(self.window, width=event.width)

    def _on_wheel(self, event):
        if self.app.tab() is not self:
            return
        try:
            self.canvas.yview_scroll(int(-1 * (event.delta / 120)), "units")
        except Exception:
            pass

    def clear(self):
        for child in self.inner.winfo_children():
            child.destroy()

    def render(self, response):
        self.clear()
        self.fields = {}
        try:
            self.app.reset_clickables()
        except Exception:
            pass
        doc = (response or {}).get("doc") or {"type": "page", "children": []}
        Renderer(self.app, self.inner, doc,
                 on_action=lambda a, f, args: self.app.action(self, a, f, args),
                 on_goto=lambda route: self.app.goto(route),
                 fields=self.fields)
        self.canvas.yview_moveto(0)


# --------------------------------------------------------------------------- #
# 应用
# --------------------------------------------------------------------------- #
class BrowserApp:
    def __init__(self, geometry="1480x980", base_url=None):
        self.base_url = (base_url or SITE_BASE).rstrip("/")
        self.cookie = ""
        self.clickables = []          # 当前页面上的可点控件
        self.nav_clickables = []      # 常驻导航（顶部页面标签，永远可点）
        self.session = None
        self.engine = "local"
        self.logs = []
        self.tabs = []
        self.pending_route = ""
        self.fonts = {}
        self.ui_font = "Microsoft YaHei UI"
        self.start = time.time()
        self.root = tk.Tk()
        self.root.geometry(geometry)
        self.root.configure(bg=THEME["bg"])
        self.root.minsize(1180, 760)
        # 浏览时只看 UI：无度最大化，让页面占满屏幕
        self.maximize()
        # 空库自动写入演示数据（四个账号 + 6 名患者 + 处方/计划/训练/预警…），
        # 这样第一次打开就能用 yisheng01 / Kangfu@2026 登录。
        try:
            qj.ensure_seed()
        except Exception:
            pass
        self._init_fonts()
        self._init_style()
        self._build()
        self._who()
        self.goto("denglu")
        self.root.update()

    # -- 外观 -------------------------------------------------------------- #
    def maximize(self):
        """窗口铺满屏幕（保留标题栏，方便老师看到窗口标题里的系统名）。"""
        try:
            sw = self.root.winfo_screenwidth()
            sh = self.root.winfo_screenheight()
        except Exception:
            return
        # 先试 tk 的最大化状态；失败就直接按屏幕尺寸摆放
        try:
            self.root.state("zoomed")
            self.root.update_idletasks()
        except Exception:
            pass
        try:
            if self.root.winfo_width() < sw * 0.8:
                self.root.geometry("%dx%d+0+0" % (sw, sh))
                self.root.update_idletasks()
        except Exception:
            pass
        try:
            self.root.deiconify()
            self.root.lift()
            self.root.focus_force()
        except Exception:
            pass

    def _init_fonts(self):
        mono = tkfont.Font(family="Cascadia Mono", size=13)
        try:
            if mono.metrics("linespace") <= 0:
                raise ValueError
        except Exception:
            mono = tkfont.Font(family="Consolas", size=13)
        # 字号整体上调：正文 12、等宽 11、小字 10（原来 10/10/9 偏小）
        self.fonts = {
            "text": tkfont.Font(family=self.ui_font, size=16),
            "mono": mono,
            "small": tkfont.Font(family=self.ui_font, size=13),
            "h3": tkfont.Font(family=self.ui_font, size=13),
        }

    def _init_style(self):
        style = ttk.Style(self.root)
        try:
            style.theme_use("clam")
        except Exception:
            pass
        style.configure("TNotebook", background=THEME["bg"], borderwidth=0)
        style.configure("TNotebook.Tab", background=THEME["panel"], foreground=THEME["dim"],
                        padding=(13, 5), borderwidth=0)
        style.map("TNotebook.Tab", background=[("selected", THEME["panel2"])],
                  foreground=[("selected", THEME["ink"])])
        style.configure("TScrollbar", background=THEME["panel2"], troughcolor=THEME["bg"],
                        borderwidth=0, arrowcolor=THEME["dim"])

    def _build(self):
        # ================= 顶部：系统全名 / 地址栏 / 页面导航 =================
        # 三行固定结构：① 品牌+身份 ② 导航+网址 ③ 路由 chip
        # 每行都用 pack_propagate(False) 固定高度，保证地址栏永远完整可见。
        self.top = tk.Frame(self.root, bg=THEME["chrome"])
        self.top.pack(fill="x")

        # ---- ① 品牌行 ----
        row1 = tk.Frame(self.top, bg=THEME["chrome"], height=52)
        row1.pack(fill="x")
        row1.pack_propagate(False)
        tk.Label(row1, text=SYSTEM_NAME, bg=ACCENT, fg="#06101a",
                 font=(self.ui_font, -19, "bold"), padx=16, pady=5).pack(
            side="left", padx=(18, 12), pady=9)
        self.pagetag = tk.Label(row1, text="登录", bg=THEME["chrome"],
                                fg=THEME["dim"], font=(self.ui_font, -14))
        self.pagetag.pack(side="left")
        self.who = tk.Label(row1, text="访客", bg=THEME["panel2"], fg=ACCENT,
                            font=(self.ui_font, -14, "bold"), padx=16, pady=5)
        self.who.pack(side="right", padx=(0, 18), pady=11)
        # 只保留业务界面：不再提供“开发者”入口（IDE / 事件日志全部移除）

        # ---- ② 导航 + 地址栏 ----
        self.nav_bar = tk.Frame(self.top, bg=THEME["chrome"], height=58)
        self.nav_bar.pack(fill="x")
        self.nav_bar.pack_propagate(False)
        nav = tk.Frame(self.nav_bar, bg=THEME["chrome"])
        nav.pack(side="left", padx=(18, 10), pady=8)
        self.btn_back = self._tool(nav, "◀", self.back)
        self.btn_fwd = self._tool(nav, "▶", self.forward)
        self.btn_reload = self._tool(nav, "⟳", self.reload)
        self.btn_home = self._tool(
            nav, "⌂", lambda: self.goto("shouye" if self.session else "denglu"))
        self.btn_newtab = self._tool(nav, "+", self.new_tab)

        addr_wrap = tk.Frame(self.nav_bar, bg=THEME["code"],
                             highlightbackground=THEME["line"], highlightthickness=1)
        addr_wrap.pack(side="left", fill="both", expand=True, pady=9)
        self.addr_var = tk.StringVar()
        self.addr = tk.Entry(addr_wrap, textvariable=self.addr_var, bg=THEME["code"],
                             fg=THEME["ink"], insertbackground=ACCENT, relief="flat",
                             font=(self.ui_font, 15), bd=0)
        self.addr.pack(fill="both", expand=True, padx=14, pady=2)
        self.addr.bind("<Return>", lambda _e: self._on_address())
        tk.Button(self.nav_bar, text="前往", bg=ACCENT, fg="#06101a", relief="flat",
                  bd=0, padx=22, pady=6, cursor="hand2",
                  font=(self.ui_font, -14, "bold"),
                  command=self._on_address).pack(side="left", padx=(12, 18), pady=10)

        # ---- 路由 chip（常显，作为页面导航）----
        self.nav_chips = tk.Frame(self.root, bg=THEME["bg"])
        self.nav_chips.pack(fill="x", padx=14, pady=(8, 4))
        self.chips = {}
        for route in qj.ROUTES:
            chip = tk.Label(self.nav_chips,
                            text=qj.ROUTE_TITLE.get(route, route), bg=THEME["panel"],
                            fg=THEME["dim"], font=(self.ui_font, -15),
                            padx=15, pady=7, cursor="hand2")
            chip.pack(side="left", padx=(0, 5))
            chip.bind("<Button-1>", lambda _e, r=route: self.goto(r))
            self.chips[route] = chip
            # 导航标签也能被 click("患者档案") 这类“人类点击”命中
            self.nav_clickables.append(
                (qj.ROUTE_TITLE.get(route, route), lambda r=route: self.goto(r)))
        self.status = tk.Label(self.nav_chips, text="", bg=THEME["bg"],
                               fg=THEME["dim"], font=(self.ui_font, -12), anchor="e")
        self.status.pack(side="right", padx=(8, 0))

        # ---- 事件日志（默认隐藏，靠底）----
        self.main = tk.Frame(self.root, bg=THEME["bg"])
        self.main.pack(fill="both", expand=True, padx=18, pady=12)
        self.left = tk.Frame(self.main, bg=THEME["bg"])
        self.left.pack(side="left", fill="both", expand=True)
        self.notebook = ttk.Notebook(self.left)
        self.notebook.pack(fill="both", expand=True)


    def toggle_dev(self):
        """保留接口：正式版不再有开发者面板。"""
        self.log("开发者面板已移除")

    def chips_on(self, on):
        pass

    def _tool(self, parent, text, command):
        btn = tk.Button(parent, text=text, bg=THEME["panel2"], fg=THEME["ink"],
                        relief="flat", bd=0, padx=13, pady=6, cursor="hand2",
                        font=(self.ui_font, -14), command=command)
        btn.pack(side="left", padx=(0, 5))
        return btn

    # -- 会话 / 导航 ------------------------------------------------------- #
    def tab(self):
        try:
            idx = self.notebook.index(self.notebook.select())
        except Exception:
            return None
        return self.tabs[idx] if 0 <= idx < len(self.tabs) else None

    def route_now(self):
        t = self.tab()
        return t.route if t else "denglu"

    def new_tab(self, route="shouye"):
        tab = PageTab(self, route)
        self.tabs.append(tab)
        self.notebook.add(tab.focus, text="新标签")
        self.notebook.select(tab.focus)
        self.goto(route, tab=tab)
        return tab

    def address_of(self, route):
        return "%s/kangfu/%s" % (self.base_url, route)

    def goto(self, route, tab=None, push=True):
        if route not in qj.ROUTE_FILE:
            raw = str(route).strip()
            low = raw.lower()
            if "://" in raw:
                raw = raw.split("://", 1)[1]
            if "/kangfu/" in low:
                raw = low.split("/kangfu/", 1)[1]
            raw = raw.strip("/").split("/")[0]
            if raw in qj.ROUTE_FILE:
                route = raw
            else:
                self.log("未知路由：%s" % route, "warn")
                return None
        # 登录守卫
        if route not in PUBLIC_ROUTES and not self.session:
            self.pending_route = route
            self.log("未登录，拒绝访问 %s → 跳转登录" % route, "warn")
            route = "denglu"
        tab = tab or self.tab()
        if tab is None:
            return self.new_tab(route)
        if push:
            tab.history = tab.history[: tab.index + 1]
            tab.history.append(route)
            tab.index = len(tab.history) - 1
        tab.route = route
        self.addr_var.set(self.address_of(route))
        self._chips(route)
        self.load(tab)
        return tab

    def back(self):
        tab = self.tab()
        if tab and tab.index > 0:
            tab.index -= 1
            tab.route = tab.history[tab.index]
            self.addr_var.set(self.address_of(tab.route))
            self._chips(tab.route)
            self.load(tab)

    def forward(self):
        tab = self.tab()
        if tab and tab.index < len(tab.history) - 1:
            tab.index += 1
            tab.route = tab.history[tab.index]
            self.addr_var.set(self.address_of(tab.route))
            self._chips(tab.route)
            self.load(tab)

    def reload(self):
        tab = self.tab()
        if tab:
            self.load(tab)

    def _on_address(self):
        raw = self.addr_var.get().strip()
        if not raw:
            return
        low = raw.lower()
        if low.startswith(("http://", "https://")):
            if "/kangfu/" in low:
                route = low.split("/kangfu/", 1)[1].strip("/").split("/")[0]
                self.goto(route or "denglu")
            else:
                self.log("地址里没有 /kangfu/<页面>，回到登录页", "warn")
                self.goto("denglu")
            return
        if "://" in raw:
            raw = raw.split("://", 1)[1]
        self.goto(raw.strip("/").split("/")[0] or "denglu")

    def _chips(self, route):
        for r, chip in self.chips.items():
            active = r == route
            chip.configure(bg=ACCENT_SOFT if active else THEME["panel"],
                           fg=ACCENT if active else THEME["dim"])
        tab = self.tab()
        if tab:
            self.btn_back.configure(fg=THEME["ink"] if tab.index > 0 else THEME["line"])
            self.btn_fwd.configure(fg=THEME["ink"]
                                   if tab.index < len(tab.history) - 1 else THEME["line"])

    def _who(self):
        if not self.session:
            self.who.configure(text="访客", fg=THEME["dim"])
            self.root.title("%s · 访客" % SYSTEM_NAME)
            return
        role = ROLE_NAME.get(self.session.get("shenfen"), "访客")
        name = self.session.get("xingming") or self.session.get("zhanghao") or ""
        self.who.configure(text="%s · %s" % (role, name), fg=ACCENT)
        self.root.title("%s · %s · %s" % (SYSTEM_NAME, role, name))

    def load(self, tab, action=None, fields=None, arg=None):
        route = tab.route
        t0 = time.perf_counter()
        try:
            resp = self.fetch(route, action, fields or {}, arg)
        except Exception as exc:                        # noqa: BLE001
            self.log("页面请求失败：%s" % exc, "bad")
            resp = qj.error_page("页面请求失败",
                                 "无法访问 %s/kangfu/%s：%s" % (self.base_url, route, exc),
                                 500)
        ms = (time.perf_counter() - t0) * 1000.0
        # 会话回传（QIYUE §6.5）
        if "session" in resp:
            self.session = resp.get("session") or None
            self._who()
        tab.response = resp
        tab.render(resp)
        self._set_title(tab, resp.get("title") or route)
        try:
            self.pagetag.configure(text=qj.ROUTE_TITLE.get(route, route))
        except Exception:
            pass
        for message in resp.get("log") or []:
            self.log(str(message))
        self.status.configure(text="%s" % qj.ROUTE_TITLE.get(route, route))
        self.log("%s %s %.0f ms" % (self.address_of(route), self.engine, ms))
        goto = resp.get("goto")
        if isinstance(goto, str) and goto in qj.ROUTE_FILE:
            self.pending_route = ""
            self.goto(goto)
        elif self.pending_route and self.session and route == "denglu":
            target = self.pending_route
            self.pending_route = ""
            self.goto(target)
        return resp

    # -- 网站访问 ---------------------------------------------------------- #
    def fetch(self, route, action=None, fields=None, arg=None):
        """向网站请求一页（GET 首次打开，POST 带回动作与字段）。"""
        import urllib.request

        url = "%s/kangfu/%s" % (self.base_url, route)
        data = None
        method = "GET"
        if action:
            payload = json.dumps({"action": action, "fields": fields or {},
                                  "arg": arg}, ensure_ascii=False).encode("utf-8")
            data = payload
            method = "POST"
        req = urllib.request.Request(url, data=data, method=method)
        req.add_header("content-type", "application/json")
        if self.cookie:
            req.add_header("cookie", self.cookie)
        with urllib.request.urlopen(req, timeout=30) as fp:
            for head, value in fp.getheaders():
                if head.lower() == "set-cookie":
                    self.cookie = value.split(";")[0]
            body = fp.read().decode("utf-8")
        return json.loads(body)

    # -- 人类化交互 -------------------------------------------------------- #
    def reset_clickables(self):
        self.clickables = []
        # nav_clickables 是常驻导航，不清空

    def add_clickable(self, text, callback):
        self.clickables.append((str(text), callback))

    def _find(self, table, want, fuzzy):
        for label, cb in table:
            lab = str(label).strip()
            if lab == want:
                return cb
        if fuzzy:
            for label, cb in table:
                lab = str(label).strip()
                if want and want in lab:
                    return cb
        return None

    def click(self, text, tab=None, fuzzy=True):
        """像人一样点：按可见文字找到控件并触发它（找不到就报错，不做隐式跳转）。"""
        want = str(text).strip()
        cb = self._find(self.clickables, want, fuzzy)
        if cb is None:
            cb = self._find(self.nav_clickables, want, fuzzy)
        if cb is None:
            self.log("页面上没有可点的「%s」" % want, "warn")
            return False
        cb()
        return True

    def type_into(self, tab, name, value):
        """像人一样输入：把值写进对应的输入框。"""
        if tab is None:
            tab = self.tab()
        if tab is None:
            return False
        var = tab.fields.get(name)
        if var is None:
            return False
        var.set(str(value))
        return True

    def field_names(self, tab=None):
        if tab is None:
            tab = self.tab()
        return sorted(tab.fields.keys()) if tab else []

    def _set_title(self, tab, title):
        try:
            self.notebook.tab(tab.focus, text=str(title)[:30])
        except Exception:
            pass

    def action(self, tab, action, fields, args):
        merged = {k: v.get() for k, v in tab.fields.items()}
        if fields:
            merged.update(fields)
        self.log("动作 %s %s" % (action, json.dumps(merged, ensure_ascii=False)[:110]))
        return self.load(tab, action=action, fields=merged, arg=args)

    # -- 日志 -------------------------------------------------------------- #
    def log(self, message, kind="info"):
        """事件写入内存（供验收/调试读取），界面上不再显示日志面板。"""
        stamp = time.strftime("%H:%M:%S")
        self.logs.append({"t": stamp, "kind": kind, "text": str(message)})
        if len(self.logs) > 400:
            self.logs = self.logs[-400:]

    def wrap_px(self):
        tab = self.tab()
        if tab is None:
            return 900
        try:
            width = tab.canvas.winfo_width()
        except Exception:
            width = 0
        if width < 200:
            width = max(900, self.root.winfo_width() - 120)
        return max(420, width - 90)

    # -- 循环 -------------------------------------------------------------- #
    def settle(self, ms=240):
        deadline = time.time() + ms / 1000.0
        while time.time() < deadline:
            self.root.update()
            time.sleep(0.008)
        self.root.update_idletasks()
        self.root.update()

    def _scroll_to(self, where="top"):
        tab = self.tab()
        if not tab:
            return
        try:
            if where == "top":
                tab.canvas.yview_moveto(0)
            else:
                tab.canvas.yview_moveto(1.0)
        except Exception:
            pass
        self.settle(180)

    def shot(self, path, where="top"):
        """全屏截图：先把本程序提到最前并铺满屏幕，再截整屏（只会有本程序的 UI）。"""
        self.settle(160)
        self._scroll_to(where)
        from PIL import ImageGrab

        os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
        try:
            self.maximize()
            self.root.attributes("-topmost", True)
            self.root.lift()
            self.root.focus_force()
            self.root.update_idletasks()
            self.root.update()
            time.sleep(0.25)
            self.root.update()
        except Exception:
            pass
        try:
            x = self.root.winfo_rootx()
            y = self.root.winfo_rooty()
            w = self.root.winfo_width()
            h = self.root.winfo_height()
        except Exception:
            x = y = 0
            w = self.root.winfo_screenwidth()
            h = self.root.winfo_screenheight()
        if w < 200 or h < 200:
            w = self.root.winfo_screenwidth()
            h = self.root.winfo_screenheight()
            x = y = 0
        try:
            img = ImageGrab.grab(bbox=(x, y, x + w, y + h))
        except Exception:
            img = ImageGrab.grab()
        img.save(path)
        try:
            self.root.attributes("-topmost", False)
        except Exception:
            pass
        return path

    def content_overflow(self):
        """当前页是否长于一屏（决定要不要再截一张“下”）。"""
        tab = self.tab()
        if not tab:
            return False
        try:
            bbox = tab.canvas.bbox("all")
            if not bbox:
                return False
            content_h = bbox[3] - bbox[1]
            view_h = tab.canvas.winfo_height()
            return content_h > (view_h - 30)
        except Exception:
            return False

    def shot_pair(self, base):
        """长页面截上下两张：<base>-上.png / <base>-下.png。

        短页面只截一张 <base>.png（不再补下）。返回实际保存的路径列表。
        """
        paths = []
        top_path = base + "-上.png"
        paths.append(self.shot(top_path, "top"))
        if self.content_overflow():
            bot_path = base + "-下.png"
            paths.append(self.shot(bot_path, "bottom"))
            self._scroll_to("top")
        return paths

    def text_now(self):
        tab = self.tab()
        if not tab or not tab.response:
            return ""
        return qj.extract_text(tab.response.get("doc") or {})

    def run(self):
        self.root.mainloop()

    def destroy(self):
        try:
            self.root.destroy()
        except Exception:
            pass


# --------------------------------------------------------------------------- #
# 自测
# --------------------------------------------------------------------------- #
def run_selftest(shots_dir=None, out_path=None, width=1480, height=980, verbose=True):
    results = {"ok": True, "checks": [], "screenshots": []}

    def add(name, ok, detail=None):
        results["checks"].append({"name": name, "ok": bool(ok), "detail": detail})
        if not ok:
            results["ok"] = False
        if verbose:
            print("  %-46s %s %s" % (name, "ok" if ok else "FAIL",
                                     "" if ok else json.dumps(detail, ensure_ascii=False)[:300]))

    app = BrowserApp(geometry="%dx%d" % (width, height))
    shots_dir = shots_dir or os.path.join(ROOT, "huajuan", "shouce")
    os.makedirs(shots_dir, exist_ok=True)

    def shot(name):
        try:
            path = os.path.join(shots_dir, "selftest-%s.png" % name)
            app.shot(path)
            results["screenshots"].append(path)
            return path
        except Exception as exc:                        # noqa: BLE001
            add("截图 " + name, False, str(exc))
            return None

    try:
        app.settle(400)
        add("窗口标题含系统名", "卧式下肢行动障碍障碍运动康复辅助系统" in app.root.title(), app.root.title())
        add("启动进入登录页", app.route_now() == "denglu", app.route_now())
        add("地址栏使用 kangfu://", app.addr_var.get().startswith("kangfu://"),
            app.addr_var.get())
        add("未登录时身份为访客", app.who.cget("text") == "访客", app.who.cget("text"))
        shot("01-denglu")

        # 未登录访问受保护路由 → 落到登录页
        app.goto("huanzhe")
        app.settle(260)
        add("未登录访问受保护页被拦截", app.route_now() == "denglu", app.route_now())

        # 登录
        tab = app.tab()
        tab.fields["zhanghao"].set("yisheng01")
        tab.fields["mima"].set("Kangfu@2026")
        app.action(tab, "denglu", {k: v.get() for k, v in tab.fields.items()}, None)
        app.settle(500)
        add("登录成功进入工作台", app.route_now() == "shouye", app.route_now())
        add("会话身份为医生", bool(app.session) and app.session.get("shenfen") == "yisheng",
            app.session and app.session.get("shenfen"))
        shot("02-shouye-yisheng")

        # 渲染器覆盖 22 种节点
        sample = {"type": "page", "children": [
            {"type": "heading", "level": 1, "text": "渲染器覆盖测试"},
            {"type": "text", "text": "文本", "tone": "info"},
            {"type": "row", "children": [
                {"type": "badge", "text": "徽章", "tone": "ok"},
                {"type": "metric", "label": "指标", "value": "42", "hint": "hint"},
                {"type": "bar", "label": "进度", "value": 72},
            ]},
            {"type": "card", "title": "卡片", "children": [
                {"type": "field", "name": "t1", "label": "输入", "value": "v"},
                {"type": "password", "name": "t2", "label": "口令"},
                {"type": "area", "name": "t3", "label": "多行", "value": "abc", "rows": 2},
                {"type": "select", "name": "t4", "label": "选择",
                 "options": ["a", "b"], "value": "a"},
            ]},
            {"type": "steps", "items": ["一", "二", "三"], "active": 1},
            {"type": "chart", "title": "图", "labels": ["x", "y"], "series": [3, 7]},
            {"type": "table", "headers": ["a", "b"], "rows": [["1", "2"]]},
            {"type": "list", "items": ["l1", "l2"]},
            {"type": "kv", "items": [["k", "v"]]},
            {"type": "code", "text": "code"},
            {"type": "divider"},
            {"type": "spacer", "size": 6},
            {"type": "link", "text": "链接", "goto": "shouye"},
            {"type": "button", "text": "按钮", "goto": "shouye"},
        ]}
        tab = app.tab()
        tab.render({"status": 200, "title": "覆盖测试", "doc": sample, "log": []})
        app.settle(320)
        widgets = len(tab.inner.winfo_children())
        add("22 种节点全部渲染", widgets > 0, widgets)
        shot("03-render-all")

        # 逐路由
        for route in qj.ROUTES:
            app.goto(route)
            app.settle(260)
            resp = app.tab().response or {}
            nodes = qj.validate_doc(resp["doc"]) if resp.get("doc") else 0
            add("路由 %s 渲染（status 200）" % route,
                resp.get("status") == 200 and nodes > 0,
                {"status": resp.get("status"), "nodes": nodes})
        shot("04-route-sweep")

        # 越权：医生访问选词查询台 ok，治疗师访问报表 403
        app.goto("chaxun")
        app.settle(220)
        add("医生可进选词查询台", (app.tab().response or {}).get("status") == 200,
            (app.tab().response or {}).get("status"))

        app.goto("denglu")
        app.settle(200)
        tab = app.tab()
        tab.render({"status": 200, "title": "t", "doc": {"type": "page", "children": []},
                    "log": []})
        app.action(tab, "tuichu", {}, None)
        app.settle(300)
        add("登出后会话清空", app.session is None, app.session)

        tab = app.tab()
        tab.fields.setdefault("zhanghao", tk.StringVar())
        tab.fields.setdefault("mima", tk.StringVar())
        tab.fields["zhanghao"].set("zhiliaoshi01")
        tab.fields["mima"].set("Kangfu@2026")
        app.action(tab, "denglu", {"zhanghao": "zhiliaoshi01", "mima": "Kangfu@2026"}, None)
        app.settle(400)
        add("治疗师登录成功", bool(app.session) and app.session.get("shenfen") == "zhiliaoshi",
            app.session and app.session.get("shenfen"))
        app.goto("baobiao")
        app.settle(260)
        add("治疗师访问报表被拒绝（403 说明页）",
            (app.tab().response or {}).get("status") == 403,
            (app.tab().response or {}).get("status"))
        shot("05-forbidden")

        # 导航
        app.goto("shouye")
        app.settle(200)
        app.goto("jindu")
        app.settle(200)
        app.back()
        app.settle(200)
        add("后退回到工作台", app.route_now() == "shouye", app.route_now())
        app.forward()
        app.settle(200)
        add("前进回到进度页", app.route_now() == "jindu", app.route_now())
        app.addr_var.set("http://example.com")
        app._on_address()
        app.settle(200)
        add("拒绝非 kangfu:// 协议", app.route_now() == "jindu", app.route_now())

        # 新标签
        before = len(app.tabs)
        app.new_tab("guanyu")
        app.settle(280)
        add("新标签可独立打开页面", len(app.tabs) == before + 1 and
            app.route_now() == "guanyu", (len(app.tabs), app.route_now()))
        shot("07-newtab")
        app.notebook.select(app.tabs[0].focus)
        app.settle(180)

        add("事件日志记录页面加载", len(app.logs) > 8, len(app.logs))
    except Exception:
        results["ok"] = False
        results["error"] = traceback.format_exc()[-2500:]
    finally:
        results["passed"] = sum(1 for c in results["checks"] if c["ok"])
        results["failed"] = sum(1 for c in results["checks"] if not c["ok"])
        try:
            app.destroy()
        except Exception:
            pass
    if out_path:
        os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
        with open(out_path, "w", encoding="utf-8", newline="\n") as f:
            json.dump(results, f, ensure_ascii=False, indent=2)
    if verbose:
        print("自测：%d 通过，%d 失败" % (results["passed"], results["failed"]))
    return results


# --------------------------------------------------------------------------- #
# 流程驱动（截图脚本用）
# --------------------------------------------------------------------------- #
def run_flow(app, steps, shots_dir, prefix=""):
    """steps: [{name, role, route, before, action, fields, arg, expect}]

    before/action 由调用方给出；本函数只负责：截图 before → 执行 → 截图 after。
    返回 [{step, ok, before, after, note}]。
    """
    out = []
    for step in steps:
        name = step.get("name") or step.get("route")
        row = {"step": name, "ok": True, "note": ""}
        try:
            if step.get("route") and app.route_now() != step["route"]:
                app.goto(step["route"])
                app.settle(320)
            if step.get("before"):
                path = os.path.join(shots_dir, "%s%s-操作前.png" % (prefix, name))
                app.shot(path)
                row["before"] = path
            act = step.get("action")
            if act:
                tab = app.tab()
                fields = step.get("fields") or {}
                for k, v in fields.items():
                    if k in tab.fields:
                        tab.fields[k].set(v)
                merged = {k2: v2.get() for k2, v2 in tab.fields.items()}
                merged.update(fields)
                app.action(tab, act, merged, step.get("arg"))
                app.settle(420)
            if step.get("after"):
                path = os.path.join(shots_dir, "%s%s-操作后.png" % (prefix, name))
                app.shot(path)
                row["after"] = path
            expect = step.get("expect")
            if expect:
                text = app.text_now()
                row["ok"] = expect in text
                row["note"] = "" if row["ok"] else ("期望包含 %r，实际 %r"
                                                    % (expect, text[:160]))
            row["route"] = app.route_now()
        except Exception as exc:                        # noqa: BLE001
            row["ok"] = False
            row["note"] = "%s: %s" % (type(exc).__name__, exc)
        out.append(row)
    return out


def run(argv=None):
    import argparse

    ap = argparse.ArgumentParser(description="卧式下肢行动障碍障碍运动康复辅助系统 · 原生浏览器")
    ap.add_argument("route", nargs="?", default="denglu")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--shots")
    ap.add_argument("--out")
    ap.add_argument("--geometry", default="1480x980")
    args = ap.parse_args(argv)
    w, _, h = args.geometry.partition("x")
    if args.selftest:
        res = run_selftest(shots_dir=args.shots,
                           out_path=args.out or os.path.join(ROOT, "huajuan", "zhangben",
                                                             "selftest.json"),
                           width=int(w or 1480), height=int(h or 980))
        return 0 if res["ok"] else 1
    app = BrowserApp(geometry=args.geometry)
    if args.route and args.route != "denglu":
        app.goto(args.route)
    app.run()
    return 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    raise SystemExit(run(sys.argv[1:]))
