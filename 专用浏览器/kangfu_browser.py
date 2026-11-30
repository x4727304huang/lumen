#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""kangfu_browser.py — 卧式下肢行动障碍障碍运动康复辅助系统 · 原生浏览器入口。

    python qiao/kangfu_browser.py                  # 打开窗口（kangfu://denglu）
    python qiao/kangfu_browser.py shouye           # 直接进某个路由
    python qiao/kangfu_browser.py --selftest       # 无交互自测 + 截图
    python qiao/kangfu_browser.py --selftest --shots huajuan/shouce --out huajuan/zhangben/selftest.json

页面来自 yemian/*.lum（Lumen 程序返回的文档树），不是 HTML。
"""
from __future__ import annotations

import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import kangfu_core  # noqa: E402

if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    raise SystemExit(kangfu_core.run(sys.argv[1:]))
