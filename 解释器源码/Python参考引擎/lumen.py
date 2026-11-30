#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""LUMEN — the light-path language. Python 3.11 runtime (standard library only).

A LUMEN program is a path of light: expressions shoot values forward, binding
is a reverse arrow from the right-hand value into the left-hand name
(`total ⇐ 0`), blocks are explicitly closed with `{ }`, statements end with
`;` or `◇`, records are literal "gathered objects" (`@{ k: v }`) and every
semantic has several interchangeable spellings.

Public API (SPEC §5 / §5.1–§5.4):

    LANG, VERSION, FILE_EXT
    XError(kind, message, line)
    Interpreter(host=None, out=None) -> .eval(src, module_name) .call(name, args) .globals()
    create(host=None)

CLI (SPEC §5):

    python lumen.py run <file> [<request-json>]
    python lumen.py ast <file>
    python lumen.py tokens <file>
    python lumen.py test
    python lumen.py repl
"""

import math
import os
import sys

LANG = "lumen"
VERSION = "1.0.0"
FILE_EXT = ".lum"

MAX_SAFE_INT = float(2 ** 53)


def _asset_dir(name):
    """Where this language keeps `name` ('programs', 'data', …).

    Both shipped layouts put the asset directory next to this engine file:
      workspace : <root>/lumen/{lumen.py, programs/, data/}
      standalone: <root>/{lumen.py, programs/, data/}
    """
    here = os.path.dirname(os.path.abspath(__file__))
    for cand in (os.path.join(here, name),
                 os.path.join(os.path.dirname(here), name)):
        if os.path.isdir(cand):
            return cand
    return os.path.join(here, name)


# ===========================================================================
# errors
# ===========================================================================
class XError(Exception):
    """Language level error carrying a kind, a message and an optional line."""

    def __init__(self, kind, message, line=None):
        self.kind = kind
        self.message = message
        self.line = line
        Exception.__init__(self, message)

    def __str__(self):
        return self.message


# ===========================================================================
# value model (SPEC §2)
# ===========================================================================
def is_num(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool)


def type_name(v):
    if v is None:
        return "void"
    if isinstance(v, bool):
        return "bool"
    if isinstance(v, int):
        return "int"
    if isinstance(v, float):
        return "float"
    if isinstance(v, str):
        return "string"
    if isinstance(v, list):
        return "list"
    if isinstance(v, dict):
        return "record"
    if isinstance(v, (Function, Builtin)):
        return "function"
    return "value"


def norm(x):
    """Integer-valued finite floats become ints (|x| <= 2**53)."""
    if isinstance(x, bool):
        return x
    if isinstance(x, int):
        return x
    if isinstance(x, float):
        if math.isfinite(x) and x == int(x) and abs(x) <= MAX_SAFE_INT:
            return int(x)
        return x
    return x


def truthy(v):
    if v is None:
        return False
    if isinstance(v, bool):
        return v
    if is_num(v):
        return v != 0
    if isinstance(v, (str, list, dict)):
        return len(v) > 0
    return True


def deep_eq(a, b):
    if isinstance(a, bool) or isinstance(b, bool):
        return isinstance(a, bool) and isinstance(b, bool) and a == b
    if a is None or b is None:
        return a is None and b is None
    if is_num(a) and is_num(b):
        return a == b
    if isinstance(a, str) and isinstance(b, str):
        return a == b
    if isinstance(a, list) and isinstance(b, list):
        if len(a) != len(b):
            return False
        for i in range(len(a)):
            if not deep_eq(a[i], b[i]):
                return False
        return True
    if isinstance(a, dict) and isinstance(b, dict):
        if len(a) != len(b):
            return False
        for k in a:
            if k not in b or not deep_eq(a[k], b[k]):
                return False
        return True
    if isinstance(a, (Function, Builtin)) and isinstance(b, (Function, Builtin)):
        return a is b
    return False


def deep_copy(v):
    if isinstance(v, list):
        return [deep_copy(x) for x in v]
    if isinstance(v, dict):
        out = {}
        for k in v:
            out[k] = deep_copy(v[k])
        return out
    return v


def to_json_value(v):
    """Convert language values to plain JSON-able Python values."""
    if v is None or isinstance(v, (bool, int, float, str)):
        return v
    if isinstance(v, list):
        return [to_json_value(x) for x in v]
    if isinstance(v, dict):
        out = {}
        for k in v:
            out[str(k)] = to_json_value(v[k])
        return out
    return None


# ---------------------------------------------------------------------------
# canonical number formatting — must stay byte identical with lumen.js
# ---------------------------------------------------------------------------
def float_str(x):
    if isinstance(x, bool):
        return "true" if x else "false"
    if isinstance(x, int):
        return str(x)
    if not math.isfinite(x):
        return "null"
    if x == 0:
        return "0"
    s = repr(float(x))
    neg = s[0] == "-"
    if neg:
        s = s[1:]
    exp = 0
    if "e" in s:
        mant, es = s.split("e")
        exp = int(es)
    else:
        mant = s
    if "." in mant:
        ip, fp = mant.split(".")
    else:
        ip, fp = mant, ""
    digits = (ip + fp).lstrip("0")
    exp10 = exp - len(fp)
    if digits == "":
        digits = "0"
    tz = len(digits) - len(digits.rstrip("0"))
    if tz:
        digits = digits[: len(digits) - tz]
        exp10 += tz
    if digits == "0":
        return "0"
    pointpos = len(digits) + exp10
    if -5 <= pointpos <= 21:
        if pointpos <= 0:
            body = "0." + "0" * (-pointpos) + digits
        elif pointpos >= len(digits):
            body = digits + "0" * (pointpos - len(digits))
        else:
            body = digits[:pointpos] + "." + digits[pointpos:]
    else:
        m = digits[0]
        if len(digits) > 1:
            m += "." + digits[1:]
        e = pointpos - 1
        body = m + "e" + ("+" if e >= 0 else "-") + str(abs(e))
    return ("-" if neg else "") + body


def num_str(x):
    if isinstance(x, bool):
        return "true" if x else "false"
    if isinstance(x, int):
        return str(x)
    return float_str(x)


_JSON_ESC = {
    '"': '\\"',
    "\\": "\\\\",
    "\b": "\\b",
    "\f": "\\f",
    "\n": "\\n",
    "\r": "\\r",
    "\t": "\\t",
}


def json_quote(s):
    out = ['"']
    for ch in s:
        if ch in _JSON_ESC:
            out.append(_JSON_ESC[ch])
        elif ord(ch) < 0x20:
            out.append("\\u%04x" % ord(ch))
        elif ord(ch) == 0x7F:
            out.append(ch)
        else:
            out.append(ch)
    out.append('"')
    return "".join(out)


def json_encode(v, indent=None, level=0):
    """Compact (or pretty) JSON with canonical numbers; void -> null."""
    if v is None:
        return "null"
    if isinstance(v, bool):
        return "true" if v else "false"
    if is_num(v):
        return num_str(v)
    if isinstance(v, str):
        return json_quote(v)
    if isinstance(v, (Function, Builtin)):
        return "null"
    if isinstance(v, list):
        if not v:
            return "[]"
        parts = [json_encode(x, indent, level + 1) for x in v]
        if indent is None:
            return "[" + ",".join(parts) + "]"
        pad = " " * (indent * (level + 1))
        return "[\n" + ",\n".join(pad + p for p in parts) + "\n" + " " * (indent * level) + "]"
    if isinstance(v, dict):
        if not v:
            return "{}"
        parts = []
        for k in v:
            parts.append(
                json_quote(str(k))
                + (": " if indent is not None else ":")
                + json_encode(v[k], indent, level + 1)
            )
        if indent is None:
            return "{" + ",".join(parts) + "}"
        pad = " " * (indent * (level + 1))
        return "{\n" + ",\n".join(pad + p for p in parts) + "\n" + " " * (indent * level) + "}"
    return "null"


def text_of(v):
    """text(x) semantics (SPEC §2.4)."""
    if v is None:
        return ""
    if isinstance(v, bool):
        return "true" if v else "false"
    if is_num(v):
        return num_str(v)
    if isinstance(v, str):
        return v
    if isinstance(v, (list, dict)):
        return json_encode(v)
    if isinstance(v, (Function, Builtin)):
        return "<function>"
    return str(v)


# ===========================================================================
# lexer
# ===========================================================================
SYM2 = ["⌗⌗", "⌸⌸", "⟦⟧", "**", "<=", ">=", "==", "!=", "&&", "||", ":=", "::"]

SYM1 = set(
    [
        ";", "◇", "⇐", "⇚", "⇒", "⊘", "⊚", "⊕", "⊗", "∼",
        "*", "/", "%", "+", "-", "<", ">", "=", "!", "(", ")", "[", "]",
        "{", "}", ",", ":", ".", "@", "?", "^", "✓", "✗", "␀",
        "⟦", "⟧", "⌗", "⌸", "⌹", "⌘", "Σ", "⇡", "⇣", "⇢",
        "⤷", "⇅", "∋", "⋮", "⧺", "◎", "⟳", "λ", "◫", "⏹", "⏭",
    ]
)

QUOTES = {'"': '"', "'": "'", "⟪": "⟫", "«": "»", "⟨": "⟩"}

# symbol spellings that are builtin function names
BUILTIN_SYMS = {
    "⟦⟧", "⌗", "⌘", "Σ", "⇡", "⇣", "⇢", "⤷", "⇅", "∋", "⋮", "⧺", "⌗⌗", "⌸⌸", "⌸", "⌹",
}


def _ident_start(ch):
    if ch == "_" or ("a" <= ch <= "z") or ("A" <= ch <= "Z"):
        return True
    return ord(ch) >= 0x80


def _ident_cont(ch):
    if ch == "_" or ("a" <= ch <= "z") or ("A" <= ch <= "Z") or ("0" <= ch <= "9"):
        return True
    return ord(ch) >= 0x80


def tokenize(src):
    """Tokenise LUMEN source -> [{"kind","text","line","col"}...]."""
    toks = []
    i = 0
    n = len(src)
    line = 1
    ls = 0

    def adv(k):
        nonlocal i, line, ls
        seg = src[i:i + k]
        nl = seg.count("\n")
        if nl:
            line += nl
            ls = i + seg.rfind("\n") + 1
        i += k

    while i < n:
        ch = src[i]
        if ch == "\n" or ch == "\r" or ch in " \t\x0b\x0c":
            adv(1)
            continue
        # comments: //  ///  #
        if ch == "#" or (ch == "/" and i + 1 < n and src[i + 1] == "/"):
            while i < n and src[i] != "\n":
                adv(1)
            continue
        col = i - ls + 1
        if ch in QUOTES:
            close = QUOTES[ch]
            adv(1)
            buf = []
            while True:
                if i >= n:
                    raise XError("lex", "unterminated string", line)
                c = src[i]
                if c == close:
                    adv(1)
                    break
                if c == "\\":
                    adv(1)
                    if i >= n:
                        raise XError("lex", "unterminated string", line)
                    e = src[i]
                    if e == "n":
                        buf.append("\n")
                        adv(1)
                    elif e == "t":
                        buf.append("\t")
                        adv(1)
                    elif e == "r":
                        buf.append("\r")
                        adv(1)
                    elif e == "0":
                        buf.append("\0")
                        adv(1)
                    elif e == "u":
                        hx = src[i + 1:i + 5]
                        try:
                            cp = int(hx, 16)
                        except ValueError:
                            raise XError("lex", "bad escape", line)
                        if len(hx) != 4:
                            raise XError("lex", "bad escape", line)
                        buf.append(chr(cp))
                        adv(5)
                    else:
                        buf.append(e)
                        adv(1)
                    continue
                buf.append(c)
                adv(1)
            toks.append({"kind": "str", "text": "".join(buf), "line": line, "col": col})
            continue
        # host FFI name: `store.list`
        if ch == "`":
            adv(1)
            start = i
            while i < n and src[i] != "`":
                if src[i] == "\n":
                    raise XError("lex", "unterminated host name", line)
                adv(1)
            if i >= n:
                raise XError("lex", "unterminated host name", line)
            name = src[start:i].strip()
            adv(1)
            if name == "":
                raise XError("lex", "empty host name", line)
            toks.append({"kind": "host", "text": name, "line": line, "col": col})
            continue
        # numbers
        if "0" <= ch <= "9":
            j = i
            while j < n and "0" <= src[j] <= "9":
                j += 1
            isfloat = False
            if j + 1 < n and src[j] == "." and "0" <= src[j + 1] <= "9":
                isfloat = True
                j += 1
                while j < n and "0" <= src[j] <= "9":
                    j += 1
            if j < n and (src[j] == "e" or src[j] == "E"):
                k = j + 1
                if k < n and (src[k] == "+" or src[k] == "-"):
                    k += 1
                if k < n and "0" <= src[k] <= "9":
                    isfloat = True
                    j = k
                    while j < n and "0" <= src[j] <= "9":
                        j += 1
            raw = src[i:j]
            try:
                if isfloat:
                    val = norm(float(raw))
                else:
                    val = int(raw)
                    # integers outside the safe range behave as doubles (no BigInt)
                    if abs(val) > MAX_SAFE_INT:
                        val = norm(float(raw))
            except ValueError:
                raise XError("lex", "bad number: " + raw, line)
            toks.append({"kind": "num", "text": raw, "value": val, "line": line, "col": col})
            adv(j - i)
            continue
        matched = False
        for s in SYM2:
            if src.startswith(s, i):
                toks.append({"kind": "sym", "text": s, "line": line, "col": col})
                adv(len(s))
                matched = True
                break
        if matched:
            continue
        if ch in SYM1:
            toks.append({"kind": "sym", "text": ch, "line": line, "col": col})
            adv(1)
            continue
        if _ident_start(ch):
            j = i
            while j < n and _ident_cont(src[j]):
                j += 1
            toks.append({"kind": "name", "text": src[i:j], "line": line, "col": col})
            adv(j - i)
            continue
        raise XError("lex", "unexpected character: " + ch, line)

    toks.append({"kind": "eof", "text": "<eof>", "line": line, "col": i - ls + 1})
    return toks


# ===========================================================================
# parser (SPEC §2.2)
# ===========================================================================
BIND_OPS = {"⇐", ":=", "gets", "bind", "is"}
REBIND_OPS = {"⇚", "reassign", "setv", "mut"}
PRINT_KW = {"beam", "show", "shine"}
IF_KW = {"when", "if", "whether", "?"}
ELIF_KW = {"or", "elif", "otherwise"}
ELSE_KW = {"else", "fallback", "::"}
WHILE_KW = {"repeat", "while", "◎"}
EACH_KW = {"each", "for", "every", "⟳"}
EACH_CONN = {"of", "in", "across", "within"}
DEF_KW = {"define", "def", "fn", "λ"}
RETURN_KW = {"⇒", "give", "yield", "^"}
BREAK_KW = {"break", "leave", "cut", "⊘"}
CONT_KW = {"continue", "next", "again", "⊚"}
TRUE_KW = {"true", "on", "yes"}
FALSE_KW = {"false", "off", "no"}
NIL_KW = {"nil", "null", "none", "void"}
OR_OPS = {"or", "||", "⊗"}
AND_OPS = {"and", "&&", "⊕"}
OR_NAMES = {"or"}
AND_NAMES = {"and"}
OR_SYMS = {"||", "⊗"}
AND_SYMS = {"&&", "⊕"}
NOT_NAMES = {"not"}
NOT_SYMS = {"!", "∼"}
ELIF_SYMS = set()
ELSE_SYMS = {"::"}
CMP_OPS = {"<", "<=", ">", ">=", "==", "!="}

EXPR_START_SYMS = {"(", "[", "@", "✓", "✗", "␀", "-", "!", "∼"} | BUILTIN_SYMS

def _valid_record_key(key):
    """Record keys are non-numeric strings (SPEC §2)."""
    if not isinstance(key, str) or key == "":
        return False
    s = key
    if s[0] in "+-":
        s = s[1:]
    if s == "":
        return True
    for ch in s:
        if ch < "0" or ch > "9":
            return True
    return False


class Parser:
    def __init__(self, toks):
        self.toks = toks
        self.i = 0

    # -- token helpers ---------------------------------------------------
    def peek(self, k=0):
        j = self.i + k
        return self.toks[j] if j < len(self.toks) else self.toks[-1]

    def text(self, k=0):
        return self.peek(k)["text"]

    def kind(self, k=0):
        return self.peek(k)["kind"]

    def line(self, k=0):
        return self.peek(k)["line"]

    def at(self, *texts):
        t = self.peek()
        # string/number literals must never be mistaken for operators or keywords
        if t["kind"] in ("str", "num", "host"):
            return False
        return t["text"] in texts

    def take(self):
        t = self.peek()
        self.i += 1
        return t

    def expect(self, text):
        t = self.peek()
        if not self.at(text):
            raise XError("parse", "expected " + text + " but got " + str(t["text"]), t["line"])
        self.i += 1
        return t

    def expect_name(self):
        t = self.peek()
        if t["kind"] != "name":
            raise XError("parse", "expected name but got " + str(t["text"]), t["line"])
        self.i += 1
        return t["text"]

    # -- program ---------------------------------------------------------
    def parse_program(self):
        body = self.parse_statements(None)
        if self.kind() != "eof":
            raise XError("parse", "unexpected token: " + str(self.text()), self.line())
        return {"type": "Program", "body": body}

    def _diamond_is_print(self):
        """`◇` prints when an expression follows it on the same source line."""
        t = self.peek()
        if t["kind"] != "sym" or t["text"] != "◇":
            return False
        nxt = self.peek(1)
        if nxt["kind"] == "eof":
            return False
        if nxt["line"] != t["line"]:
            return False
        return self._expr_start(1)
    def skip_terminators(self, at_start):
        """Consume statement terminators.

        `◇` is listed by SPEC §2.2 both as a terminator and as the print keyword.
        It is resolved by position:

        * where a statement may start (program/block start, or right after a
          terminator) a `◇` followed by an expression on the same line is the
          print keyword;
        * anywhere else (after a completed statement) a `◇` is a terminator, even
          when an expression follows it — `x ⇐ 1 ◇ x + 1` is a bind followed by
          the bare expression `x + 1`, and it does not print.
        """
        while True:
            t = self.peek()
            if t["kind"] != "sym":
                return
            if t["text"] == ";":
                self.i += 1
                at_start = True
            elif t["text"] == "◇" and not (at_start and self._diamond_is_print()):
                self.i += 1
                at_start = True
            else:
                return

    def _at_terminator(self):
        t = self.peek()
        if t["kind"] != "sym":
            return False
        if t["text"] == ";":
            return True
        return t["text"] == "◇"

    def _at_clause_boundary(self):
        """True when the next token may legitimately start a new clause."""
        t = self.peek()
        if t["kind"] == "eof":
            return True
        if t["kind"] == "sym" and t["text"] == "}":
            return True
        if t["kind"] == "name" and (t["text"] in ELIF_KW or t["text"] in ELSE_KW):
            return True
        if t["kind"] == "sym" and t["text"] in ELSE_SYMS:
            return True
        return False

    def parse_statements(self, end):
        body = []
        at_start = True
        while True:
            before = self.i
            self.skip_terminators(at_start)
            if self.i != before:
                at_start = True
            if end is not None and self.at(end):
                break
            if self.kind() == "eof":
                break
            st = self.parse_statement()
            body.append(st)
            at_start = False
            if not (self._at_terminator() or self._at_clause_boundary()):
                # a block-shaped statement may omit its trailing `;`
                if st["type"] in ("If", "While", "Each", "FuncDef"):
                    continue
                raise XError("parse", "expected ; or ◇ after statement", self.line())
        return body



    def parse_block(self):
        t = self.peek()
        if t["text"] != "{":
            raise XError("parse", "expected { but got " + str(t["text"]), t["line"])
        self.i += 1
        body = self.parse_statements("}")
        self.expect("}")
        return {"type": "Block", "body": body}

    def parse_params(self):
        self.expect("(")
        params = []
        while not self.at(")"):
            params.append(self.expect_name())
            if self.at(","):
                self.i += 1
                continue
            if not self.at(")"):
                raise XError("parse", "expected , or ) in parameter list", self.line())
        self.expect(")")
        return params

    def _arrow_ahead(self, pos):
        """Toks[pos] is '('; true when its matching ')' is immediately before '{'.

        Only SYMBOL tokens count as parentheses: a string literal whose content
        is "(" or ")" must not corrupt the depth, otherwise
        `when (not (x == "(")) { … }` fails to parse.
        """
        if pos >= len(self.toks) or self.toks[pos]["text"] != "(" \
                or self.toks[pos]["kind"] != "sym":
            return False
        depth = 0
        j = pos
        while j < len(self.toks):
            t = self.toks[j]
            if t["kind"] == "eof":
                return False
            if t["kind"] == "sym" and t["text"] == "(":
                depth += 1
            elif t["kind"] == "sym" and t["text"] == ")":
                depth -= 1
                if depth == 0:
                    if j + 1 < len(self.toks):
                        return self.toks[j + 1]["text"] == "{"
                    return False
            j += 1
        return False

    def _expr_start(self, k):
        t = self.peek(k)
        if t["kind"] in ("num", "str", "host"):
            return True
        if t["kind"] == "name":
            return t["text"] not in ELIF_KW and t["text"] not in ELSE_KW and t["text"] not in ("and", "or")
        return t["text"] in EXPR_START_SYMS

    # -- statements ------------------------------------------------------
    def parse_statement(self):
        t = self.peek()
        txt = t["text"]
        k = t["kind"]
        if k == "sym" and (txt == ";" or txt == "◇"):
            # `◇` doubles as the statement terminator and as the print keyword
            if txt == "◇" and self._diamond_is_print():
                self.i += 1
                return {"type": "Print", "value": self.parse_expr(), "line": t["line"]}
            self.i += 1
            return {"type": "Empty"}
        if k == "name":
            nxt = self.peek(1)
            ntxt = nxt["text"]
            if ntxt in BIND_OPS and nxt["kind"] in ("sym", "name"):
                if self._arrow_ahead(self.i + 2):
                    self.i += 2
                    params = self.parse_params()
                    body = self.parse_block()
                    return {
                        "type": "FuncDef",
                        "name": txt,
                        "params": params,
                        "body": body,
                        "form": "arrow",
                        "line": t["line"],
                    }
                self.i += 2
                return {"type": "Bind", "name": txt, "value": self.parse_expr(), "line": t["line"]}
            if ntxt in REBIND_OPS and nxt["kind"] in ("sym", "name"):
                self.i += 2
                return {"type": "Reassign", "name": txt, "value": self.parse_expr(), "line": t["line"]}
            if txt in DEF_KW:
                self.i += 1
                name = self.expect_name()
                params = self.parse_params() if self.at("(") else []
                body = self.parse_block()
                return {
                    "type": "FuncDef",
                    "name": name,
                    "params": params,
                    "body": body,
                    "form": "prefix",
                    "line": t["line"],
                }
            if txt in PRINT_KW:
                self.i += 1
                return {"type": "Print", "value": self.parse_expr(), "line": t["line"]}
            if txt in IF_KW:
                return self.parse_if()
            if txt in WHILE_KW:
                return self.parse_while()
            if txt in EACH_KW:
                return self.parse_each()
            if txt in RETURN_KW:
                self.i += 1
                return {"type": "Return", "value": self.parse_expr(), "line": t["line"]}
            if txt in BREAK_KW and ntxt != "(":
                self.i += 1
                return {"type": "Break", "line": t["line"]}
            if txt in CONT_KW and ntxt != "(":
                self.i += 1
                return {"type": "Continue", "line": t["line"]}
        elif k == "sym":
            if txt in IF_KW:
                return self.parse_if()
            if txt in WHILE_KW:
                return self.parse_while()
            if txt in EACH_KW:
                return self.parse_each()
            if txt in RETURN_KW:
                self.i += 1
                return {"type": "Return", "value": self.parse_expr(), "line": t["line"]}
            if txt in BREAK_KW:
                self.i += 1
                return {"type": "Break", "line": t["line"]}
            if txt in CONT_KW:
                self.i += 1
                return {"type": "Continue", "line": t["line"]}
            if txt in PRINT_KW:
                self.i += 1
                return {"type": "Print", "value": self.parse_expr(), "line": t["line"]}
            if txt == "λ":
                self.i += 1
                name = self.expect_name()
                params = self.parse_params() if self.at("(") else []
                body = self.parse_block()
                return {
                    "type": "FuncDef",
                    "name": name,
                    "params": params,
                    "body": body,
                    "form": "prefix",
                    "line": t["line"],
                }
        return {"type": "ExprStmt", "expr": self.parse_expr(), "line": t["line"]}

    def _cond(self):
        if self.at("("):
            return self.parse_paren_expr()
        return self.parse_expr()

    def parse_paren_expr(self):
        self.expect("(")
        e = self.parse_expr()
        self.expect(")")
        return e

    def parse_if(self):
        line = self.line()
        self.i += 1
        branches = []
        branches.append({"cond": self._cond(), "body": self.parse_block()})
        while self.op_is(ELIF_SYMS, ELIF_KW):
            self.i += 1
            branches.append({"cond": self._cond(), "body": self.parse_block()})
        else_block = None
        if self.op_is(ELSE_SYMS, ELSE_KW):
            self.i += 1
            else_block = self.parse_block()
        return {"type": "If", "branches": branches, "else": else_block, "line": line}

    def parse_while(self):
        line = self.line()
        self.i += 1
        cond = self._cond()
        body = self.parse_block()
        return {"type": "While", "cond": cond, "body": body, "line": line}

    def parse_each(self):
        line = self.line()
        self.i += 1
        var = self.expect_name()
        if not self.op_is(EACH_CONN, EACH_CONN):
            raise XError("parse", "expected loop connector but got " + str(self.text()), self.line())
        self.i += 1
        iterable = self.parse_expr()
        body = self.parse_block()
        return {"type": "Each", "var": var, "iter": iterable, "body": body, "line": line}

    # -- expressions -----------------------------------------------------
    def op_is(self, syms, names=()):
        """True when the current token is one of the given operator spellings."""
        t = self.peek()
        if t["kind"] == "sym":
            return t["text"] in syms
        if t["kind"] == "name":
            return t["text"] in names
        return False

    def parse_expr(self):
        return self.parse_or()

    def parse_or(self):
        left = self.parse_and()
        while self.op_is(OR_SYMS, OR_NAMES):
            self.i += 1
            left = {"type": "Logical", "op": "or", "left": left, "right": self.parse_and()}
        return left

    def parse_and(self):
        left = self.parse_cmp()
        while self.op_is(AND_SYMS, AND_NAMES):
            self.i += 1
            left = {"type": "Logical", "op": "and", "left": left, "right": self.parse_cmp()}
        return left

    def parse_cmp(self):
        left = self.parse_add()
        while self.op_is(CMP_OPS):
            op = self.peek()["text"]
            self.i += 1
            left = {"type": "Binary", "op": op, "left": left, "right": self.parse_add()}
        return left

    def parse_add(self):
        left = self.parse_mul()
        while self.op_is({"+", "-"}):
            op = self.peek()["text"]
            self.i += 1
            left = {"type": "Binary", "op": op, "left": left, "right": self.parse_mul()}
        return left

    def parse_mul(self):
        left = self.parse_pow()
        while self.op_is({"*", "/", "%"}):
            op = self.peek()["text"]
            self.i += 1
            left = {"type": "Binary", "op": op, "left": left, "right": self.parse_pow()}
        return left

    def parse_pow(self):
        left = self.parse_unary()
        if self.op_is({"**"}):
            self.i += 1
            return {"type": "Binary", "op": "**", "left": left, "right": self.parse_pow()}
        return left

    def parse_unary(self):
        t = self.peek()
        txt = t["text"]
        if t["kind"] == "sym" and txt in NOT_SYMS:
            self.i += 1
            return {"type": "Unary", "op": "not", "operand": self.parse_unary()}
        if t["kind"] == "name" and txt in NOT_NAMES:
            self.i += 1
            return {"type": "Unary", "op": "not", "operand": self.parse_unary()}
        if t["kind"] == "sym" and txt == "-":
            self.i += 1
            return {"type": "Unary", "op": "-", "operand": self.parse_unary()}
        return self.parse_postfix()

    def parse_postfix(self):
        e = self.parse_primary()
        while True:
            if self.at("."):
                self.i += 1
                e = {"type": "Field", "obj": e, "name": self.expect_name()}
            elif self.at("["):
                self.i += 1
                idx = self.parse_expr()
                self.expect("]")
                e = {"type": "Index", "obj": e, "index": idx}
            elif self.at("("):
                e = {"type": "Call", "callee": e, "args": self.parse_args()}
            else:
                break
        return e

    def parse_args(self):
        self.expect("(")
        args = []
        while not self.at(")"):
            args.append(self.parse_expr())
            if self.at(","):
                self.i += 1
                continue
            if not self.at(")"):
                raise XError("parse", "expected , or ) in argument list", self.line())
        self.expect(")")
        return args

    def parse_primary(self):
        t = self.peek()
        txt = t["text"]
        k = t["kind"]
        if k == "num":
            self.i += 1
            return {"type": "Number", "value": t["value"]}
        if k == "str":
            self.i += 1
            return {"type": "Str", "value": t["text"]}
        if k == "host":
            self.i += 1
            args = self.parse_args() if self.at("(") else []
            return {"type": "HostCall", "name": t["text"], "args": args, "line": t["line"]}
        if k == "name":
            self.i += 1
            if txt in TRUE_KW:
                return {"type": "Bool", "value": True}
            if txt in FALSE_KW:
                return {"type": "Bool", "value": False}
            if txt in NIL_KW:
                return {"type": "Nil"}
            return {"type": "Name", "name": txt, "line": t["line"]}
        if txt == "(":
            if self._arrow_ahead(self.i):
                params = self.parse_params()
                body = self.parse_block()
                return {"type": "Lambda", "params": params, "body": body, "line": t["line"]}
            self.i += 1
            e = self.parse_expr()
            self.expect(")")
            return e
        if txt == "[":
            self.i += 1
            items = []
            while not self.at("]"):
                items.append(self.parse_expr())
                if self.at(","):
                    self.i += 1
            self.expect("]")
            return {"type": "List", "items": items}
        if txt == "@":
            self.i += 1
            self.expect("{")
            entries = []
            while not self.at("}"):
                kt = self.peek()
                if kt["kind"] not in ("str", "name"):
                    raise XError("parse", "expected record key but got " + str(kt["text"]), kt["line"])
                key = kt["text"]
                self.i += 1
                if not _valid_record_key(key):
                    raise XError("type", "bad-record-key: " + key, kt["line"])
                self.expect(":")
                entries.append([key, self.parse_expr()])
                if self.at(","):
                    self.i += 1
            self.expect("}")
            return {"type": "Record", "entries": entries}
        if txt == "✓":
            self.i += 1
            return {"type": "Bool", "value": True}
        if txt == "✗":
            self.i += 1
            return {"type": "Bool", "value": False}
        if txt == "␀":
            self.i += 1
            return {"type": "Nil"}
        if txt in BUILTIN_SYMS:
            self.i += 1
            return {"type": "Name", "name": txt, "line": t["line"]}
        raise XError("parse", "unexpected token: " + str(txt), t["line"])


def parse(toks):
    return Parser(toks).parse_program()


def clean_source(src):
    """Strip a leading UTF-8 BOM and normalise CRLF/CR line endings."""
    if src and src[0] == "\ufeff":
        src = src[1:]
    return src.replace("\r\n", "\n").replace("\r", "\n")


def parse_source(src):
    return parse(tokenize(clean_source(src)))


# ===========================================================================
# runtime values
# ===========================================================================
class Function:
    __slots__ = ("name", "params", "body", "closure")

    def __init__(self, name, params, body, closure):
        self.name = name
        self.params = params
        self.body = body
        self.closure = closure


class Builtin:
    __slots__ = ("name", "fn")

    def __init__(self, name, fn):
        self.name = name
        self.fn = fn


class _Return(Exception):
    def __init__(self, value):
        self.value = value


class _Break(Exception):
    pass


class _Continue(Exception):
    pass


class _Missing:
    pass


_MISSING = _Missing()


class Env:
    __slots__ = ("vars", "parent")

    def __init__(self, parent=None):
        self.vars = {}
        self.parent = parent

    def has(self, name):
        e = self
        while e is not None:
            if name in e.vars:
                return True
            e = e.parent
        return False

    def get(self, name):
        e = self
        while e is not None:
            if name in e.vars:
                return e.vars[name]
            e = e.parent
        return _MISSING

    def define(self, name, value):
        self.vars[name] = value

    def assign(self, name, value, line):
        e = self
        while e is not None:
            if name in e.vars:
                e.vars[name] = value
                return
            e = e.parent
        raise XError("name", "undefined: " + name, line)


# ===========================================================================
# host bridge (§4 default implementation)
# ===========================================================================
def _iso_now():
    import datetime

    d = datetime.datetime.now(datetime.timezone.utc)
    return d.strftime("%Y-%m-%dT%H:%M:%S.") + "%03dZ" % (d.microsecond // 1000)


def default_host(out):
    store = {}
    emitted = []

    def bad(msg):
        raise XError("host", "store: " + msg)

    def get_coll(name):
        if not isinstance(name, str) or name == "":
            bad("collection must be a non-empty string")
        return store.setdefault(name, [])

    def as_key(k):
        if isinstance(k, bool):
            bad("bad key")
        if isinstance(k, int):
            return k
        if isinstance(k, float) and math.isfinite(k) and k == int(k):
            return int(k)
        if isinstance(k, str):
            try:
                return int(k.strip())
            except ValueError:
                bad("bad key: " + k)
        bad("bad key")
        return 0

    def as_rec(v):
        if not isinstance(v, dict):
            bad("record expected")
        return v

    def rec_id(r):
        v = r.get("id")
        if isinstance(v, bool) or not isinstance(v, (int, float)):
            return None
        return v

    def store_list(collection):
        return deep_copy(get_coll(collection))

    def store_get(collection, key):
        k = as_key(key)
        for r in get_coll(collection):
            if rec_id(r) == k:
                return deep_copy(r)
        return None

    def store_put(collection, record):
        rec = deep_copy(as_rec(record))
        coll = get_coll(collection)
        rid = rec_id(rec)
        if rid is not None:
            for i in range(len(coll)):
                if rec_id(coll[i]) == rid:
                    coll[i] = rec
                    return deep_copy(rec)
        mx = 0
        for r in coll:
            v = rec_id(r)
            if v is not None and v > mx:
                mx = int(v)
        rec["id"] = mx + 1
        coll.append(rec)
        return deep_copy(rec)

    def store_patch(collection, key, changes):
        k = as_key(key)
        ch = as_rec(changes)
        coll = get_coll(collection)
        for i in range(len(coll)):
            if rec_id(coll[i]) == k:
                merged = deep_copy(coll[i])
                for ck in ch:
                    merged[ck] = deep_copy(ch[ck])
                merged["id"] = k
                coll[i] = merged
                return deep_copy(merged)
        return None

    def store_remove(collection, key):
        k = as_key(key)
        coll = get_coll(collection)
        for i in range(len(coll)):
            if rec_id(coll[i]) == k:
                del coll[i]
                return True
        return False

    def store_count(collection):
        return len(get_coll(collection))

    def store_clear(collection):
        coll = get_coll(collection)
        n = len(coll)
        del coll[:]
        return n

    def lib_say(text):
        out(text_of(text))
        return None

    def lib_emit(payload):
        emitted.append(deep_copy(payload))
        return None

    # -- introspection host functions (SPEC §4.2) -------------------------
    # A fresh interpreter per call, sharing only this host, so that programs can
    # evaluate a spelling in a clean environment (zoo) or drive another program
    # (selftest). The host process may override these with its own.
    def lang_eval(source):
        if not isinstance(source, str):
            raise XError("host", "source-must-be-string", None)
        fresh = Interpreter(host=host_dict, out=outside)
        return to_json_value(fresh.eval(source, "lang.eval"))

    def lang_run(file_name, fn, args):
        import os

        if not isinstance(file_name, str) or not isinstance(fn, str):
            raise XError("host", "bad-lang-run", None)
        if args is None:
            args = []
        if not isinstance(args, list):
            raise XError("host", "args-must-be-list", None)
        path = os.path.join(_asset_dir("programs"), file_name)
        if not os.path.isfile(path):
            raise XError("host", "program-not-found:" + file_name, None)
        with open(path, "r", encoding="utf-8") as fh:
            src = fh.read()
        fresh = Interpreter(host=host_dict, out=outside)
        fresh.eval(src, file_name)
        return fresh.call(fn, args)

    def lang_names():
        return []

    host_dict = {
        "store.list": store_list,
        "store.get": store_get,
        "store.put": store_put,
        "store.patch": store_patch,
        "store.remove": store_remove,
        "store.count": store_count,
        "store.clear": store_clear,
        "clock.now": _iso_now,
        "lib.say": lib_say,
        "lib.emit": lib_emit,
        "lang.eval": lang_eval,
        "lang.run": lang_run,
        "lang.names": lang_names,
    }
    outside = out
    return host_dict, emitted


# ===========================================================================
# builtins (§2.4 LUMEN column)
# ===========================================================================
def _arity(name, args, n, line, optional=0):
    if len(args) < n - optional or len(args) > n:
        raise XError(
            "type", "arity: " + name + " expects " + str(n) + " arguments, got " + str(len(args)), line
        )


def _num_arg(name, args, i, line):
    v = args[i]
    if not is_num(v):
        raise XError("type", "type-error: " + name + " expects number, got " + type_name(v), line)
    return v


def _str_arg(name, args, i, line):
    v = args[i]
    if not isinstance(v, str):
        raise XError("type", "type-error: " + name + " expects string, got " + type_name(v), line)
    return v


def _list_arg(name, args, i, line):
    v = args[i]
    if not isinstance(v, list):
        raise XError("type", "type-error: " + name + " expects list, got " + type_name(v), line)
    return v


def _rec_arg(name, args, i, line):
    v = args[i]
    if not isinstance(v, dict):
        raise XError("type", "type-error: " + name + " expects record, got " + type_name(v), line)
    return v


def char_list(s):
    return list(s)


def parse_number_str(s):
    t = s.strip()
    if t == "":
        return _MISSING
    body = t[1:] if t[0] in "+-" else t
    if body == "":
        return _MISSING
    seen_digit = False
    seen_dot = False
    seen_exp = False
    for idx, ch in enumerate(body):
        if "0" <= ch <= "9":
            seen_digit = True
        elif ch == "." and not seen_dot and not seen_exp:
            seen_dot = True
        elif (ch == "e" or ch == "E") and not seen_exp and seen_digit:
            nxt = body[idx + 1] if idx + 1 < len(body) else ""
            if nxt in ("+", "-") and idx + 2 < len(body):
                nxt = body[idx + 2]
            if nxt and "0" <= nxt <= "9":
                seen_exp = True
            else:
                return _MISSING
        else:
            return _MISSING
    if not seen_digit:
        return _MISSING
    try:
        f = float(t)
    except ValueError:
        return _MISSING
    if not math.isfinite(f):
        return _MISSING
    return norm(f)


def cmp_strings(a, b):
    pa = [ord(c) for c in a]
    pb = [ord(c) for c in b]
    i = 0
    while i < len(pa) and i < len(pb):
        if pa[i] != pb[i]:
            return -1 if pa[i] < pb[i] else 1
        i += 1
    if len(pa) == len(pb):
        return 0
    return -1 if len(pa) < len(pb) else 1


def cmp_values(a, b, line):
    if is_num(a) and is_num(b):
        if a < b:
            return -1
        if a > b:
            return 1
        return 0
    if isinstance(a, str) and isinstance(b, str):
        return cmp_strings(a, b)
    raise XError("type", "type-error: cannot compare " + type_name(a) + " with " + type_name(b), line)


def slice_bounds(n, start, end, line):
    if start is None:
        s = 0
    elif is_num(start):
        s = int(start)
    else:
        raise XError("type", "type-error: slice start must be number", line)
    if end is None:
        e = n
    elif is_num(end):
        e = int(end)
    else:
        raise XError("type", "type-error: slice end must be number or void", line)
    if s < 0:
        s += n
    if e < 0:
        e += n
    if s < 0:
        s = 0
    if s > n:
        s = n
    if e < 0:
        e = 0
    if e > n:
        e = n
    if e < s:
        e = s
    return s, e


def _b_len(interp, args, line):
    _arity("len", args, 1, line)
    v = args[0]
    if isinstance(v, (str, list, dict)):
        return len(v)
    raise XError("type", "type-error: len expects string/list/record, got " + type_name(v), line)


def _b_text(interp, args, line):
    _arity("text", args, 1, line)
    return text_of(args[0])


def _b_number(interp, args, line):
    _arity("number", args, 1, line)
    v = args[0]
    if is_num(v):
        return norm(v)
    if isinstance(v, str):
        r = parse_number_str(v)
        if r is _MISSING:
            raise XError("type", "not-a-number: " + v, line)
        return r
    raise XError("type", "not-a-number: " + text_of(v), line)


def _b_norm(interp, args, line):
    _arity("norm", args, 1, line)
    v = args[0]
    if is_num(v):
        return norm(v)
    if isinstance(v, str):
        r = parse_number_str(v)
        return v if r is _MISSING else r
    return v


def _b_lower(interp, args, line):
    _arity("lower", args, 1, line)
    return _str_arg("lower", args, 0, line).lower()


def _b_upper(interp, args, line):
    _arity("upper", args, 1, line)
    return _str_arg("upper", args, 0, line).upper()


def _b_split(interp, args, line):
    _arity("split", args, 2, line)
    s = _str_arg("split", args, 0, line)
    sep = _str_arg("split", args, 1, line)
    if sep == "":
        return char_list(s)
    return s.split(sep)


def _b_join(interp, args, line):
    _arity("join", args, 2, line)
    lst = _list_arg("join", args, 0, line)
    return _str_arg("join", args, 1, line).join([text_of(x) for x in lst])


def _b_contains(interp, args, line):
    _arity("contains", args, 2, line)
    hay, needle = args[0], args[1]
    if isinstance(hay, str):
        if not isinstance(needle, str):
            raise XError("type", "type-error: contains(string) expects string needle", line)
        return needle in hay
    if isinstance(hay, list):
        for x in hay:
            if deep_eq(x, needle):
                return True
        return False
    if isinstance(hay, dict):
        if not isinstance(needle, str):
            raise XError("type", "type-error: contains(record) expects string key", line)
        return needle in hay
    raise XError("type", "type-error: contains expects string/list/record, got " + type_name(hay), line)


def _b_keys(interp, args, line):
    _arity("keys", args, 1, line)
    return list(_rec_arg("keys", args, 0, line).keys())


def _b_values(interp, args, line):
    _arity("values", args, 1, line)
    rec = _rec_arg("values", args, 0, line)
    return [rec[k] for k in rec]


def _b_append(interp, args, line):
    _arity("append", args, 2, line)
    out = list(_list_arg("append", args, 0, line))
    out.append(args[1])
    return out


def _b_slice(interp, args, line):
    _arity("slice", args, 3, line, optional=1)
    v = args[0]
    start = args[1]
    end = args[2] if len(args) > 2 else None
    if isinstance(v, str):
        s, e = slice_bounds(len(v), start, end, line)
        return v[s:e]
    if isinstance(v, list):
        s, e = slice_bounds(len(v), start, end, line)
        return v[s:e]
    raise XError("type", "type-error: slice expects string/list, got " + type_name(v), line)


def _b_sort(interp, args, line):
    _arity("sort", args, 1, line)
    lst = _list_arg("sort", args, 0, line)
    if not lst:
        return []
    allnum = all(is_num(x) for x in lst)
    if allnum:
        return [norm(x) for x in sorted(lst, key=lambda z: float(z))]
    if all(isinstance(x, str) for x in lst):
        return sorted(lst, key=lambda z: [ord(c) for c in z])
    raise XError("type", "type-error: sort expects all numbers or all strings", line)


def _b_sum(interp, args, line):
    _arity("sum", args, 1, line)
    lst = _list_arg("sum", args, 0, line)
    total = 0
    isfloat = False
    for x in lst:
        if not is_num(x):
            raise XError("type", "type-error: sum expects numbers, got " + type_name(x), line)
        total = total + x
        if isinstance(x, float):
            isfloat = True
    return norm(float(total)) if isfloat else norm(total)


def _b_setfield(interp, args, line):
    _arity("setfield", args, 3, line)
    rec = _rec_arg("setfield", args, 0, line)
    key = args[1]
    if not isinstance(key, str):
        raise XError("type", "type-error: setfield key must be string, got " + type_name(key), line)
    out = {}
    for k in rec:
        out[k] = rec[k]
    out[key] = args[2]
    return out


def _b_json(interp, args, line):
    _arity("json", args, 1, line)
    return json_encode(args[0])


def _b_kind(interp, args, line):
    """LUMEN extension: report a value's type name (handy for defensive programs)."""
    _arity("kind", args, 1, line)
    return type_name(args[0])


def _b_attempt(interp, args, line):
    """LUMEN extension: call a zero-argument function, capturing language errors.

    Returns @{ ok: true, value: v } or @{ ok: false, error: msg, kind: kind }.
    The alias zoo and the program self-test need to report failures instead of
    aborting the request, and LUMEN has no exception syntax of its own.
    """
    _arity("attempt", args, 1, line)
    fn = args[0]
    try:
        value = interp.apply(fn, [], line)
    except XError as e:
        return {"ok": False, "error": e.message, "kind": e.kind}
    except _Return as r:  # pragma: no cover - defensive
        value = r.value
    return {"ok": True, "value": value}


BUILTIN_DEFS = [
    (["len", "length", "size", "⟦⟧"], _b_len),
    (["text", "str", "string", "render"], _b_text),
    (["number", "num", "parse", "⌗"], _b_number),
    (["norm", "smooth", "calm", "⇢"], _b_norm),
    (["lower", "soft", "down", "⇣"], _b_lower),
    (["upper", "loud", "up", "⇡"], _b_upper),
    (["split", "cleave", "cut", "⋮"], _b_split),
    (["join", "stitch", "glue", "⧺"], _b_join),
    (["has", "contains", "holds", "∋"], _b_contains),
    (["keys", "fields", "facets", "⌸"], _b_keys),
    (["values", "contents", "beats", "⌹"], _b_values),
    (["push", "append", "add", "⤷"], _b_append),
    (["slice", "carve", "range", "⌗⌗"], _b_slice),
    (["sort", "order", "rank", "⇅"], _b_sort),
    (["sum", "total", "tally", "Σ"], _b_sum),
    (["assoc", "setfield", "with", "⌸⌸"], _b_setfield),
    (["json", "freeze", "serial", "⌘"], _b_json),
    (["kind", "typeof", "type"], _b_kind),
    (["attempt", "try", "capture"], _b_attempt),
]


def build_builtins():
    out = {}
    for names, fn in BUILTIN_DEFS:
        for nm in names:
            out[nm] = Builtin(nm, fn)
    return out


BUILTIN_ALIASES = [
    ["len", "length", "size", "⟦⟧"],
    ["text", "str", "string", "render"],
    ["number", "num", "parse", "⌗"],
    ["norm", "smooth", "calm", "⇢"],
    ["lower", "soft", "down", "⇣"],
    ["upper", "loud", "up", "⇡"],
    ["split", "cleave", "cut", "⋮"],
    ["join", "stitch", "glue", "⧺"],
    ["has", "contains", "holds", "∋"],
    ["keys", "fields", "facets", "⌸"],
    ["values", "contents", "beats", "⌹"],
    ["push", "append", "add", "⤷"],
    ["slice", "carve", "range", "⌗⌗"],
    ["sort", "order", "rank", "⇅"],
    ["sum", "total", "tally", "Σ"],
    ["assoc", "setfield", "with", "⌸⌸"],
    ["json", "freeze", "serial", "⌘"],
    ["kind", "typeof", "type"],
    ["attempt", "try", "capture"],
]


# ===========================================================================
# interpreter
# ===========================================================================
class Interpreter:
    def __init__(self, host=None, out=None):
        self.out = out if out is not None else (lambda s: print(s))
        # host functions must follow `out` even when the embedder swaps it later
        dflt, emitted = default_host(lambda s: self.out(s))
        self.emitted = emitted
        if host:
            for k in host:
                dflt[k] = host[k]
        self.host = dflt
        self.builtins = build_builtins()
        self.global_env = Env(None)
        self.last_value = None
        self.module_name = "main"

    # -- public API ------------------------------------------------------
    def eval(self, source, module_name="main"):
        """Evaluate a whole module; return the module result (SPEC §5.1)."""
        ast = parse_source(source)
        self.module_name = module_name
        last_return = _MISSING
        last_expr = _MISSING
        for st in ast["body"]:
            try:
                v = self.exec_stmt(st, self.global_env)
            except _Return as r:
                last_return = r.value
                continue
            except _Break:
                raise XError("runtime", "break outside loop", st.get("line"))
            except _Continue:
                raise XError("runtime", "continue outside loop", st.get("line"))
            if st["type"] == "ExprStmt":
                last_expr = v
        if last_return is not _MISSING:
            self.last_value = last_return
        elif last_expr is not _MISSING:
            self.last_value = last_expr
        else:
            self.last_value = None
        return self.last_value

    def call(self, name, args=None):
        if args is None:
            args = []
        fn = self.global_env.get(name)
        if fn is _MISSING:
            raise XError("name", "undefined: " + name, None)
        return to_json_value(self.apply(fn, [deep_copy(to_lang_value(a)) for a in args], None))

    def globals(self):
        out = {}
        for k in self.global_env.vars:
            v = self.global_env.vars[k]
            if isinstance(v, (Function, Builtin)):
                out[k] = {"__fn__": v.name}
            else:
                out[k] = deep_copy(v)
        return out

    # -- statements ------------------------------------------------------
    def exec_block(self, stmts, env):
        last = None
        for st in stmts:
            last = self.exec_stmt(st, env)
        return last

    def exec_stmt(self, st, env):
        t = st["type"]
        line = st.get("line")
        if t == "Bind":
            v = self.eval_expr(st["value"], env)
            env.define(st["name"], v)
            return v
        if t == "Reassign":
            v = self.eval_expr(st["value"], env)
            env.assign(st["name"], v, line)
            return v
        if t == "Print":
            v = self.eval_expr(st["value"], env)
            self.out(text_of(v))
            return None
        if t == "ExprStmt":
            return self.eval_expr(st["expr"], env)
        if t == "FuncDef":
            fn = Function(st["name"], st["params"], st["body"], env)
            env.define(st["name"], fn)
            return fn
        if t == "Return":
            raise _Return(self.eval_expr(st["value"], env))
        if t == "Break":
            raise _Break()
        if t == "Continue":
            raise _Continue()
        if t == "If":
            for br in st["branches"]:
                if truthy(self.eval_expr(br["cond"], env)):
                    return self.exec_block(br["body"]["body"], Env(env))
            if st["else"] is not None:
                return self.exec_block(st["else"]["body"], Env(env))
            return None
        if t == "While":
            while truthy(self.eval_expr(st["cond"], env)):
                try:
                    self.exec_block(st["body"]["body"], Env(env))
                except _Break:
                    break
                except _Continue:
                    continue
            return None
        if t == "Each":
            iterable = self.eval_expr(st["iter"], env)
            if isinstance(iterable, list):
                seq = list(iterable)
            elif isinstance(iterable, dict):
                seq = list(iterable.keys())
            elif isinstance(iterable, str):
                seq = char_list(iterable)
            else:
                raise XError("type", "type-error: cannot iterate " + type_name(iterable), line)
            for item in seq:
                scope = Env(env)
                scope.define(st["var"], item)
                try:
                    self.exec_block(st["body"]["body"], scope)
                except _Break:
                    break
                except _Continue:
                    continue
            return None
        raise XError("runtime", "unknown statement: " + str(t), line)

    # -- expressions -----------------------------------------------------
    def eval_expr(self, node, env):
        t = node["type"]
        line = node.get("line")
        if t == "Number" or t == "Str" or t == "Bool":
            return node["value"]
        if t == "Nil":
            return None
        if t == "Name":
            v = env.get(node["name"])
            if v is not _MISSING:
                return v
            b = self.builtins.get(node["name"])
            if b is not None:
                return b
            raise XError("name", "undefined: " + node["name"], line)
        if t == "List":
            return [self.eval_expr(x, env) for x in node["items"]]
        if t == "Record":
            rec = {}
            for pair in node["entries"]:
                rec[pair[0]] = self.eval_expr(pair[1], env)
            return rec
        if t == "Lambda":
            return Function("<lambda>", node["params"], node["body"], env)
        if t == "Field":
            return self.get_field(self.eval_expr(node["obj"], env), node["name"], line)
        if t == "Index":
            return self.get_index(
                self.eval_expr(node["obj"], env), self.eval_expr(node["index"], env), line
            )
        if t == "Unary":
            v = self.eval_expr(node["operand"], env)
            if node["op"] == "-":
                if not is_num(v):
                    raise XError("type", "type-error: unary - expects number, got " + type_name(v), line)
                return norm(-v)
            return not truthy(v)
        if t == "Logical":
            left = self.eval_expr(node["left"], env)
            if node["op"] == "and":
                if not truthy(left):
                    return False
                return truthy(self.eval_expr(node["right"], env))
            if truthy(left):
                return True
            return truthy(self.eval_expr(node["right"], env))
        if t == "Binary":
            left = self.eval_expr(node["left"], env)
            right = self.eval_expr(node["right"], env)
            return self.binop(node["op"], left, right, line)
        if t == "HostCall":
            return self.call_host(
                node["name"], [self.eval_expr(a, env) for a in node["args"]], line
            )
        if t == "Call":
            return self.eval_call(node, env, line)
        raise XError("runtime", "unknown expression: " + str(t), line)

    def flatten_name(self, node):
        t = node["type"]
        if t == "Name":
            return node["name"]
        if t == "Field":
            base = self.flatten_name(node["obj"])
            return None if base is None else base + "." + node["name"]
        return None

    def eval_call(self, node, env, line):
        dotted = self.flatten_name(node["callee"])
        if dotted is not None and "." in dotted:
            root = dotted.split(".")[0]
            if dotted in self.host and not env.has(root):
                return self.call_host(
                    dotted, [self.eval_expr(a, env) for a in node["args"]], line
                )
        callee = self.eval_expr(node["callee"], env)
        return self.apply(callee, [self.eval_expr(a, env) for a in node["args"]], line)

    def get_field(self, obj, name, line):
        if obj is None:
            return None
        if isinstance(obj, dict):
            return obj.get(name)
        raise XError("type", "type-error: cannot read field " + name + " of " + type_name(obj), line)

    def get_index(self, obj, idx, line):
        if obj is None:
            return None
        if isinstance(obj, list):
            return self._seq_index(obj, idx, "list", line)
        if isinstance(obj, str):
            return self._seq_index(char_list(obj), idx, "string", line)
        if isinstance(obj, dict):
            if not isinstance(idx, str):
                raise XError("type", "type-error: record key must be string, got " + type_name(idx), line)
            return obj.get(idx)
        raise XError("type", "type-error: cannot index " + type_name(obj), line)

    def _seq_index(self, seq, idx, what, line):
        if not is_num(idx):
            raise XError("type", "type-error: " + what + " index must be number, got " + type_name(idx), line)
        i = int(idx)
        if i < 0:
            i += len(seq)
        if i < 0 or i >= len(seq):
            return None
        return seq[i]

    def apply(self, callee, args, line):
        if isinstance(callee, Function):
            if len(args) != len(callee.params):
                raise XError(
                    "type",
                    "arity: " + callee.name + " expects " + str(len(callee.params))
                    + " arguments, got " + str(len(args)),
                    line,
                )
            env = Env(callee.closure)
            for i in range(len(callee.params)):
                env.define(callee.params[i], args[i])
            try:
                return self.exec_block(callee.body["body"], env)
            except _Return as r:
                return r.value
            except _Break:
                raise XError("runtime", "break outside loop", line)
            except _Continue:
                raise XError("runtime", "continue outside loop", line)
        if isinstance(callee, Builtin):
            return callee.fn(self, args, line)
        raise XError("type", "type-error: not-callable: " + type_name(callee), line)

    # -- operators -------------------------------------------------------
    def binop(self, op, a, b, line):
        if op == "==":
            return deep_eq(a, b)
        if op == "!=":
            return not deep_eq(a, b)
        if op == "+":
            if isinstance(a, str) and isinstance(b, str):
                return a + b
            if isinstance(a, list) and isinstance(b, list):
                return a + b
            return self.arith(op, a, b, line)
        if op in ("-", "*", "/", "%", "**"):
            return self.arith(op, a, b, line)
        if op in ("<", "<=", ">", ">="):
            c = cmp_values(a, b, line)
            if op == "<":
                return c < 0
            if op == "<=":
                return c <= 0
            if op == ">":
                return c > 0
            return c >= 0
        raise XError("runtime", "unknown operator: " + op, line)

    def arith(self, op, a, b, line):
        if not (is_num(a) and is_num(b)):
            raise XError("type", "type-error: " + type_name(a) + " " + op + " " + type_name(b), line)
        both_int = isinstance(a, int) and isinstance(b, int)
        if op == "/":
            if b == 0:
                raise XError("runtime", "divide-by-zero", line)
            return norm(a / b)
        if op == "%":
            if b == 0:
                raise XError("runtime", "divide-by-zero", line)
            if both_int:
                q = abs(a) // abs(b)
                if (a < 0) != (b < 0):
                    q = -q
                r = a - q * b
                return norm(float(r)) if abs(r) > MAX_SAFE_INT else r
            # IEEE 754 remainder, like JavaScript's `%` (sign follows the dividend)
            return norm(math.fmod(float(a), float(b)))
        if op == "**":
            try:
                r = math.pow(float(a), float(b))
            except OverflowError:
                r = float("inf")
            except ValueError:
                r = float("nan")
            return norm(r)
        if op == "+":
            r = a + b
        elif op == "-":
            r = a - b
        elif op == "*":
            r = a * b
        else:
            raise XError("runtime", "unknown operator: " + op, line)
        if both_int:
            if abs(r) <= MAX_SAFE_INT:
                return r
            return norm(float(r))
        return norm(float(r))

    # -- host ------------------------------------------------------------
    def call_host(self, name, args, line):
        fn = self.host.get(name)
        if fn is None:
            raise XError("host", "unknown-host: " + name, line)
        plain = []
        for a in args:
            if isinstance(a, (Function, Builtin)):
                raise XError("host", "host: function argument not allowed", line)
            plain.append(to_json_value(deep_copy(a)))
        try:
            result = fn(*plain)
        except XError:
            raise
        except Exception as e:  # noqa: BLE001 - host errors must never crash the engine
            msg = str(e) or e.__class__.__name__
            raise XError("host", "host-error: " + name + ": " + msg, line)
        if isinstance(result, (Function, Builtin)):
            raise XError("host", "host: function return not allowed", line)
        return to_lang_value(deep_copy(result))


def to_lang_value(v):
    """JSON in -> language value (ints stay ints, floats stay floats)."""
    if v is None or isinstance(v, (bool, int, float, str)):
        return v
    if isinstance(v, list):
        return [to_lang_value(x) for x in v]
    if isinstance(v, dict):
        out = {}
        for k in v:
            out[str(k)] = to_lang_value(v[k])
        return out
    return None


def create(host=None):
    return Interpreter(host)


# ===========================================================================
# self test
# ===========================================================================
def run_selftest(verbose=True):
    results = []

    def check(name, fn):
        try:
            fn()
            results.append((name, True, ""))
        except AssertionError as e:
            results.append((name, False, str(e) or "assertion failed"))
        except XError as e:
            results.append((name, False, "XError(" + e.kind + "): " + e.message))
        except Exception as e:  # noqa: BLE001
            results.append((name, False, e.__class__.__name__ + ": " + str(e)))

    def ev(src, host=None):
        return create(host).eval(src)

    def logs_of(src, host=None):
        logs = []
        it = create(host)
        it.out = logs.append
        it.eval(src)
        return logs

    def eq(actual, expected, what=""):
        if not deep_eq(actual, expected):
            raise AssertionError(
                (what + ": " if what else "")
                + "expected " + json_encode(expected) + " got " + json_encode(actual)
            )

    def raises(src, kind, host=None):
        try:
            create(host).eval(src)
        except XError as e:
            if e.kind != kind:
                raise AssertionError("expected kind " + kind + " got " + e.kind + ": " + e.message)
            return
        raise AssertionError("expected XError(" + kind + ") but no error")

    def jerr(fn, kind):
        try:
            fn()
        except XError as e:
            if e.kind != kind:
                raise AssertionError("expected kind " + kind + " got " + e.kind + ": " + e.message)
            return
        raise AssertionError("expected XError(" + kind + ") but no error")

    # ---- literals & value model --------------------------------------
    check("literal-numbers", lambda: eq(ev("1 + 2 * 3;"), 7)
          or eq(ev("3.5 * 2;"), 7)
          or eq(ev("7 / 2;"), 3.5)
          or eq(ev("6 / 2;"), 3)
          or eq(ev("2 ** 10;"), 1024)
          or eq(ev("2 ** -1;"), 0.5)
          or eq(ev("7 % 3;"), 1)
          or eq(ev("-7 % 3;"), -1))

    def literals():
        eq(ev('"a" + \'b\' + ⟪c⟫;'), "abc")
        eq(ev('"a\\nb";'), "a\nb")
        eq(ev("[1, 2, 3];"), [1, 2, 3])
        eq(ev("✓;"), True)
        eq(ev("on;"), True)
        eq(ev("yes;"), True)
        eq(ev("✗;"), False)
        eq(ev("off;"), False)
        eq(ev("no;"), False)
        eq(ev("␀;"), None)
        eq(ev("nil;"), None)
        eq(ev("null;"), None)
        eq(ev("none;"), None)
        eq(ev("void;"), None)
    check("literal-aliases", literals)

    def records():
        eq(ev('@{ a: 1, "b": 2 };'), {"a": 1, "b": 2})
        eq(ev("@{ a: 1 }.a;"), 1)
        eq(ev('@{ a: 1 }["a"];'), 1)
        eq(ev("keys(@{ z: 1, a: 2, m: 3 });"), ["z", "a", "m"])
        eq(ev("json(@{ z: 1, a: 2 });"), '{"z":1,"a":2}')
        jerr(lambda: ev('@{ "12": 1 };'), "type")
    check("record-literals", records)

    # ---- binding / rebinding aliases ---------------------------------
    def binding():
        it = create()
        it.eval("a ⇐ 1; b := 2; c gets 3; d bind 4; e is 5;")
        g = it.globals()
        eq([g["a"], g["b"], g["c"], g["d"], g["e"]], [1, 2, 3, 4, 5])
        it.eval("x ⇐ 0; x ⇚ 1; x reassign 2; x setv 3; x mut 4;")
        eq(it.globals()["x"], 4)
    check("bind-aliases", binding)

    # ---- printing -----------------------------------------------------
    def printing():
        eq(logs_of("beam 1; show 2; shine 3; ◇ 4;"), ["1", "2", "3", "4"])
        eq(logs_of('beam "x"; beam ✓; beam ␀; beam 3.5;'), ["x", "true", "", "3.5"])
        # `◇` is both the terminator and the print keyword: position decides.
        # At a statement start it prints; after a statement it terminates.
        eq(logs_of("◇ 3 ◇"), ["3"])
        logs = []
        it = create()
        it.out = logs.append
        eq(it.eval("x ⇐ 2 ◇ x + 1 ◇"), 3)
        eq(logs, [])
        logs = []
        it2 = create()
        it2.out = logs.append
        eq(it2.eval("◇ 1 + 2 ◇"), None)
        eq(logs, ["3"])
        eq(logs_of("x ⇐ 1 ◇ x + 1;"), [])
    check("print-aliases", printing)

    # ---- if / elif / else aliases -------------------------------------
    def branches():
        src = (
            'f ⇐ (n) { when (n < 0) { ⇒ "neg"; } or (n == 0) { ⇒ "zero"; } else { ⇒ "pos"; } };\n'
            'g ⇐ (n) { if (n < 0) { ⇒ "neg"; } elif (n == 0) { ⇒ "zero"; } fallback { ⇒ "pos"; } };\n'
            'h ⇐ (n) { whether (n < 0) { ⇒ "neg"; } otherwise (n == 0) { ⇒ "zero"; } :: { ⇒ "pos"; } };\n'
            'k ⇐ (n) { ? (n < 0) { ⇒ "neg"; } or (n == 0) { ⇒ "zero"; } else { ⇒ "pos"; } };\n'
            "[f(-1), f(0), f(1), g(-1), g(0), g(1), h(-1), h(0), h(1), k(-1), k(0), k(1)];"
        )
        eq(ev(src), ["neg", "zero", "pos"] * 4)
    check("if-aliases", branches)

    # ---- loops --------------------------------------------------------
    def loops():
        src = (
            "t ⇐ 0; i ⇐ 0;\n"
            "repeat (i < 5) { t ⇚ t + i; i ⇚ i + 1; }\n"
            "j ⇐ 0; while (j < 3) { t ⇚ t + 100; j ⇚ j + 1; }\n"
            "k ⇐ 0; ◎ (k < 2) { t ⇚ t + 1000; k ⇚ k + 1; }\n"
            "t;"
        )
        eq(ev(src), 0 + 1 + 2 + 3 + 4 + 300 + 2000)
        eq(
            ev(
                "s ⇐ 0; each x of [1,2,3] { s ⇚ s + x; } for y in [10,20] { s ⇚ s + y; } "
                "every z across [100] { s ⇚ s + z; } s;"
            ),
            136,
        )
        eq(ev("s ⇐ 0; each c in ⟪abc⟫ { s ⇚ s + 1; } s;"), 3)
        eq(ev("s ⇐ \"\"; each k across @{ a: 1, b: 2 } { s ⇚ s + k; } s;"), "ab")
    check("loops", loops)

    def loop_control():
        for brk, cnt in (("break", "continue"), ("leave", "next"), ("cut", "again"), ("⊘", "⊚")):
            src = (
                "s ⇐ 0; each x of [1,2,3,4,5] { when (x == 3) { "
                + cnt + "; } when (x == 5) { " + brk + "; } s ⇚ s + x; } s;"
            )
            eq(ev(src), 1 + 2 + 4, brk + "/" + cnt)
    check("loop-control", loop_control)

    # ---- functions, both styles, all return spellings -----------------
    def functions():
        for src in (
            "add ⇐ (a, b) { ⇒ a + b; }; add(2, 3);",
            "add := (a, b) { ⇒ a + b; }; add(2, 3);",
            "add is (a, b) { ⇒ a + b; }; add(2, 3);",
            "define add(a, b) { ⇒ a + b; }; add(2, 3);",
            "def add(a, b) { ⇒ a + b; }; add(2, 3);",
            "fn add(a, b) { ⇒ a + b; }; add(2, 3);",
            "λ add(a, b) { ⇒ a + b; }; add(2, 3);",
            "define add(a, b) { give a + b; }; add(2, 3);",
            "define add(a, b) { yield a + b; }; add(2, 3);",
            "define add(a, b) { ^ a + b; }; add(2, 3);",
            "define add(a, b) { ^ a + b }; add(2, 3);",
        ):
            eq(ev(src), 5, src)
        eq(ev("fib ⇐ (n) { when (n < 2) { ⇒ n; } ⇒ fib(n-1) + fib(n-2); }; fib(15);"), 610)
        eq(ev("make ⇐ (n) { ⇒ (m) { ⇒ n + m; }; }; add5 ⇐ make(5); add5(3);"), 8)
        eq(ev("x ⇐ 10; f ⇐ () { ⇒ x; }; f();"), 10)
    check("function-styles", functions)

    # ---- SPEC §2.2 example -------------------------------------------
    SPEC_EXAMPLE = """// 光路示例
add ⇐ (a, b) {
  ⇒ a + b;
};

fib ⇐ (n) {
  when (n < 2) { ⇒ n; }
  ⇒ fib(n - 1) + fib(n - 2);
};

total ⇐ 0;
each i of [1, 2, 3, 4] {
  total ⇚ total + i;
}
beam total;

post ⇐ @{ title: "hi", score: 0 };
post ⇚ setfield(post, "score", post.score + 1);
beam text(post.score);
"""

    def spec_example():
        it = create()
        logs = []
        it.out = logs.append
        it.eval(SPEC_EXAMPLE)
        eq(logs, ["10", "1"])
        eq(it.call("add", [2, 3]), 5)
        eq(it.call("fib", [10]), 55)
    check("spec-2.2-example", spec_example)

    # ---- operators ----------------------------------------------------
    def operators():
        eq(ev("[1 == 1.0, \"a\" == \"a\", [1,[2]] == [1,[2]], @{a:1,b:2} == @{b:2,a:1}];"),
           [True, True, True, True])
        eq(ev("[1 == 2, nil == ␀, \"1\" == 1, [] == @{}];"), [False, True, False, False])
        eq(ev("[not ✓, ! ✗, ∼ true];"), [False, True, False])
        eq(ev("[true and false, true or false, ✓ ⊕ ✓, ✗ ⊗ ✗, ✓ && ✗, ✗ || ✓];"),
           [False, True, True, False, False, True])
        eq(ev("1 + 2 * 3 ** 2;"), 19)
        eq(ev("2 ** 3 ** 2;"), 512)
        eq(ev('"ab" + "cd";'), "abcd")
        eq(ev("[1] + [2, 3];"), [1, 2, 3])
        eq(ev('[1 < 2, "a" < "b", 2 >= 2, 3 != 4];'), [True, True, True, True])
        eq(ev("[1,2,3][-1];"), 3)
        eq(ev('"hey"[1];'), "e")
        eq(ev("@{a:1}.missing;"), None)
        eq(ev("[1,2][9];"), None)
    check("operators", operators)

    # ---- builtin alias table -----------------------------------------
    def builtin_aliases():
        cases = [
            ("len", '[len("abc"), length("abcd"), size("ab"), ⟦⟧("a")];', [3, 4, 2, 1]),
            ("text", "[text(12), str(12), string(12), render(12)];", ["12"] * 4),
            ("number", '[number("12"), num("3.5"), parse("1e3"), ⌗("7")];', [12, 3.5, 1000, 7]),
            ("norm", '[norm(3.0), smooth("4.0"), calm("x"), ⇢("2")];', [3, 4, "x", 2]),
            ("lower", '[lower("AB"), soft("AB"), down("AB"), ⇣("AB")];', ["ab"] * 4),
            ("upper", '[upper("ab"), loud("ab"), up("ab"), ⇡("ab")];', ["AB"] * 4),
            ("split", '[split("a,b", ","), cleave("a,b", ","), cut("a,b", ","), ⋮("ab", "")];',
             [["a", "b"], ["a", "b"], ["a", "b"], ["a", "b"]]),
            ("join", '[join(["a","b"], "-"), stitch(["a","b"], "-"), glue(["a","b"], "-"), ⧺(["a","b"], "-")];',
             ["a-b"] * 4),
            ("contains", '[has("abc", "b"), contains([1,2], 2), holds(@{a:1}, "a"), ∋("xyz", "y")];',
             [True, True, True, True]),
            ("keys", '[keys(@{a:1,b:2}), fields(@{a:1,b:2}), facets(@{a:1}), ⌸(@{a:1})];',
             [["a", "b"], ["a", "b"], ["a"], ["a"]]),
            ("values", "[values(@{a:1,b:2}), contents(@{a:1}), beats(@{a:9}), ⌹(@{a:9})];",
             [[1, 2], [1], [9], [9]]),
            ("append", "[push([1],2), append([1],2), add([1],2), ⤷([1],2)];",
             [[1, 2], [1, 2], [1, 2], [1, 2]]),
            ("slice", '[slice("abcd",1,3), carve([1,2,3,4],1,3), range("abcd",1,nil), ⌗⌗([1,2,3],1,nil)];',
             ["bc", [2, 3], "bcd", [2, 3]]),
            ("sort", "[sort([3,1,2]), order([3,1,2]), rank([3,1,2]), ⇅([3,1,2])];",
             [[1, 2, 3]] * 4),
            ("sum", "[sum([1,2,3]), total([1,2,3]), tally([1,2,3]), Σ([1,2,3])];", [6] * 4),
            ("setfield",
             '[assoc(@{a:1}, "b", 2), setfield(@{a:1}, "b", 2), with(@{a:1}, "b", 2), ⌸⌸(@{a:1}, "b", 2)];',
             [{"a": 1, "b": 2}] * 4),
            ("json", '[json(@{a:1}), freeze(@{a:1}), serial(@{a:1}), ⌘(@{a:1})];', ['{"a":1}'] * 4),
        ]
        for name, src, expected in cases:
            eq(ev(src), expected, name)
    check("builtin-aliases", builtin_aliases)

    # ---- blocks, comments, terminators, module result -----------------
    def syntax():
        src = (
            "# hash comment\n"
            "// slash comment\n"
            "/// triple slash comment\n"
            "x ⇐ 1;\n"
            ";;\n"
            "y ⇐ 2 ◇\n"
            "z ⇐ x + y;\n"
        )
        eq(ev(src), None)
        eq(ev("1 + 1;"), 2)
        eq(ev("1 + 1"), 2)
        eq(ev("⇒ 5;"), 5)
        eq(ev("x ⇐ 0; while (x < 3) { x ⇚ x + 1; } ⇒ x;"), 3)
        eq(ev("when (true) { 1; };"), None)
        eq(ev("f ⇐ () { ⇒ 1; }; f();"), 1)
        eq(ev("f ⇐ () { ⇒ 1 } 2; f();"), 1)
        eq(ev("7;"), 7)
        eq(ev("if (false) { 1; } else { 2; }"), None)
        eq(ev("when (false) { 1; }"), None)
        eq(ev("x ⇐ 1; x + 1;"), 2)
        eq(ev("x ⇐ 1; x + 1; ⇒ 9;"), 9)
    check("blocks-comments-module-result", syntax)

    # ---- errors -------------------------------------------------------
    def errors():
        raises("1 +;", "parse")
        raises("x;", "name")
        raises('1 + "a";', "type")
        raises("1 / 0;", "runtime")
        raises("1 % 0;", "runtime")
        raises('sort([1, "a"]);', "type")
        raises('number("abc");', "type")
        raises("f ⇐ (a) { ⇒ a; }; f();", "type")
        raises("undefined_fn(1);", "name")
        raises("break;", "runtime")
        raises("1 2;", "parse")
        raises('"unterminated;', "lex")
        jerr(lambda: create().eval("x ⇐ 1; y ⇚ 2;"), "name")
    check("errors", errors)

    # ---- host bridge --------------------------------------------------
    def host():
        it = create()
        said = []
        it.out = said.append
        it.eval('store.put("posts", @{ title: "a" }); store.put("posts", @{ title: "b" });')
        eq(it.eval('store.count("posts");'), 2)
        eq(it.eval('store.get("posts", 2);'), {"title": "b", "id": 2})
        eq(it.eval('store.patch("posts", 1, @{ score: 3 });'), {"title": "a", "id": 1, "score": 3})
        eq(it.eval('store.remove("posts", 1);'), True)
        eq(it.eval('store.count("posts");'), 1)
        eq(it.eval('store.clear("posts");'), 1)
        eq(it.eval("store.count(\"posts\");"), 0)
        eq(it.eval('`store.list`("posts");'), [])
        now = it.eval("clock.now();")
        if not isinstance(now, str) or len(now) != 24 or not now.endswith("Z"):
            raise AssertionError("clock.now shape: " + str(now))
        it.eval('lib.say("hello"); lib.emit(@{ a: 1 });')
        eq(said, ["hello"])
        eq(it.emitted, [{"a": 1}])
        eq(len(it.eval('`clock.now`();')), 24)
        jerr(lambda: create().eval("`store.list`(1);"), "host")
    check("host-bridge", host)

    # ---- canonical JSON / text ---------------------------------------
    def json_text():
        eq(json_encode(1.0), "1")
        eq(json_encode(3.5), "3.5")
        eq(json_encode(0.1), "0.1")
        eq(json_encode(1e21), "1e+21")
        eq(json_encode(1e-7), "1e-7")
        eq(json_encode(0.00001), "0.00001")
        eq(json_encode([1, 2.0, None, True, "x"]), '[1,2,null,true,"x"]')
        eq(json_encode({"a": [1, {"b": "c"}]}), '{"a":[1,{"b":"c"}]}')
        eq(text_of(None), "")
        eq(text_of(True), "true")
        eq(text_of(1.0), "1")
        eq(text_of([1, 2]), "[1,2]")
        eq(text_of({"a": 1}), '{"a":1}')
        eq(text_of("héllo"), "héllo")
        eq(ev("text(1e3);"), "1000")
    check("json-text-canonical", json_text)

    # ---- value model details -----------------------------------------
    def values():
        eq(ev("sum([1, 2.5]);"), 3.5)
        eq(ev("sum([]);"), 0)
        eq(ev("sort([]);"), [])
        eq(ev('sort(["b", "a"]);'), ["a", "b"])
        eq(ev("push([1], [2]);"), [1, [2]])
        eq(ev("norm(2.0);"), 2)
        eq(ev('norm("3.5");'), 3.5)
        eq(ev("[len([1,2,3]), len(@{a:1}), len(⟪héllo⟫)];"), [3, 1, 5])
        eq(ev("[1 == true, 0 == false, true == true];") if False else
           ev("[1 == true, 0 == false, true == true];"), [False, False, True])
        eq(ev("keys(@{}) ;") if False else ev("keys(@{});"), [])
        eq(ev("[] + [];"), [])
    check("value-model", values)

    passed = 0
    failed = 0
    for name, ok, detail in results:
        if ok:
            passed += 1
            if verbose:
                print("ok   " + name)
        else:
            failed += 1
            print("FAIL " + name + ": " + detail)
    if verbose:
        print("%d passed, %d failed" % (passed, failed))
    return 0 if failed == 0 else 1


# ===========================================================================
# CLI (§5)
# ===========================================================================
def _read_file(path):
    with open(path, "r", encoding="utf-8") as fh:
        return fh.read()


def _emit(s):
    sys.stdout.write(s)
    if not s.endswith("\n"):
        sys.stdout.write("\n")


def _err_payload(e):
    return {"error": {"kind": e.kind, "message": e.message, "line": e.line}}


def _cli_ast_json(ast):
    return json_encode(_plain(ast), indent=2)


def _plain(v):
    if isinstance(v, dict):
        return {str(k): _plain(v[k]) for k in v}
    if isinstance(v, list):
        return [_plain(x) for x in v]
    if isinstance(v, (bool, int, float, str)) or v is None:
        return v
    return str(v)


def _repl_incomplete(e):
    """判断这次 parse 错误是不是“输入还没写完”（用于多行块续行）。"""
    if e.kind != "parse":
        return False
    msg = e.message or ""
    return "<eof>" in msg or "unterminated" in msg or "end of" in msg


def repl():
    """交互式求值：有状态、支持多行块、:help / :quit / :clear。"""
    it = create()
    tty = False
    try:
        tty = sys.stdin.isatty()
    except Exception:  # noqa: BLE001
        tty = False
    if tty:
        print("Lumen 1.0.0（Python 参考引擎）交互式求值")
        print("输入表达式回车；多行块自动续行；:help 看命令与 ASCII 别名，Ctrl+Z 回车退出。\n")
    buf = []
    while True:
        if tty:
            sys.stdout.write("... " if buf else "> ")
            sys.stdout.flush()
        line = sys.stdin.readline()
        if line == "":
            break
        line = line.rstrip("\r\n")
        if not buf and line.startswith(":"):
            c = line.strip()
            if c in (":quit", ":q", ":exit"):
                break
            if c == ":help":
                print(":help 显示本帮助；:quit 退出；:clear 清空当前多行缓冲")
                print("直接输入表达式，例如：1 + 2；绑定 total 用 bind；打印用 beam")
                print("符号不好打时用 ASCII 别名（控制台字体缺箭头字形也能用）：")
                print("  bind / gets / is   绑定（符号版是双线左箭头）")
                print("  mut / reassign     重绑（符号版是双线右箭头）")
                print("  give / yield / ^   返回（符号版是双线右长箭头）")
                print("  beam / show / shine  打印（符号版是菱形）")
                print("  when / if / ?      分支； while / repeat 循环； each ... of 遍历")
                print("  def / define / fn  函数； attempt / try 捕获错误")
                continue
            if c == ":clear":
                buf.clear()
                print("已清空")
                continue
            print("未知命令：%s（可试 :help）" % line)
            continue
        buf.append(line)
        src = "\n".join(buf)
        try:
            _emit(json_encode(to_json_value(it.eval(src))))
            buf.clear()
        except XError as e:
            if _repl_incomplete(e):
                continue
            _emit(json_encode(_err_payload(e)))
            buf.clear()
    if tty:
        print()
    return 0


def main(argv):
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8")
        except Exception:  # noqa: BLE001
            pass
    if not argv:
        return repl()
    cmd = argv[0]
    try:
        if cmd == "run":
            if len(argv) < 2:
                raise XError("runtime", "usage: run <file> [request-json]", None)
            src = _read_file(argv[1])
            it = create()
            it.eval(src, argv[1])
            if len(argv) > 2:
                import json as _json

                req = _json.loads(argv[2])
                resp = it.call("handle", [req])
                _emit(json_encode(resp, indent=2))
            else:
                _emit(json_encode(to_json_value(it.last_value), indent=2))
            return 0
        if cmd == "ast":
            if len(argv) < 2:
                raise XError("runtime", "usage: ast <file>", None)
            _emit(_cli_ast_json(parse_source(_read_file(argv[1]))))
            return 0
        if cmd == "tokens":
            if len(argv) < 2:
                raise XError("runtime", "usage: tokens <file>", None)
            toks = tokenize(clean_source(_read_file(argv[1])))
            out = [{"kind": t["kind"], "text": t["text"], "line": t["line"], "col": t["col"]}
                   for t in toks]
            _emit(json_encode(out, indent=2))
            return 0
        if cmd == "test":
            return run_selftest(True)
        if cmd == "repl":
            return repl()
        sys.stderr.write("unknown command: " + cmd + "\n")
        return 2
    except XError as e:
        _emit(json_encode(_err_payload(e), indent=2))
        return 1
    except FileNotFoundError as e:
        _emit(json_encode(_err_payload(XError("runtime", "file-not-found: " + str(e), None)), indent=2))
        return 1
    except Exception as e:  # noqa: BLE001
        _emit(json_encode(_err_payload(XError("runtime", e.__class__.__name__ + ": " + str(e), None)),
                          indent=2))
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
