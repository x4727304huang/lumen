#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""跑通《语法手册》里列出的全部示例，逐条比对期望输出。

用法（在本文件所在目录，或任意位置）：
    python 示例/run_examples.py

解释器用随包的 Python 参考引擎：../../解释器源码/Python参考引擎/lumen.py
"""
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))          # 流明语言分发版/
ENGINE = os.path.join(ROOT, "解释器源码", "Python参考引擎", "lumen.py")

# 每项：(示例文件, 期望 stdout 行, 期望 JSON 值)
CASES = [
    ("01-hello.lum", ["你好，Lumen", "7"], None),
    ("02-fib.lum", ["55"], None),
    ("03-each.lum", ["10"], None),
    ("04-record.lum", ["ada", "2"], None),
    ("05-closure.lum", ["42"], None),
    ("06-branch.lum", ['"small"'], None),
    ("07-break.lum", None, [1, 2, 3]),
    ("08-alias.lum", ["3", "ABC", "10"], None),
]


def normalize(out):
    lines = [x.rstrip("\r") for x in out.split("\n")]
    while lines and not lines[-1].strip():
        lines.pop()
    if lines and lines[-1] == "null":
        lines.pop()
    return lines


def main():
    if not os.path.isfile(ENGINE):
        print("找不到解释器：", ENGINE)
        return 2
    ok = 0
    for name, expect_lines, expect_json in CASES:
        path = os.path.join(HERE, name)
        p = subprocess.run([sys.executable, ENGINE, "run", path], capture_output=True)
        lines = normalize(p.stdout.decode("utf-8", "replace"))
        err = p.stderr.decode("utf-8", "replace").strip()
        if expect_json is not None:
            try:
                actual = json.loads("\n".join(lines))
                good = p.returncode == 0 and actual == expect_json
                shown, expect_shown = actual, expect_json
            except Exception:
                good, shown, expect_shown = False, lines, expect_json
        else:
            good = p.returncode == 0 and lines == expect_lines
            shown, expect_shown = lines, expect_lines
        ok += 1 if good else 0
        print("%-16s %s  期望=%r 实际=%r" % (name, "PASS" if good else "FAIL", expect_shown, shown))
        if err:
            print("    stderr:", err[:200])
    print("\n结果：%d/%d PASS" % (ok, len(CASES)))
    return 0 if ok == len(CASES) else 1


if __name__ == "__main__":
    sys.exit(main())
