/* LUMEN — the light-path language. JavaScript engine (ES2018, no DOM, no eval).
 *
 * A LUMEN program is a path of light: expressions shoot values forward, binding
 * is a reverse arrow from the right-hand value into the left-hand name
 * (`total ⇐ 0`), blocks are explicitly closed with `{ }`, statements end with
 * `;` or `◇`, records are literal "gathered objects" (`@{ k: v }`) and every
 * semantic has several interchangeable spellings.
 *
 * Public API (SPEC §6):
 *
 *     LUMEN = { LANG, VERSION, FILE_EXT, XError, create(host), Interpreter }
 *     new Interpreter(host?) ; .eval(source, moduleName?) ; .call(name, args?) ; .globals()
 *
 * Behaviour is byte-identical to lumen/lumen.py (same source -> same JSON).
 */
(function (root) {
  "use strict";

  var LANG = "lumen";
  var VERSION = "1.0.0";
  var FILE_EXT = ".lum";
  var MAX_SAFE_INT = 9007199254740992; /* 2 ** 53 */

  /* ====================================================================== *
   * errors
   * ====================================================================== */
  function XError(kind, message, line) {
    if (!(this instanceof XError)) return new XError(kind, message, line);
    this.name = "XError";
    this.kind = kind;
    this.message = message;
    this.line = line === undefined ? null : line;
    this.stack = new Error(message).stack;
  }
  XError.prototype = Object.create(Error.prototype);
  XError.prototype.constructor = XError;
  XError.prototype.toString = function () { return this.message; };

  /* ====================================================================== *
   * value model (SPEC §2)
   * ====================================================================== */
  function isNum(v) { return typeof v === "number"; }
  function isInt(v) { return typeof v === "number" && isFinite(v) && Math.floor(v) === v; }
  function isPlainRecord(v) {
    return v !== null && typeof v === "object" && !Array.isArray(v) && !isFn(v) && !isBuiltin(v);
  }
  function isFn(v) { return !!(v && v.__lumenFn === true); }
  function isBuiltin(v) { return !!(v && v.__lumenBuiltin === true); }

  function typeName(v) {
    if (v === null || v === undefined) return "void";
    if (typeof v === "boolean") return "bool";
    if (typeof v === "number") return isInt(v) ? "int" : "float";
    if (typeof v === "string") return "string";
    if (Array.isArray(v)) return "list";
    if (isFn(v) || isBuiltin(v)) return "function";
    if (typeof v === "object") return "record";
    return "value";
  }

  function norm(x) {
    if (typeof x !== "number") return x;
    if (isFinite(x) && Math.floor(x) === x && Math.abs(x) <= MAX_SAFE_INT) {
      return x === 0 ? 0 : x; /* -0 -> 0 */
    }
    return x;
  }

  function truthy(v) {
    if (v === null || v === undefined) return false;
    if (typeof v === "boolean") return v;
    if (typeof v === "number") return v !== 0;
    if (typeof v === "string") return v.length > 0;
    if (Array.isArray(v)) return v.length > 0;
    if (typeof v === "object") return Object.keys(v).length > 0;
    return true;
  }

  function hasOwn(o, k) { return Object.prototype.hasOwnProperty.call(o, k); }

  function deepEq(a, b) {
    if (typeof a === "boolean" || typeof b === "boolean") {
      return typeof a === "boolean" && typeof b === "boolean" && a === b;
    }
    if (a === null || a === undefined || b === null || b === undefined) {
      return (a === null || a === undefined) && (b === null || b === undefined);
    }
    if (typeof a === "number" && typeof b === "number") return a === b;
    if (typeof a === "string" && typeof b === "string") return a === b;
    if (Array.isArray(a) && Array.isArray(b)) {
      if (a.length !== b.length) return false;
      for (var i = 0; i < a.length; i++) if (!deepEq(a[i], b[i])) return false;
      return true;
    }
    if (isPlainRecord(a) && isPlainRecord(b)) {
      var ka = Object.keys(a), kb = Object.keys(b);
      if (ka.length !== kb.length) return false;
      for (var j = 0; j < ka.length; j++) {
        if (!hasOwn(b, ka[j])) return false;
        if (!deepEq(a[ka[j]], b[ka[j]])) return false;
      }
      return true;
    }
    if ((isFn(a) || isBuiltin(a)) && (isFn(b) || isBuiltin(b))) return a === b;
    return false;
  }

  function deepCopy(v) {
    if (Array.isArray(v)) {
      var arr = new Array(v.length);
      for (var i = 0; i < v.length; i++) arr[i] = deepCopy(v[i]);
      return arr;
    }
    if (isPlainRecord(v)) {
      var out = {};
      var keys = Object.keys(v);
      for (var j = 0; j < keys.length; j++) out[keys[j]] = deepCopy(v[keys[j]]);
      return out;
    }
    return v;
  }

  function toJsonValue(v) {
    if (v === null || v === undefined) return null;
    if (typeof v === "boolean" || typeof v === "number" || typeof v === "string") {
      return typeof v === "number" ? norm(v) : v;
    }
    if (Array.isArray(v)) {
      var arr = new Array(v.length);
      for (var i = 0; i < v.length; i++) arr[i] = toJsonValue(v[i]);
      return arr;
    }
    if (isFn(v) || isBuiltin(v)) return null;
    if (typeof v === "object") {
      var out = {};
      var keys = Object.keys(v);
      for (var j = 0; j < keys.length; j++) out[keys[j]] = toJsonValue(v[keys[j]]);
      return out;
    }
    return null;
  }

  function toLangValue(v) {
    if (v === null || v === undefined) return null;
    if (typeof v === "boolean" || typeof v === "number" || typeof v === "string") return v;
    if (Array.isArray(v)) {
      var arr = new Array(v.length);
      for (var i = 0; i < v.length; i++) arr[i] = toLangValue(v[i]);
      return arr;
    }
    if (typeof v === "object") {
      var out = {};
      var keys = Object.keys(v);
      for (var j = 0; j < keys.length; j++) out[String(keys[j])] = toLangValue(v[keys[j]]);
      return out;
    }
    return null;
  }

  /* ------------------------------------------------------------------ *
   * canonical number formatting — byte identical with lumen.py
   * ------------------------------------------------------------------ */
  function floatStr(x) {
    if (typeof x !== "number") return "null";
    if (!isFinite(x)) return "null";
    if (x === 0) return "0";
    var s = String(x);
    var neg = s.charAt(0) === "-";
    if (neg) s = s.slice(1);
    var exp = 0;
    var lower = s.toLowerCase();
    if (lower.indexOf("e") >= 0) {
      var parts = lower.split("e");
      s = parts[0];
      exp = parseInt(parts[1], 10);
    }
    var mant = s;
    var ip = mant;
    var fp = "";
    if (mant.indexOf(".") >= 0) {
      ip = mant.slice(0, mant.indexOf("."));
      fp = mant.slice(mant.indexOf(".") + 1);
    }
    var digits = (ip + fp).replace(/^0+/, "");
    var exp10 = exp - fp.length;
    if (digits === "") digits = "0";
    var tz = digits.length - digits.replace(/0+$/, "").length;
    if (tz) {
      digits = digits.slice(0, digits.length - tz);
      exp10 += tz;
    }
    if (digits === "0") return "0";
    var pointpos = digits.length + exp10;
    var body;
    if (pointpos >= -5 && pointpos <= 21) {
      if (pointpos <= 0) {
        body = "0." + new Array(-pointpos + 1).join("0") + digits;
      } else if (pointpos >= digits.length) {
        body = digits + new Array(pointpos - digits.length + 1).join("0");
      } else {
        body = digits.slice(0, pointpos) + "." + digits.slice(pointpos);
      }
    } else {
      var m = digits.charAt(0);
      if (digits.length > 1) m += "." + digits.slice(1);
      var e = pointpos - 1;
      body = m + "e" + (e >= 0 ? "+" : "-") + Math.abs(e);
    }
    return (neg ? "-" : "") + body;
  }

  function numStr(x) {
    if (typeof x === "boolean") return x ? "true" : "false";
    if (typeof x !== "number") return "null";
    if (isInt(x) && Math.abs(x) <= MAX_SAFE_INT) return String(x);
    return floatStr(x);
  }

  var JSON_ESC = {
    '"': '\\"', "\\": "\\\\", "\b": "\\b", "\f": "\\f",
    "\n": "\\n", "\r": "\\r", "\t": "\\t"
  };

  function pad(n) {
    var s = n.toString(16);
    while (s.length < 4) s = "0" + s;
    return s;
  }

  function jsonQuote(s) {
    var out = ['"'];
    for (var i = 0; i < s.length; i++) {
      var ch = s.charAt(i);
      if (hasOwn(JSON_ESC, ch)) out.push(JSON_ESC[ch]);
      else if (s.charCodeAt(i) < 0x20) out.push("\\u" + pad(s.charCodeAt(i)));
      else out.push(ch);
    }
    out.push('"');
    return out.join("");
  }

  function jsonEncode(v, indent, level) {
    if (indent === undefined) indent = null;
    if (level === undefined) level = 0;
    if (v === null || v === undefined) return "null";
    if (typeof v === "boolean") return v ? "true" : "false";
    if (typeof v === "number") return numStr(v);
    if (typeof v === "string") return jsonQuote(v);
    if (isFn(v) || isBuiltin(v)) return "null";
    if (Array.isArray(v)) {
      if (v.length === 0) return "[]";
      var parts = [];
      for (var i = 0; i < v.length; i++) parts.push(jsonEncode(v[i], indent, level + 1));
      if (indent === null) return "[" + parts.join(",") + "]";
      var p = new Array(indent * (level + 1) + 1).join(" ");
      return "[\n" + parts.map(function (x) { return p + x; }).join(",\n") +
        "\n" + new Array(indent * level + 1).join(" ") + "]";
    }
    if (typeof v === "object") {
      var keys = Object.keys(v);
      if (keys.length === 0) return "{}";
      var bits = [];
      for (var j = 0; j < keys.length; j++) {
        bits.push(jsonQuote(String(keys[j])) + (indent === null ? ":" : ": ") +
          jsonEncode(v[keys[j]], indent, level + 1));
      }
      if (indent === null) return "{" + bits.join(",") + "}";
      var p2 = new Array(indent * (level + 1) + 1).join(" ");
      return "{\n" + bits.map(function (x) { return p2 + x; }).join(",\n") +
        "\n" + new Array(indent * level + 1).join(" ") + "}";
    }
    return "null";
  }

  function textOf(v) {
    if (v === null || v === undefined) return "";
    if (typeof v === "boolean") return v ? "true" : "false";
    if (typeof v === "number") return numStr(v);
    if (typeof v === "string") return v;
    if (Array.isArray(v) || typeof v === "object") {
      if (isFn(v) || isBuiltin(v)) return "<function>";
      return jsonEncode(v);
    }
    return "<function>";
  }

  /* ====================================================================== *
   * lexer
   * ====================================================================== */
  var SYM2 = ["\u2317\u2317", "\u2338\u2338", "\u27e6\u27e7", "**", "<=", ">=",
    "==", "!=", "&&", "||", ":=", "::"];

  var SYM1 = {};
  [
    ";" /* */, "\u25c7", "\u21d0", "\u21da", "\u21d2", "\u2298", "\u229a",
    "\u2295", "\u2297", "\u223c", "*", "/", "%", "+", "-", "<", ">", "=",
    "!", "(", ")", "[", "]", "{", "}", ",", ":", ".", "@", "?", "^",
    "\u2713", "\u2717", "\u2400", "\u27e6", "\u27e7", "\u2317", "\u2338",
    "\u2339", "\u2318", "\u03a3", "\u21e1", "\u21e3", "\u21e2", "\u2937",
    "\u21c5", "\u220b", "\u22ee", "\u29fa", "\u25ce", "\u27f3", "\u03bb",
    "\u25eb", "\u23f9", "\u23ed", "\u2317"
  ].forEach(function (ch) { SYM1[ch] = true; });

  var QUOTES = {
    '"': '"', "'": "'", "\u27ea": "\u27eb", "\u00ab": "\u00bb", "\u27e8": "\u27e9"
  };

  /* symbol spellings that are builtin function names */
  var BUILTIN_SYMS = {};
  ["\u27e6\u27e7", "\u2317", "\u2318", "\u03a3", "\u21e1", "\u21e3",
    "\u21e2", "\u2937", "\u21c5", "\u220b", "\u22ee", "\u29fa",
    "\u2317\u2317", "\u2338\u2338", "\u2338", "\u2339"
  ].forEach(function (s) { BUILTIN_SYMS[s] = true; });

  function isIdentStart(ch) {
    if (ch === "_") return true;
    var c = ch.charCodeAt(0);
    if (c >= 97 && c <= 122) return true;
    if (c >= 65 && c <= 90) return true;
    return c >= 0x80;
  }

  function isIdentCont(ch) {
    if (ch === "_") return true;
    var c = ch.charCodeAt(0);
    if (c >= 97 && c <= 122) return true;
    if (c >= 65 && c <= 90) return true;
    if (c >= 48 && c <= 57) return true;
    return c >= 0x80;
  }

  function tokenize(src) {
    var toks = [];
    var i = 0, n = src.length, line = 1, ls = 0;

    function countNewlines(seg) {
      var c = 0, last = -1;
      for (var k = 0; k < seg.length; k++) {
        if (seg.charAt(k) === "\n") { c++; last = k; }
      }
      if (c) { line += c; ls = i + last + 1; }
    }

    while (i < n) {
      var ch = src.charAt(i);
      if (ch === "\n" || ch === "\r" || ch === " " || ch === "\t" ||
          ch === "\x0b" || ch === "\x0c") { i += 1; continue; }
      /* comments: //, ///, # */
      if (ch === "#" || (ch === "/" && i + 1 < n && src.charAt(i + 1) === "/")) {
        while (i < n && src.charAt(i) !== "\n") i += 1;
        continue;
      }
      var col = i - ls + 1;
      if (hasOwn(QUOTES, ch)) {
        var close = QUOTES[ch];
        i += 1;
        var buf = [];
        for (;;) {
          if (i >= n) throw new XError("lex", "unterminated string", line);
          var c = src.charAt(i);
          if (c === close) { i += 1; break; }
          if (c === "\\") {
            i += 1;
            if (i >= n) throw new XError("lex", "unterminated string", line);
            var e = src.charAt(i);
            if (e === "n") { buf.push("\n"); i += 1; }
            else if (e === "t") { buf.push("\t"); i += 1; }
            else if (e === "r") { buf.push("\r"); i += 1; }
            else if (e === "0") { buf.push("\0"); i += 1; }
            else if (e === "u") {
              var hx = src.substr(i + 1, 4);
              if (!/^[0-9a-fA-F]{4}$/.test(hx)) throw new XError("lex", "bad escape", line);
              buf.push(String.fromCharCode(parseInt(hx, 16)));
              i += 5;
            } else { buf.push(e); i += 1; }
            continue;
          }
          buf.push(c);
          i += 1;
        }
        toks.push({ kind: "str", text: buf.join(""), line: line, col: col });
        continue;
      }
      /* host FFI name: `store.list` */
      if (ch === "`") {
        i += 1;
        var start = i;
        while (i < n && src.charAt(i) !== "`") {
          if (src.charAt(i) === "\n") throw new XError("lex", "unterminated host name", line);
          i += 1;
        }
        if (i >= n) throw new XError("lex", "unterminated host name", line);
        var name = src.slice(start, i).replace(/^\s+|\s+$/g, "");
        i += 1;
        if (name === "") throw new XError("lex", "empty host name", line);
        toks.push({ kind: "host", text: name, line: line, col: col });
        continue;
      }
      /* numbers */
      if (ch >= "0" && ch <= "9") {
        var j = i;
        while (j < n && src.charAt(j) >= "0" && src.charAt(j) <= "9") j += 1;
        var isfloat = false;
        if (j + 1 < n && src.charAt(j) === "." &&
            src.charAt(j + 1) >= "0" && src.charAt(j + 1) <= "9") {
          isfloat = true;
          j += 1;
          while (j < n && src.charAt(j) >= "0" && src.charAt(j) <= "9") j += 1;
        }
        if (j < n && (src.charAt(j) === "e" || src.charAt(j) === "E")) {
          var k2 = j + 1;
          if (k2 < n && (src.charAt(k2) === "+" || src.charAt(k2) === "-")) k2 += 1;
          if (k2 < n && src.charAt(k2) >= "0" && src.charAt(k2) <= "9") {
            isfloat = true;
            j = k2;
            while (j < n && src.charAt(j) >= "0" && src.charAt(j) <= "9") j += 1;
          }
        }
        var raw = src.slice(i, j);
        var val = isfloat ? norm(parseFloat(raw)) : parseInt(raw, 10);
        toks.push({ kind: "num", text: raw, value: val, line: line, col: col });
        i = j;
        continue;
      }
      var matched = false;
      for (var s = 0; s < SYM2.length; s++) {
        if (src.substr(i, SYM2[s].length) === SYM2[s]) {
          toks.push({ kind: "sym", text: SYM2[s], line: line, col: col });
          i += SYM2[s].length;
          matched = true;
          break;
        }
      }
      if (matched) continue;
      if (hasOwn(SYM1, ch)) {
        toks.push({ kind: "sym", text: ch, line: line, col: col });
        i += 1;
        continue;
      }
      if (isIdentStart(ch)) {
        var t = i;
        while (t < n && isIdentCont(src.charAt(t))) t += 1;
        toks.push({ kind: "name", text: src.slice(i, t), line: line, col: col });
        i = t;
        continue;
      }
      throw new XError("lex", "unexpected character: " + ch, line);
    }
    toks.push({ kind: "eof", text: "<eof>", line: line, col: i - ls + 1 });
    return toks;
  }

  /* ====================================================================== *
   * parser (SPEC §2.2)
   * ====================================================================== */
  function set(list) {
    var o = {};
    for (var i = 0; i < list.length; i++) o[list[i]] = true;
    return o;
  }
  function has(o, k) { return o[k] === true; }

  var BIND_OPS = set(["\u21d0", ":=", "gets", "bind", "is"]);
  var REBIND_OPS = set(["\u21da", "reassign", "setv", "mut"]);
  var PRINT_KW = set(["beam", "show", "shine"]);
  var IF_KW = set(["when", "if", "whether", "?"]);
  var ELIF_KW = set(["or", "elif", "otherwise"]);
  var ELSE_KW = set(["else", "fallback", "::"]);
  var WHILE_KW = set(["repeat", "while", "\u25ce"]);
  var EACH_KW = set(["each", "for", "every", "\u27f3"]);
  var EACH_CONN = set(["of", "in", "across", "within"]);
  var DEF_KW = set(["define", "def", "fn", "\u03bb"]);
  var RETURN_KW = set(["\u21d2", "give", "yield", "^"]);
  var BREAK_KW = set(["break", "leave", "cut", "\u2298"]);
  var CONT_KW = set(["continue", "next", "again", "\u229a"]);
  var TRUE_KW = set(["true", "on", "yes"]);
  var FALSE_KW = set(["false", "off", "no"]);
  var NIL_KW = set(["nil", "null", "none", "void"]);
  var OR_NAMES = set(["or"]);
  var AND_NAMES = set(["and"]);
  var OR_SYMS = set(["||", "\u2297"]);
  var AND_SYMS = set(["&&", "\u2295"]);
  var NOT_NAMES = set(["not"]);
  var NOT_SYMS = set(["!", "\u223c"]);
  var ELSE_SYMS = set(["::"]);
  var CMP_OPS = set(["<", "<=", ">", ">=", "==", "!="]);

  var EXPR_START_SYMS = set(["( ", "(", "[", "@", "\u2713", "\u2717", "\u2400",
    "-", "!", "\u223c"]);
  Object.keys(BUILTIN_SYMS).forEach(function (k) { EXPR_START_SYMS[k] = true; });

  function validRecordKey(key) {
    if (typeof key !== "string" || key === "") return false;
    var s = key;
    if (s.charAt(0) === "+" || s.charAt(0) === "-") s = s.slice(1);
    if (s === "") return true;
    for (var i = 0; i < s.length; i++) {
      var c = s.charAt(i);
      if (c < "0" || c > "9") return true;
    }
    return false;
  }

  function Parser(toks) { this.toks = toks; this.i = 0; }

  Parser.prototype.peek = function (k) {
    if (k === undefined) k = 0;
    var j = this.i + k;
    return j < this.toks.length ? this.toks[j] : this.toks[this.toks.length - 1];
  };
  Parser.prototype.text = function (k) { return this.peek(k).text; };
  Parser.prototype.kindAt = function (k) { return this.peek(k).kind; };
  Parser.prototype.line = function (k) { return this.peek(k).line; };
  Parser.prototype.at = function () {
    var t = this.peek();
    if (t.kind === "str" || t.kind === "num" || t.kind === "host") return false;
    for (var i = 0; i < arguments.length; i++) if (t.text === arguments[i]) return true;
    return false;
  };
  Parser.prototype.expect = function (text) {
    var t = this.peek();
    if (!this.at(text)) {
      throw new XError("parse", "expected " + text + " but got " + String(t.text), t.line);
    }
    this.i += 1;
    return t;
  };
  Parser.prototype.expectName = function () {
    var t = this.peek();
    if (t.kind !== "name") throw new XError("parse", "expected name but got " + String(t.text), t.line);
    this.i += 1;
    return t.text;
  };
  Parser.prototype.opIs = function (syms, names) {
    var t = this.peek();
    if (t.kind === "sym") return has(syms, t.text);
    if (t.kind === "name") return names ? has(names, t.text) : false;
    return false;
  };

  Parser.prototype.parseProgram = function () {
    var body = this.parseStatements(null);
    if (this.kindAt() !== "eof") {
      throw new XError("parse", "unexpected token: " + String(this.text()), this.line());
    }
    return { type: "Program", body: body };
  };

  Parser.prototype.diamondIsPrint = function () {
    var t = this.peek();
    if (t.kind !== "sym" || t.text !== "\u25c7") return false;
    var nxt = this.peek(1);
    if (nxt.kind === "eof") return false;
    if (nxt.line !== t.line) return false;
    return this.exprStart(1);
  };

  Parser.prototype.exprStart = function (k) {
    var t = this.peek(k);
    if (t.kind === "num" || t.kind === "str" || t.kind === "host") return true;
    if (t.kind === "name") {
      return !has(ELIF_KW, t.text) && !has(ELSE_KW, t.text) && t.text !== "and" && t.text !== "or";
    }
    return has(EXPR_START_SYMS, t.text);
  };

  Parser.prototype.skipTerminators = function (atStart) {
    for (;;) {
      var t = this.peek();
      if (t.kind !== "sym") return;
      if (t.text === ";") { this.i += 1; atStart = true; }
      else if (t.text === "\u25c7" && !(atStart && this.diamondIsPrint())) {
        this.i += 1;
        atStart = true;
      } else return;
    }
  };

  Parser.prototype.atTerminator = function () {
    var t = this.peek();
    if (t.kind !== "sym") return false;
    return t.text === ";" || t.text === "\u25c7";
  };

  Parser.prototype.atClauseBoundary = function () {
    var t = this.peek();
    if (t.kind === "eof") return true;
    if (t.kind === "sym" && t.text === "}") return true;
    if (t.kind === "name" && (has(ELIF_KW, t.text) || has(ELSE_KW, t.text))) return true;
    if (t.kind === "sym" && has(ELSE_SYMS, t.text)) return true;
    return false;
  };

  Parser.prototype.parseStatements = function (end) {
    var body = [];
    var atStart = true;
    for (;;) {
      var before = this.i;
      this.skipTerminators(atStart);
      if (this.i !== before) atStart = true;
      if (end !== null && this.at(end)) break;
      if (this.kindAt() === "eof") break;
      var st = this.parseStatement();
      body.push(st);
      atStart = false;
      if (!(this.atTerminator() || this.atClauseBoundary())) {
        if (st.type === "If" || st.type === "While" || st.type === "Each" || st.type === "FuncDef") {
          continue;
        }
        throw new XError("parse", "expected ; or \u25c7 after statement", this.line());
      }
    }
    return body;
  };

  Parser.prototype.parseBlock = function () {
    var t = this.peek();
    if (t.text !== "{") throw new XError("parse", "expected { but got " + String(t.text), t.line);
    this.i += 1;
    var body = this.parseStatements("}");
    this.expect("}");
    return { type: "Block", body: body };
  };

  Parser.prototype.parseParams = function () {
    this.expect("(");
    var params = [];
    while (!this.at(")")) {
      params.push(this.expectName());
      if (this.at(",")) { this.i += 1; continue; }
      if (!this.at(")")) throw new XError("parse", "expected , or ) in parameter list", this.line());
    }
    this.expect(")");
    return params;
  };

  Parser.prototype.arrowAhead = function (pos) {
    // only SYMBOL parens count: a string literal "(" must not shift the depth
    if (pos >= this.toks.length || this.toks[pos].text !== "(" ||
        this.toks[pos].kind !== "sym") return false;
    var depth = 0;
    for (var j = pos; j < this.toks.length; j++) {
      var t = this.toks[j];
      if (t.kind === "eof") return false;
      if (t.kind === "sym" && t.text === "(") depth += 1;
      else if (t.kind === "sym" && t.text === ")") {
        depth -= 1;
        if (depth === 0) {
          return j + 1 < this.toks.length && this.toks[j + 1].text === "{";
        }
      }
    }
    return false;
  };

  Parser.prototype.parseStatement = function () {
    var t = this.peek();
    var txt = t.text;
    var k = t.kind;
    if (k === "sym" && (txt === ";" || txt === "\u25c7")) {
      if (txt === "\u25c7" && this.diamondIsPrint()) {
        this.i += 1;
        return { type: "Print", value: this.parseExpr(), line: t.line };
      }
      this.i += 1;
      return { type: "Empty" };
    }
    if (k === "name") {
      var nxt = this.peek(1);
      var ntxt = nxt.text;
      if (has(BIND_OPS, ntxt) && (nxt.kind === "sym" || nxt.kind === "name")) {
        if (this.arrowAhead(this.i + 2)) {
          this.i += 2;
          var params = this.parseParams();
          var body = this.parseBlock();
          return { type: "FuncDef", name: txt, params: params, body: body, form: "arrow", line: t.line };
        }
        this.i += 2;
        return { type: "Bind", name: txt, value: this.parseExpr(), line: t.line };
      }
      if (has(REBIND_OPS, ntxt) && (nxt.kind === "sym" || nxt.kind === "name")) {
        this.i += 2;
        return { type: "Reassign", name: txt, value: this.parseExpr(), line: t.line };
      }
      if (has(DEF_KW, txt)) {
        this.i += 1;
        var name = this.expectName();
        var ps = this.at("(") ? this.parseParams() : [];
        var bd = this.parseBlock();
        return { type: "FuncDef", name: name, params: ps, body: bd, form: "prefix", line: t.line };
      }
      if (has(PRINT_KW, txt)) {
        this.i += 1;
        return { type: "Print", value: this.parseExpr(), line: t.line };
      }
      if (has(IF_KW, txt)) return this.parseIf();
      if (has(WHILE_KW, txt)) return this.parseWhile();
      if (has(EACH_KW, txt)) return this.parseEach();
      if (has(RETURN_KW, txt)) {
        this.i += 1;
        return { type: "Return", value: this.parseExpr(), line: t.line };
      }
      if (has(BREAK_KW, txt) && ntxt !== "(") { this.i += 1; return { type: "Break", line: t.line }; }
      if (has(CONT_KW, txt) && ntxt !== "(") { this.i += 1; return { type: "Continue", line: t.line }; }
    } else if (k === "sym") {
      if (has(IF_KW, txt)) return this.parseIf();
      if (has(WHILE_KW, txt)) return this.parseWhile();
      if (has(EACH_KW, txt)) return this.parseEach();
      if (has(RETURN_KW, txt)) {
        this.i += 1;
        return { type: "Return", value: this.parseExpr(), line: t.line };
      }
      if (has(BREAK_KW, txt)) { this.i += 1; return { type: "Break", line: t.line }; }
      if (has(CONT_KW, txt)) { this.i += 1; return { type: "Continue", line: t.line }; }
      if (has(PRINT_KW, txt)) {
        this.i += 1;
        return { type: "Print", value: this.parseExpr(), line: t.line };
      }
      if (txt === "\u03bb") {
        this.i += 1;
        var nm = this.expectName();
        var pp = this.at("(") ? this.parseParams() : [];
        var bb = this.parseBlock();
        return { type: "FuncDef", name: nm, params: pp, body: bb, form: "prefix", line: t.line };
      }
    }
    return { type: "ExprStmt", expr: this.parseExpr(), line: t.line };
  };

  Parser.prototype.parseCond = function () {
    if (this.at("(")) return this.parseParenExpr();
    return this.parseExpr();
  };

  Parser.prototype.parseParenExpr = function () {
    this.expect("(");
    var e = this.parseExpr();
    this.expect(")");
    return e;
  };

  Parser.prototype.parseIf = function () {
    var line = this.line();
    this.i += 1;
    var branches = [{ cond: this.parseCond(), body: this.parseBlock() }];
    while (this.opIs(ELIF_KW, ELIF_KW)) {
      this.i += 1;
      branches.push({ cond: this.parseCond(), body: this.parseBlock() });
    }
    var elseBlock = null;
    if (this.opIs(ELSE_SYMS, ELSE_KW)) {
      this.i += 1;
      elseBlock = this.parseBlock();
    }
    return { type: "If", branches: branches, else: elseBlock, line: line };
  };

  Parser.prototype.parseWhile = function () {
    var line = this.line();
    this.i += 1;
    var cond = this.parseCond();
    var body = this.parseBlock();
    return { type: "While", cond: cond, body: body, line: line };
  };

  Parser.prototype.parseEach = function () {
    var line = this.line();
    this.i += 1;
    var v = this.expectName();
    if (!this.opIs(EACH_CONN, EACH_CONN)) {
      throw new XError("parse", "expected loop connector but got " + String(this.text()), this.line());
    }
    this.i += 1;
    var iter = this.parseExpr();
    var body = this.parseBlock();
    return { type: "Each", var: v, iter: iter, body: body, line: line };
  };

  Parser.prototype.parseExpr = function () { return this.parseOr(); };

  Parser.prototype.parseOr = function () {
    var left = this.parseAnd();
    while (this.opIs(OR_SYMS, OR_NAMES)) {
      this.i += 1;
      left = { type: "Logical", op: "or", left: left, right: this.parseAnd() };
    }
    return left;
  };

  Parser.prototype.parseAnd = function () {
    var left = this.parseCmp();
    while (this.opIs(AND_SYMS, AND_NAMES)) {
      this.i += 1;
      left = { type: "Logical", op: "and", left: left, right: this.parseCmp() };
    }
    return left;
  };

  Parser.prototype.parseCmp = function () {
    var left = this.parseAdd();
    while (this.opIs(CMP_OPS)) {
      var op = this.peek().text;
      this.i += 1;
      left = { type: "Binary", op: op, left: left, right: this.parseAdd() };
    }
    return left;
  };

  Parser.prototype.parseAdd = function () {
    var left = this.parseMul();
    while (this.opIs(set(["+", "-"]))) {
      var op = this.peek().text;
      this.i += 1;
      left = { type: "Binary", op: op, left: left, right: this.parseMul() };
    }
    return left;
  };

  Parser.prototype.parseMul = function () {
    var left = this.parsePow();
    while (this.opIs(set(["*", "/", "%"]))) {
      var op = this.peek().text;
      this.i += 1;
      left = { type: "Binary", op: op, left: left, right: this.parsePow() };
    }
    return left;
  };

  Parser.prototype.parsePow = function () {
    var left = this.parseUnary();
    if (this.opIs(set(["**"]))) {
      this.i += 1;
      return { type: "Binary", op: "**", left: left, right: this.parsePow() };
    }
    return left;
  };

  Parser.prototype.parseUnary = function () {
    var t = this.peek();
    if (t.kind === "sym" && has(NOT_SYMS, t.text)) {
      this.i += 1;
      return { type: "Unary", op: "not", operand: this.parseUnary() };
    }
    if (t.kind === "name" && has(NOT_NAMES, t.text)) {
      this.i += 1;
      return { type: "Unary", op: "not", operand: this.parseUnary() };
    }
    if (t.kind === "sym" && t.text === "-") {
      this.i += 1;
      return { type: "Unary", op: "-", operand: this.parseUnary() };
    }
    return this.parsePostfix();
  };

  Parser.prototype.parsePostfix = function () {
    var e = this.parsePrimary();
    for (;;) {
      if (this.at(".")) {
        this.i += 1;
        e = { type: "Field", obj: e, name: this.expectName() };
      } else if (this.at("[")) {
        this.i += 1;
        var idx = this.parseExpr();
        this.expect("]");
        e = { type: "Index", obj: e, index: idx };
      } else if (this.at("(")) {
        e = { type: "Call", callee: e, args: this.parseArgs() };
      } else break;
    }
    return e;
  };

  Parser.prototype.parseArgs = function () {
    this.expect("(");
    var args = [];
    while (!this.at(")")) {
      args.push(this.parseExpr());
      if (this.at(",")) { this.i += 1; continue; }
      if (!this.at(")")) throw new XError("parse", "expected , or ) in argument list", this.line());
    }
    this.expect(")");
    return args;
  };

  Parser.prototype.parsePrimary = function () {
    var t = this.peek();
    var txt = t.text, k = t.kind;
    if (k === "num") { this.i += 1; return { type: "Number", value: t.value }; }
    if (k === "str") { this.i += 1; return { type: "Str", value: t.text }; }
    if (k === "host") {
      this.i += 1;
      var hargs = this.at("(") ? this.parseArgs() : [];
      return { type: "HostCall", name: t.text, args: hargs, line: t.line };
    }
    if (k === "name") {
      this.i += 1;
      if (has(TRUE_KW, txt)) return { type: "Bool", value: true };
      if (has(FALSE_KW, txt)) return { type: "Bool", value: false };
      if (has(NIL_KW, txt)) return { type: "Nil" };
      return { type: "Name", name: txt, line: t.line };
    }
    if (txt === "(") {
      if (this.arrowAhead(this.i)) {
        var params = this.parseParams();
        var body = this.parseBlock();
        return { type: "Lambda", params: params, body: body, line: t.line };
      }
      this.i += 1;
      var e = this.parseExpr();
      this.expect(")");
      return e;
    }
    if (txt === "[") {
      this.i += 1;
      var items = [];
      while (!this.at("]")) {
        items.push(this.parseExpr());
        if (this.at(",")) this.i += 1;
      }
      this.expect("]");
      return { type: "List", items: items };
    }
    if (txt === "@") {
      this.i += 1;
      this.expect("{");
      var entries = [];
      while (!this.at("}")) {
        var kt = this.peek();
        if (kt.kind !== "str" && kt.kind !== "name") {
          throw new XError("parse", "expected record key but got " + String(kt.text), kt.line);
        }
        var key = kt.text;
        this.i += 1;
        if (!validRecordKey(key)) throw new XError("type", "bad-record-key: " + key, kt.line);
        this.expect(":");
        entries.push([key, this.parseExpr()]);
        if (this.at(",")) this.i += 1;
      }
      this.expect("}");
      return { type: "Record", entries: entries };
    }
    if (txt === "\u2713") { this.i += 1; return { type: "Bool", value: true }; }
    if (txt === "\u2717") { this.i += 1; return { type: "Bool", value: false }; }
    if (txt === "\u2400") { this.i += 1; return { type: "Nil" }; }
    if (has(BUILTIN_SYMS, txt)) {
      this.i += 1;
      return { type: "Name", name: txt, line: t.line };
    }
    throw new XError("parse", "unexpected token: " + String(txt), t.line);
  };

  function cleanSource(src) {
    if (typeof src !== "string") src = String(src);
    if (src.charAt(0) === "\ufeff") src = src.slice(1);
    return src.replace(/\r\n/g, "\n").replace(/\r/g, "\n");
  }

  function parseSource(src) {
    return new Parser(tokenize(cleanSource(src))).parseProgram();
  }

  /* ====================================================================== *
   * runtime values
   * ====================================================================== */
  function makeFunction(name, params, body, closure) {
    return { __lumenFn: true, name: name, params: params, body: body, closure: closure };
  }
  function makeBuiltin(name, fn) {
    return { __lumenBuiltin: true, name: name, fn: fn };
  }

  function ReturnSignal(value) { this.value = value; }
  function BreakSignal() {}
  function ContinueSignal() {}

  var MISSING = { __missing: true };

  function Env(parent) { this.vars = {}; this.parent = parent || null; }
  Env.prototype.has = function (name) {
    var e = this;
    while (e !== null) {
      if (hasOwn(e.vars, name)) return true;
      e = e.parent;
    }
    return false;
  };
  Env.prototype.get = function (name) {
    var e = this;
    while (e !== null) {
      if (hasOwn(e.vars, name)) return e.vars[name];
      e = e.parent;
    }
    return MISSING;
  };
  Env.prototype.define = function (name, value) { this.vars[name] = value; };
  Env.prototype.assign = function (name, value, line) {
    var e = this;
    while (e !== null) {
      if (hasOwn(e.vars, name)) { e.vars[name] = value; return; }
      e = e.parent;
    }
    throw new XError("name", "undefined: " + name, line);
  };

  /* ====================================================================== *
   * host bridge (§4) — default implementation
   * ====================================================================== */
  function isoNow() {
    return new Date().toISOString();
  }

  function defaultHost(out) {
    var store = {};
    var emitted = [];

    function bad(msg) { throw new XError("host", "store: " + msg); }

    function getColl(name) {
      if (typeof name !== "string" || name === "") bad("collection must be a non-empty string");
      if (!hasOwn(store, name)) store[name] = [];
      return store[name];
    }

    function asKey(k) {
      if (typeof k === "boolean") bad("bad key");
      if (typeof k === "number") {
        if (!isFinite(k) || Math.floor(k) !== k) bad("bad key");
        return k;
      }
      if (typeof k === "string") {
        var s = k.replace(/^\s+|\s+$/g, "");
        if (/^[+-]?\d+$/.test(s)) return parseInt(s, 10);
        bad("bad key: " + k);
      }
      bad("bad key");
      return 0;
    }

    function asRec(v) {
      if (!isPlainRecord(v)) bad("record expected");
      return v;
    }

    function recId(r) {
      var v = r.id;
      if (typeof v === "number" && isFinite(v)) return v;
      return null;
    }

    function storeList(c) { return deepCopy(getColl(c)); }

    function storeGet(c, key) {
      var k = asKey(key);
      var coll = getColl(c);
      for (var i = 0; i < coll.length; i++) {
        if (recId(coll[i]) === k) return deepCopy(coll[i]);
      }
      return null;
    }

    function storePut(c, record) {
      var rec = deepCopy(asRec(record));
      var coll = getColl(c);
      var rid = recId(rec);
      if (rid !== null) {
        for (var i = 0; i < coll.length; i++) {
          if (recId(coll[i]) === rid) { coll[i] = rec; return deepCopy(rec); }
        }
      }
      var mx = 0;
      for (var j = 0; j < coll.length; j++) {
        var v = recId(coll[j]);
        if (v !== null && v > mx) mx = Math.floor(v);
      }
      rec.id = mx + 1;
      coll.push(rec);
      return deepCopy(rec);
    }

    function storePatch(c, key, changes) {
      var k = asKey(key);
      var ch = asRec(changes);
      var coll = getColl(c);
      for (var i = 0; i < coll.length; i++) {
        if (recId(coll[i]) === k) {
          var merged = deepCopy(coll[i]);
          var ks = Object.keys(ch);
          for (var j = 0; j < ks.length; j++) merged[ks[j]] = deepCopy(ch[ks[j]]);
          merged.id = k;
          coll[i] = merged;
          return deepCopy(merged);
        }
      }
      return null;
    }

    function storeRemove(c, key) {
      var k = asKey(key);
      var coll = getColl(c);
      for (var i = 0; i < coll.length; i++) {
        if (recId(coll[i]) === k) { coll.splice(i, 1); return true; }
      }
      return false;
    }

    function storeCount(c) { return getColl(c).length; }
    function storeClear(c) { var coll = getColl(c), n = coll.length; coll.length = 0; return n; }
    function libSay(text) { out(textOf(text)); return null; }
    function libEmit(payload) { emitted.push(deepCopy(payload)); return null; }

    var hostObj;
    function langEval(source) {
      if (typeof source !== "string") throw new XError("host", "source-must-be-string", null);
      var fresh = new Interpreter(hostObj, out);
      return toJsonValue(fresh.eval(source, "lang.eval"));
    }
    function langRun(fileName, fn, args) {
      if (typeof fileName !== "string" || typeof fn !== "string") {
        throw new XError("host", "bad-lang-run", null);
      }
      var src = hasOwn(APIContainer.programs, fileName)
        ? APIContainer.programs[fileName]
        : APIContainer.programs[String(fileName).replace(/\.[^.]+$/, "")];
      if (typeof src !== "string") throw new XError("host", "program-not-found:" + fileName, null);
      var fresh = new Interpreter(hostObj, out);
      fresh.eval(src, fileName);
      return fresh.call(fn, Array.isArray(args) ? args : []);
    }
    function langNames() { return Object.keys(APIContainer.programs).sort(); }

    hostObj = {
      "store.list": storeList,
      "store.get": storeGet,
      "store.put": storePut,
      "store.patch": storePatch,
      "store.remove": storeRemove,
      "store.count": storeCount,
      "store.clear": storeClear,
      "clock.now": isoNow,
      "lib.say": libSay,
      "lib.emit": libEmit,
      "lang.eval": langEval,
      "lang.run": langRun,
      "lang.names": langNames
    };
    return { host: hostObj, emitted: emitted };
  }

  /* ====================================================================== *
   * builtins (§2.4 LUMEN column + two documented LUMEN extensions)
   * ====================================================================== */
  function arity(name, args, n, line, optional) {
    optional = optional || 0;
    if (args.length < n - optional || args.length > n) {
      throw new XError("type", "arity: " + name + " expects " + n + " arguments, got " + args.length, line);
    }
  }
  function strArg(name, args, i, line) {
    var v = args[i];
    if (typeof v !== "string") {
      throw new XError("type", "type-error: " + name + " expects string, got " + typeName(v), line);
    }
    return v;
  }
  function listArg(name, args, i, line) {
    var v = args[i];
    if (!Array.isArray(v)) {
      throw new XError("type", "type-error: " + name + " expects list, got " + typeName(v), line);
    }
    return v;
  }
  function recArg(name, args, i, line) {
    var v = args[i];
    if (!isPlainRecord(v)) {
      throw new XError("type", "type-error: " + name + " expects record, got " + typeName(v), line);
    }
    return v;
  }
  function charList(s) { return s.split(""); }

  function parseNumberStr(s) {
    var t = s.replace(/^\s+|\s+$/g, "");
    if (t === "") return MISSING;
    var body = (t.charAt(0) === "+" || t.charAt(0) === "-") ? t.slice(1) : t;
    if (body === "") return MISSING;
    if (!/^\d+(\.\d+)?([eE][+-]?\d+)?$/.test(body)) return MISSING;
    var f = parseFloat(t);
    if (!isFinite(f)) return MISSING;
    return norm(f);
  }

  function cmpStrings(a, b) {
    var n = Math.min(a.length, b.length);
    for (var i = 0; i < n; i++) {
      var ca = a.charCodeAt(i), cb = b.charCodeAt(i);
      if (ca !== cb) return ca < cb ? -1 : 1;
    }
    if (a.length === b.length) return 0;
    return a.length < b.length ? -1 : 1;
  }

  function cmpValues(a, b, line) {
    if (typeof a === "number" && typeof b === "number") {
      if (a < b) return -1;
      if (a > b) return 1;
      return 0;
    }
    if (typeof a === "string" && typeof b === "string") return cmpStrings(a, b);
    throw new XError("type", "type-error: cannot compare " + typeName(a) + " with " + typeName(b), line);
  }

  function sliceBounds(n, start, end, line) {
    var s, e;
    if (start === null || start === undefined) s = 0;
    else if (typeof start === "number") s = Math.trunc(start);
    else throw new XError("type", "type-error: slice start must be number", line);
    if (end === null || end === undefined) e = n;
    else if (typeof end === "number") e = Math.trunc(end);
    else throw new XError("type", "type-error: slice end must be number or void", line);
    if (s < 0) s += n;
    if (e < 0) e += n;
    if (s < 0) s = 0;
    if (s > n) s = n;
    if (e < 0) e = 0;
    if (e > n) e = n;
    if (e < s) e = s;
    return [s, e];
  }

  function bLen(interp, args, line) {
    arity("len", args, 1, line);
    var v = args[0];
    if (typeof v === "string") return v.length;
    if (Array.isArray(v)) return v.length;
    if (isPlainRecord(v)) return Object.keys(v).length;
    throw new XError("type", "type-error: len expects string/list/record, got " + typeName(v), line);
  }
  function bText(interp, args, line) { arity("text", args, 1, line); return textOf(args[0]); }
  function bNumber(interp, args, line) {
    arity("number", args, 1, line);
    var v = args[0];
    if (typeof v === "number") return norm(v);
    if (typeof v === "string") {
      var r = parseNumberStr(v);
      if (r === MISSING) throw new XError("type", "not-a-number: " + v, line);
      return r;
    }
    throw new XError("type", "not-a-number: " + textOf(v), line);
  }
  function bNorm(interp, args, line) {
    arity("norm", args, 1, line);
    var v = args[0];
    if (typeof v === "number") return norm(v);
    if (typeof v === "string") {
      var r = parseNumberStr(v);
      return r === MISSING ? v : r;
    }
    return v;
  }
  function bLower(interp, args, line) { arity("lower", args, 1, line); return strArg("lower", args, 0, line).toLowerCase(); }
  function bUpper(interp, args, line) { arity("upper", args, 1, line); return strArg("upper", args, 0, line).toUpperCase(); }
  function bSplit(interp, args, line) {
    arity("split", args, 2, line);
    var s = strArg("split", args, 0, line);
    var sep = strArg("split", args, 1, line);
    if (sep === "") return charList(s);
    return s.split(sep);
  }
  function bJoin(interp, args, line) {
    arity("join", args, 2, line);
    var lst = listArg("join", args, 0, line);
    var sep = strArg("join", args, 1, line);
    return lst.map(textOf).join(sep);
  }
  function bContains(interp, args, line) {
    arity("contains", args, 2, line);
    var hay = args[0], needle = args[1];
    if (typeof hay === "string") {
      if (typeof needle !== "string") {
        throw new XError("type", "type-error: contains(string) expects string needle", line);
      }
      return hay.indexOf(needle) >= 0;
    }
    if (Array.isArray(hay)) {
      for (var i = 0; i < hay.length; i++) if (deepEq(hay[i], needle)) return true;
      return false;
    }
    if (isPlainRecord(hay)) {
      if (typeof needle !== "string") {
        throw new XError("type", "type-error: contains(record) expects string key", line);
      }
      return hasOwn(hay, needle);
    }
    throw new XError("type", "type-error: contains expects string/list/record, got " + typeName(hay), line);
  }
  function bKeys(interp, args, line) { arity("keys", args, 1, line); return Object.keys(recArg("keys", args, 0, line)); }
  function bValues(interp, args, line) {
    arity("values", args, 1, line);
    var rec = recArg("values", args, 0, line);
    return Object.keys(rec).map(function (k) { return rec[k]; });
  }
  function bAppend(interp, args, line) {
    arity("append", args, 2, line);
    var out = listArg("append", args, 0, line).slice();
    out.push(args[1]);
    return out;
  }
  function bSlice(interp, args, line) {
    arity("slice", args, 3, line, 1);
    var v = args[0];
    var start = args[1];
    var end = args.length > 2 ? args[2] : null;
    if (typeof v === "string") {
      var b1 = sliceBounds(v.length, start, end, line);
      return v.slice(b1[0], b1[1]);
    }
    if (Array.isArray(v)) {
      var b2 = sliceBounds(v.length, start, end, line);
      return v.slice(b2[0], b2[1]);
    }
    throw new XError("type", "type-error: slice expects string/list, got " + typeName(v), line);
  }
  function bSort(interp, args, line) {
    arity("sort", args, 1, line);
    var lst = listArg("sort", args, 0, line);
    if (lst.length === 0) return [];
    var allNum = lst.every(function (x) { return typeof x === "number"; });
    if (allNum) {
      var copy = lst.slice();
      copy.sort(function (a, b) { return a < b ? -1 : (a > b ? 1 : 0); });
      return copy.map(norm);
    }
    if (lst.every(function (x) { return typeof x === "string"; })) {
      var copy2 = lst.slice();
      copy2.sort(cmpStrings);
      return copy2;
    }
    throw new XError("type", "type-error: sort expects all numbers or all strings", line);
  }
  function bSum(interp, args, line) {
    arity("sum", args, 1, line);
    var lst = listArg("sum", args, 0, line);
    var total = 0;
    for (var i = 0; i < lst.length; i++) {
      if (typeof lst[i] !== "number") {
        throw new XError("type", "type-error: sum expects numbers, got " + typeName(lst[i]), line);
      }
      total += lst[i];
    }
    return norm(total);
  }
  function bSetfield(interp, args, line) {
    arity("setfield", args, 3, line);
    var rec = recArg("setfield", args, 0, line);
    var key = args[1];
    if (typeof key !== "string") {
      throw new XError("type", "type-error: setfield key must be string, got " + typeName(key), line);
    }
    var out = {};
    var ks = Object.keys(rec);
    for (var i = 0; i < ks.length; i++) out[ks[i]] = rec[ks[i]];
    out[key] = args[2];
    return out;
  }
  function bJson(interp, args, line) { arity("json", args, 1, line); return jsonEncode(args[0]); }
  function bKind(interp, args, line) { arity("kind", args, 1, line); return typeName(args[0]); }
  function bAttempt(interp, args, line) {
    arity("attempt", args, 1, line);
    var fn = args[0];
    try {
      return { ok: true, value: interp.apply(fn, [], line) };
    } catch (e) {
      if (e instanceof XError) return { ok: false, error: e.message, kind: e.kind };
      throw e;
    }
  }

  var BUILTIN_DEFS = [
    [["len", "length", "size", "\u27e6\u27e7"], bLen],
    [["text", "str", "string", "render"], bText],
    [["number", "num", "parse", "\u2317"], bNumber],
    [["norm", "smooth", "calm", "\u21e2"], bNorm],
    [["lower", "soft", "down", "\u21e3"], bLower],
    [["upper", "loud", "up", "\u21e1"], bUpper],
    [["split", "cleave", "cut", "\u22ee"], bSplit],
    [["join", "stitch", "glue", "\u29fa"], bJoin],
    [["has", "contains", "holds", "\u220b"], bContains],
    [["keys", "fields", "facets", "\u2338"], bKeys],
    [["values", "contents", "beats", "\u2339"], bValues],
    [["push", "append", "add", "\u2937"], bAppend],
    [["slice", "carve", "range", "\u2317\u2317"], bSlice],
    [["sort", "order", "rank", "\u21c5"], bSort],
    [["sum", "total", "tally", "\u03a3"], bSum],
    [["assoc", "setfield", "with", "\u2338\u2338"], bSetfield],
    [["json", "freeze", "serial", "\u2318"], bJson],
    [["kind", "typeof", "type"], bKind],
    [["attempt", "try", "capture"], bAttempt]
  ];

  function buildBuiltins() {
    var out = {};
    for (var i = 0; i < BUILTIN_DEFS.length; i++) {
      var names = BUILTIN_DEFS[i][0], fn = BUILTIN_DEFS[i][1];
      for (var j = 0; j < names.length; j++) out[names[j]] = makeBuiltin(names[j], fn);
    }
    return out;
  }

  /* ====================================================================== *
   * interpreter
   * ====================================================================== */
  function Interpreter(host, out) {
    var self = this;
    this.out = typeof out === "function" ? out : function (s) { console.log(s); };
    /* host functions must follow `out`, even when the embedder swaps it later */
    var dflt = defaultHost(function (s) { self.out(s); });
    this.emitted = dflt.emitted;
    var h = dflt.host;
    if (host) {
      var keys = Object.keys(host);
      for (var i = 0; i < keys.length; i++) h[keys[i]] = host[keys[i]];
    }
    this.host = h;
    this.builtins = buildBuiltins();
    this.globalEnv = new Env(null);
    this.lastValue = null;
    this.moduleName = "main";
  }

  Interpreter.prototype.eval = function (source, moduleName) {
    var ast = parseSource(source);
    this.moduleName = moduleName === undefined ? "main" : moduleName;
    var lastReturn = MISSING;
    var lastExpr = MISSING;
    for (var i = 0; i < ast.body.length; i++) {
      var st = ast.body[i];
      var v;
      try {
        v = this.execStmt(st, this.globalEnv);
      } catch (e) {
        if (e instanceof ReturnSignal) { lastReturn = e.value; continue; }
        if (e instanceof BreakSignal) throw new XError("runtime", "break outside loop", st.line);
        if (e instanceof ContinueSignal) throw new XError("runtime", "continue outside loop", st.line);
        throw e;
      }
      if (st.type === "ExprStmt") lastExpr = v;
    }
    if (lastReturn !== MISSING) this.lastValue = lastReturn;
    else if (lastExpr !== MISSING) this.lastValue = lastExpr;
    else this.lastValue = null;
    return this.lastValue;
  };

  Interpreter.prototype.call = function (name, args) {
    if (!args) args = [];
    var fn = this.globalEnv.get(name);
    if (fn === MISSING) throw new XError("name", "undefined: " + name, null);
    var converted = args.map(function (a) { return deepCopy(toLangValue(a)); });
    return toJsonValue(this.apply(fn, converted, null));
  };

  Interpreter.prototype.globals = function () {
    var out = {};
    var keys = Object.keys(this.globalEnv.vars);
    for (var i = 0; i < keys.length; i++) {
      var v = this.globalEnv.vars[keys[i]];
      if (isFn(v) || isBuiltin(v)) out[keys[i]] = { __fn__: v.name };
      else out[keys[i]] = deepCopy(v);
    }
    return out;
  };

  Interpreter.prototype.execBlock = function (stmts, env) {
    var last = null;
    for (var i = 0; i < stmts.length; i++) last = this.execStmt(stmts[i], env);
    return last;
  };

  Interpreter.prototype.execStmt = function (st, env) {
    var t = st.type;
    var line = st.line;
    var v;
    if (t === "Bind") {
      v = this.evalExpr(st.value, env);
      env.define(st.name, v);
      return v;
    }
    if (t === "Reassign") {
      v = this.evalExpr(st.value, env);
      env.assign(st.name, v, line);
      return v;
    }
    if (t === "Print") {
      v = this.evalExpr(st.value, env);
      this.out(textOf(v));
      return null;
    }
    if (t === "ExprStmt") return this.evalExpr(st.expr, env);
    if (t === "FuncDef") {
      var fn = makeFunction(st.name, st.params, st.body, env);
      env.define(st.name, fn);
      return fn;
    }
    if (t === "Return") throw new ReturnSignal(this.evalExpr(st.value, env));
    if (t === "Break") throw new BreakSignal();
    if (t === "Continue") throw new ContinueSignal();
    if (t === "If") {
      for (var i = 0; i < st.branches.length; i++) {
        if (truthy(this.evalExpr(st.branches[i].cond, env))) {
          return this.execBlock(st.branches[i].body.body, new Env(env));
        }
      }
      if (st.else !== null) return this.execBlock(st.else.body, new Env(env));
      return null;
    }
    if (t === "While") {
      for (;;) {
        if (!truthy(this.evalExpr(st.cond, env))) break;
        try {
          this.execBlock(st.body.body, new Env(env));
        } catch (e) {
          if (e instanceof BreakSignal) break;
          if (e instanceof ContinueSignal) continue;
          throw e;
        }
      }
      return null;
    }
    if (t === "Each") {
      var iterable = this.evalExpr(st.iter, env);
      var seq;
      if (Array.isArray(iterable)) seq = iterable.slice();
      else if (isPlainRecord(iterable)) seq = Object.keys(iterable);
      else if (typeof iterable === "string") seq = charList(iterable);
      else throw new XError("type", "type-error: cannot iterate " + typeName(iterable), line);
      for (var j = 0; j < seq.length; j++) {
        var scope = new Env(env);
        scope.define(st["var"], seq[j]);
        try {
          this.execBlock(st.body.body, scope);
        } catch (e2) {
          if (e2 instanceof BreakSignal) break;
          if (e2 instanceof ContinueSignal) continue;
          throw e2;
        }
      }
      return null;
    }
    throw new XError("runtime", "unknown statement: " + String(t), line);
  };

  Interpreter.prototype.evalExpr = function (node, env) {
    var t = node.type;
    var line = node.line;
    if (t === "Number" || t === "Str" || t === "Bool") return node.value;
    if (t === "Nil") return null;
    if (t === "Name") {
      var v = env.get(node.name);
      if (v !== MISSING) return v;
      var b = this.builtins[node.name];
      if (b !== undefined) return b;
      throw new XError("name", "undefined: " + node.name, line);
    }
    if (t === "List") {
      var items = node.items;
      var arr = new Array(items.length);
      for (var i = 0; i < items.length; i++) arr[i] = this.evalExpr(items[i], env);
      return arr;
    }
    if (t === "Record") {
      var rec = {};
      for (var j = 0; j < node.entries.length; j++) {
        rec[node.entries[j][0]] = this.evalExpr(node.entries[j][1], env);
      }
      return rec;
    }
    if (t === "Lambda") return makeFunction("<lambda>", node.params, node.body, env);
    if (t === "Field") return this.getField(this.evalExpr(node.obj, env), node.name, line);
    if (t === "Index") {
      return this.getIndex(this.evalExpr(node.obj, env), this.evalExpr(node.index, env), line);
    }
    if (t === "Unary") {
      var uv = this.evalExpr(node.operand, env);
      if (node.op === "-") {
        if (typeof uv !== "number") {
          throw new XError("type", "type-error: unary - expects number, got " + typeName(uv), line);
        }
        return norm(-uv);
      }
      return !truthy(uv);
    }
    if (t === "Logical") {
      var left = this.evalExpr(node.left, env);
      if (node.op === "and") {
        if (!truthy(left)) return false;
        return truthy(this.evalExpr(node.right, env));
      }
      if (truthy(left)) return true;
      return truthy(this.evalExpr(node.right, env));
    }
    if (t === "Binary") {
      var l = this.evalExpr(node.left, env);
      var r = this.evalExpr(node.right, env);
      return this.binop(node.op, l, r, line);
    }
    if (t === "HostCall") {
      var hargs = node.args.map(function (a) { return this.evalExpr(a, env); }, this);
      return this.callHost(node.name, hargs, line);
    }
    if (t === "Call") return this.evalCall(node, env, line);
    throw new XError("runtime", "unknown expression: " + String(t), line);
  };

  Interpreter.prototype.flattenName = function (node) {
    if (node.type === "Name") return node.name;
    if (node.type === "Field") {
      var base = this.flattenName(node.obj);
      return base === null ? null : base + "." + node.name;
    }
    return null;
  };

  Interpreter.prototype.evalCall = function (node, env, line) {
    var dotted = this.flattenName(node.callee);
    if (dotted !== null && dotted.indexOf(".") >= 0) {
      var rootName = dotted.split(".")[0];
      if (hasOwn(this.host, dotted) && !env.has(rootName)) {
        var args1 = node.args.map(function (a) { return this.evalExpr(a, env); }, this);
        return this.callHost(dotted, args1, line);
      }
    }
    var callee = this.evalExpr(node.callee, env);
    var args2 = node.args.map(function (a) { return this.evalExpr(a, env); }, this);
    return this.apply(callee, args2, line);
  };

  Interpreter.prototype.getField = function (obj, name, line) {
    if (obj === null || obj === undefined) return null;
    if (isPlainRecord(obj)) return hasOwn(obj, name) ? obj[name] : null;
    throw new XError("type", "type-error: cannot read field " + name + " of " + typeName(obj), line);
  };

  Interpreter.prototype.getIndex = function (obj, idx, line) {
    if (obj === null || obj === undefined) return null;
    if (Array.isArray(obj)) return this.seqIndex(obj, idx, "list", line);
    if (typeof obj === "string") return this.seqIndex(charList(obj), idx, "string", line);
    if (isPlainRecord(obj)) {
      if (typeof idx !== "string") {
        throw new XError("type", "type-error: record key must be string, got " + typeName(idx), line);
      }
      return hasOwn(obj, idx) ? obj[idx] : null;
    }
    throw new XError("type", "type-error: cannot index " + typeName(obj), line);
  };

  Interpreter.prototype.seqIndex = function (seq, idx, what, line) {
    if (typeof idx !== "number") {
      throw new XError("type", "type-error: " + what + " index must be number, got " + typeName(idx), line);
    }
    var i = Math.trunc(idx);
    if (i < 0) i += seq.length;
    if (i < 0 || i >= seq.length) return null;
    return seq[i];
  };

  Interpreter.prototype.apply = function (callee, args, line) {
    if (isFn(callee)) {
      if (args.length !== callee.params.length) {
        throw new XError("type", "arity: " + callee.name + " expects " + callee.params.length +
          " arguments, got " + args.length, line);
      }
      var env = new Env(callee.closure);
      for (var i = 0; i < callee.params.length; i++) env.define(callee.params[i], args[i]);
      try {
        return this.execBlock(callee.body.body, env);
      } catch (e) {
        if (e instanceof ReturnSignal) return e.value;
        if (e instanceof BreakSignal) throw new XError("runtime", "break outside loop", line);
        if (e instanceof ContinueSignal) throw new XError("runtime", "continue outside loop", line);
        throw e;
      }
    }
    if (isBuiltin(callee)) return callee.fn(this, args, line);
    throw new XError("type", "type-error: not-callable: " + typeName(callee), line);
  };

  Interpreter.prototype.binop = function (op, a, b, line) {
    if (op === "==") return deepEq(a, b);
    if (op === "!=") return !deepEq(a, b);
    if (op === "+") {
      if (typeof a === "string" && typeof b === "string") return a + b;
      if (Array.isArray(a) && Array.isArray(b)) return a.concat(b);
      return this.arith(op, a, b, line);
    }
    if (op === "-" || op === "*" || op === "/" || op === "%" || op === "**") {
      return this.arith(op, a, b, line);
    }
    if (op === "<" || op === "<=" || op === ">" || op === ">=") {
      var c = cmpValues(a, b, line);
      if (op === "<") return c < 0;
      if (op === "<=") return c <= 0;
      if (op === ">") return c > 0;
      return c >= 0;
    }
    throw new XError("runtime", "unknown operator: " + op, line);
  };

  Interpreter.prototype.arith = function (op, a, b, line) {
    if (typeof a !== "number" || typeof b !== "number") {
      throw new XError("type", "type-error: " + typeName(a) + " " + op + " " + typeName(b), line);
    }
    if (op === "/") {
      if (b === 0) throw new XError("runtime", "divide-by-zero", line);
      return norm(a / b);
    }
    if (op === "%") {
      if (b === 0) throw new XError("runtime", "divide-by-zero", line);
      return norm(a % b);
    }
    if (op === "**") {
      return norm(Math.pow(a, b));
    }
    var r;
    if (op === "+") r = a + b;
    else if (op === "-") r = a - b;
    else if (op === "*") r = a * b;
    else throw new XError("runtime", "unknown operator: " + op, line);
    return norm(r);
  };

  Interpreter.prototype.callHost = function (name, args, line) {
    var fn = this.host[name];
    if (typeof fn !== "function") throw new XError("host", "unknown-host: " + name, line);
    var plain = [];
    for (var i = 0; i < args.length; i++) {
      if (isFn(args[i]) || isBuiltin(args[i])) {
        throw new XError("host", "host: function argument not allowed", line);
      }
      plain.push(toJsonValue(deepCopy(args[i])));
    }
    var result;
    try {
      result = fn.apply(null, plain);
    } catch (e) {
      if (e instanceof XError) throw e;
      var msg = (e && e.message) ? e.message : String(e);
      throw new XError("host", "host-error: " + name + ": " + msg, line);
    }
    if (isFn(result) || isBuiltin(result)) {
      throw new XError("host", "host: function return not allowed", line);
    }
    return toLangValue(deepCopy(result));
  };

  /* ====================================================================== *
   * public API (SPEC §6)
   * ====================================================================== */
  var APIContainer = {
    LANG: LANG,
    VERSION: VERSION,
    FILE_EXT: FILE_EXT,
    XError: XError,
    Interpreter: Interpreter,
    create: function (host) { return new Interpreter(host); },
    /* extra help for embedders (browser page / tools): program registry used by
     * the default `lang.run` host function, plus the shared helpers. */
    programs: {},
    registerPrograms: function (obj) {
      var keys = Object.keys(obj || {});
      for (var i = 0; i < keys.length; i++) APIContainer.programs[keys[i]] = obj[keys[i]];
      return APIContainer.programs;
    },
    jsonEncode: jsonEncode,
    textOf: textOf,
    tokenize: tokenize,
    parse: parseSource
  };

  root.LUMEN = APIContainer;
})(typeof globalThis !== "undefined" ? globalThis : this);
