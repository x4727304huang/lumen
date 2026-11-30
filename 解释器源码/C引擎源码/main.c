/*
 * Lumen解释器/main.c — LUMEN 的 C 版命令行（与 lumen.py 的 CLI 对齐）
 *
 *   Lumen解释器 run <file> [<request-json>]   求值模块；有 request 则调 handle
 *   Lumen解释器 ast <file>                    打印 AST JSON
 *   Lumen解释器 tokens <file>                 打印 token 列表 JSON
 *   Lumen解释器 test                          内置单元测试
 *   Lumen解释器 repl                          交互式
 *   Lumen解释器 golden [--dir DIR]            跑 golden 对拍，打印通过/失败统计
 *
 * 错误统一输出 {"error":{"kind","message","line"}} 并以退出码 1 结束。
 */
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "interp.h"
#include "lex.h"
#include "parse.h"
#include "json.h"


/* UTF-8 路径 -> 宽字符，再用 _wfopen：让中文目录/文件名也能打开 */
static FILE *open_read_utf8(const char *path)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (n <= 0)
        return NULL;
    wchar_t *w = (wchar_t *)malloc((size_t)n * sizeof(wchar_t));
    if (!w)
        return NULL;
    MultiByteToWideChar(CP_UTF8, 0, path, -1, w, n);
    FILE *fp = _wfopen(w, L"rb");
    free(w);
    return fp;
}

static char *read_file(const char *path, uint32_t *out_len)
{
    FILE *fp = open_read_utf8(path);
    if (!fp) {
        /* 兼容 UTF-8 BOM：先按普通二进制读，再在 parse_source 里剥 BOM */
        return NULL;
    }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz < 0)
        sz = 0;
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    size_t got = sz > 0 ? fread(buf, 1, (size_t)sz, fp) : 0;
    buf[got] = '\0';
    fclose(fp);
    if (out_len)
        *out_len = (uint32_t)got;
    return buf;
}

/* 极简 JSON 解析：只支持跑 program handle 需要的子集（对象/数组/字符串/数字/布尔/null） */
typedef struct {
    const char *s;
    size_t i;
    int fail;
} JParse;

static void jws(JParse *p)
{
    while (p->s[p->i] == ' ' || p->s[p->i] == '\t' || p->s[p->i] == '\n' ||
           p->s[p->i] == '\r')
        p->i++;
}

static LVal *jvalue(JParse *p);

static char *jstring(JParse *p)
{
    if (p->s[p->i] != '"') {
        p->fail = 1;
        return NULL;
    }
    p->i++;
    SBuf sb;
    sb_init_buf(&sb);
    while (p->s[p->i] && p->s[p->i] != '"') {
        char c = p->s[p->i++];
        if (c == '\\') {
            char e = p->s[p->i++];
            switch (e) {
            case 'n': sb_putc(&sb, '\n'); break;
            case 't': sb_putc(&sb, '\t'); break;
            case 'r': sb_putc(&sb, '\r'); break;
            case 'b': sb_putc(&sb, '\b'); break;
            case 'f': sb_putc(&sb, '\f'); break;
            case 'u': {
                int cp = 0;
                for (int k = 0; k < 4; k++) {
                    char h = p->s[p->i++];
                    int d;
                    if (h >= '0' && h <= '9') d = h - '0';
                    else if (h >= 'a' && h <= 'f') d = h - 'a' + 10;
                    else if (h >= 'A' && h <= 'F') d = h - 'A' + 10;
                    else { d = 0; p->fail = 1; }
                    cp = cp * 16 + d;
                }
                if (cp < 0x80) sb_putc(&sb, (char)cp);
                else if (cp < 0x800) {
                    sb_putc(&sb, (char)(0xC0 | (cp >> 6)));
                    sb_putc(&sb, (char)(0x80 | (cp & 0x3F)));
                } else {
                    sb_putc(&sb, (char)(0xE0 | (cp >> 12)));
                    sb_putc(&sb, (char)(0x80 | ((cp >> 6) & 0x3F)));
                    sb_putc(&sb, (char)(0x80 | (cp & 0x3F)));
                }
                break;
            }
            case '"': sb_putc(&sb, '"'); break;
            case '\\': sb_putc(&sb, '\\'); break;
            case '/': sb_putc(&sb, '/'); break;
            default: sb_putc(&sb, e);
            }
        } else {
            sb_putc(&sb, c);
        }
    }
    if (p->s[p->i] != '"') {
        p->fail = 1;
        sb_free(&sb);
        return NULL;
    }
    p->i++;
    char *out = sb.buf;
    sb.buf = NULL;
    sb_free(&sb);
    return out;
}

static LVal *jvalue(JParse *p)
{
    jws(p);
    char c = p->s[p->i];
    if (c == '{') {
        p->i++;
        LVal *rec = lval_rec(4);
        jws(p);
        if (p->s[p->i] == '}') {
            p->i++;
            return rec;
        }
        for (;;) {
            jws(p);
            char *k = jstring(p);
            if (p->fail) {
                lval_release(rec);
                return NULL;
            }
            jws(p);
            if (p->s[p->i] != ':') {
                p->fail = 1;
                free(k);
                lval_release(rec);
                return NULL;
            }
            p->i++;
            LVal *v = jvalue(p);
            if (!v) {
                free(k);
                lval_release(rec);
                return NULL;
            }
            lrec_set(rec, k, v);
            lval_release(v);
            free(k);
            jws(p);
            if (p->s[p->i] == ',') {
                p->i++;
                continue;
            }
            if (p->s[p->i] == '}') {
                p->i++;
                break;
            }
            p->fail = 1;
            lval_release(rec);
            return NULL;
        }
        return rec;
    }
    if (c == '[') {
        p->i++;
        LVal *lst = lval_list(4);
        jws(p);
        if (p->s[p->i] == ']') {
            p->i++;
            return lst;
        }
        for (;;) {
            LVal *v = jvalue(p);
            if (!v) {
                lval_release(lst);
                return NULL;
            }
            llist_push(lst, v);
            lval_release(v);
            jws(p);
            if (p->s[p->i] == ',') {
                p->i++;
                continue;
            }
            if (p->s[p->i] == ']') {
                p->i++;
                break;
            }
            p->fail = 1;
            lval_release(lst);
            return NULL;
        }
        return lst;
    }
    if (c == '"') {
        char *s = jstring(p);
        if (!s)
            return NULL;
        LVal *v = lval_str(s);
        free(s);
        return v;
    }
    if (strncmp(p->s + p->i, "true", 4) == 0) {
        p->i += 4;
        return lval_bool(1);
    }
    if (strncmp(p->s + p->i, "false", 5) == 0) {
        p->i += 5;
        return lval_bool(0);
    }
    if (strncmp(p->s + p->i, "null", 4) == 0) {
        p->i += 4;
        return lval_retain(lval_nil());
    }
    {
        const char *start = p->s + p->i;
        char *stop = NULL;
        double d = strtod(start, &stop);
        if (stop == start) {
            p->fail = 1;
            return NULL;
        }
        size_t nlen = (size_t)(stop - start);
        p->i = (size_t)(stop - p->s);
        /* 没有小数点也没有指数 → 整数；否则按浮点规范化 */
        int isfloat = 0;
        for (size_t k = 0; k < nlen; k++) {
            if (start[k] == '.' || start[k] == 'e' || start[k] == 'E') {
                isfloat = 1;
                break;
            }
        }
        if (!isfloat && d == (double)(int64_t)d)
            return lval_int((int64_t)d);
        return num_normalize_double(d);
    }
}

static LVal *parse_json(const char *text)
{
    JParse p;
    p.s = text;
    p.i = 0;
    p.fail = 0;
    LVal *v = jvalue(&p);
    if (p.fail) {
        if (v)
            lval_release(v);
        return NULL;
    }
    return v;
}

static void emit_err(LErr *err)
{
    SBuf sb;
    sb_init_buf(&sb);
    sb_puts(&sb, "{\"error\":{\"kind\":");
    if (err->kind) {
        sb_putc(&sb, '"');
        sb_puts(&sb, err->kind);
        sb_putc(&sb, '"');
    } else {
        sb_puts(&sb, "null");
    }
    sb_puts(&sb, ",\"message\":");
    if (err->message) {
        LVal *s = lval_str(err->message);
        char *q = lval_json(s, 0, 0, 0);
        sb_puts(&sb, q);
        free(q);
        lval_release(s);
    } else {
        sb_puts(&sb, "null");
    }
    sb_puts(&sb, ",\"line\":");
    if (err->line > 0)
        sb_printf(&sb, "%d", err->line);
    else
        sb_puts(&sb, "null");
    sb_puts(&sb, "}}");
    puts(sb.buf ? sb.buf : "{}");
    sb_free(&sb);
}

/* ---------------------------------------------------------------- tokens */
static int cmd_tokens(const char *path)
{
    uint32_t n = 0;
    char *src = read_file(path, &n);
    if (!src) {
        puts("{\"error\":{\"kind\":\"runtime\",\"message\":\"file-not-found\"}}");
        return 1;
    }
    /* 去掉 BOM，规范化换行（与 lumen.py 的 clean_source 一致） */
    SBuf sb;
    sb_init_buf(&sb);
    uint32_t i = 0;
    if (n >= 3 && (unsigned char)src[0] == 0xEF && (unsigned char)src[1] == 0xBB &&
        (unsigned char)src[2] == 0xBF)
        i = 3;
    for (; i < n; i++) {
        if (src[i] == '\r') {
            if (i + 1 < n && src[i + 1] == '\n') {
                sb_putc(&sb, '\n');
                i++;
            } else {
                sb_putc(&sb, '\n');
            }
        } else {
            sb_putc(&sb, src[i]);
        }
    }
    TokList tl;
    toklist_init(&tl);
    LErr err;
    memset(&err, 0, sizeof(err));
    int ok = lex_source(sb.buf ? sb.buf : "", (uint32_t)sb.len, &tl, &err);
    sb_free(&sb);
    free(src);
    if (!ok) {
        emit_err(&err);
        free(err.message);
        return 1;
    }
    SBuf out;
    sb_init_buf(&out);
    sb_puts(&out, "[");
    for (int k = 0; k < tl.len; k++) {
        if (k)
            sb_putc(&out, ',');
        sb_puts(&out, "{\"kind\":\"");
        sb_puts(&out, tok_kind_name(tl.toks[k].kind));
        sb_puts(&out, "\",\"text\":");
        LVal *s = lval_str(tl.toks[k].text ? tl.toks[k].text : "");
        char *q = lval_json(s, 0, 0, 0);
        sb_puts(&out, q);
        free(q);
        lval_release(s);
        sb_printf(&out, ",\"line\":%d,\"col\":%d}", tl.toks[k].line,
                  tl.toks[k].col);
    }
    sb_putc(&out, ']');
    puts(out.buf ? out.buf : "[]");
    sb_free(&out);
    toklist_free(&tl);
    return 0;
}

/* ---------------------------------------------------------------- ast */
static int cmd_ast(const char *path)
{
    uint32_t n = 0;
    char *src = read_file(path, &n);
    if (!src) {
        puts("{\"error\":{\"kind\":\"runtime\",\"message\":\"file-not-found\"}}");
        return 1;
    }
    LErr err;
    memset(&err, 0, sizeof(err));
    Node *prog = parse_source(src, n, &err);
    free(src);
    if (!prog) {
        emit_err(&err);
        free(err.message);
        return 1;
    }
    char *json = node_to_json(prog);
    puts(json ? json : "null");
    free(json);
    node_free(prog);
    return 0;
}

/* ---------------------------------------------------------------- run */
/* run 模式：程序的 print 走 stderr，stdout 只留模块结果的 JSON，
   这样 CLI 输出保持机器可读（golden 对拍要求） */
static void out_to_stderr(void *ud, const char *line)
{
    (void)ud;
    /* stdout/stderr 在 Windows 默认是文本模式，会补 \r；日志必须逐字节对齐，
       所以这里显式去掉可能存在的 \r */
    size_t n = strlen(line);
    while (n > 0 && line[n - 1] == '\r')
        n--;
    fwrite(line, 1, n, stderr);
    fputc('\n', stderr);
}

static int cmd_run(const char *path, const char *req_json)
{
    uint32_t n = 0;
    char *src = read_file(path, &n);
    if (!src) {
        puts("{\"error\":{\"kind\":\"runtime\",\"message\":\"file-not-found\"}}");
        return 1;
    }
    LHost *host = lhost_default();
    host->out = out_to_stderr;
    host->out_ud = NULL;
    LInterp *in = interp_new(host);
    interp_set_out(in, out_to_stderr, NULL);
    LErr err;
    memset(&err, 0, sizeof(err));
    LVal *val = NULL;
    if (!interp_eval(in, src, n, path, &val, &err)) {
        emit_err(&err);
        free(err.message);
        free(src);
        interp_free(in);
        lhost_default_free(host);
        return 1;
    }
    free(src);
    if (req_json) {
        LVal *req = parse_json(req_json);
        if (!req) {
            puts("{\"error\":{\"kind\":\"runtime\",\"message\":\"bad-request\"}}");
            if (val)
                lval_release(val);
            interp_free(in);
            lhost_default_free(host);
            return 1;
        }
        LVal **args = (LVal **)calloc(1, sizeof(LVal *));
        args[0] = req;
        LVal *resp = NULL;
        int ok = interp_call(in, "handle", args, 1, &resp, &err);
        lval_release(req);
        free(args);
        if (!ok) {
            emit_err(&err);
            free(err.message);
            if (val)
                lval_release(val);
            interp_free(in);
            lhost_default_free(host);
            return 1;
        }
        char *json = lval_json(resp, 1, 2, 0);
        puts(json ? json : "null");
        free(json);
        lval_release(resp);
    } else {
        char *json = lval_json(val, 1, 2, 0);
        puts(json ? json : "null");
        free(json);
        if (val)
            lval_release(val);
    }
    interp_free(in);
    lhost_default_free(host);
    return 0;
}

/* ---------------------------------------------------------------- repl */
/* 输入是否还没写完（用来支持多行函数/块） */
static int repl_incomplete(const LErr *e)
{
    if (!e->kind || strcmp(e->kind, "parse") != 0 || !e->message)
        return 0;
    return strstr(e->message, "<eof>") != NULL ||
           strstr(e->message, "end of") != NULL ||
           strstr(e->message, "unterminated") != NULL;
}

static int cmd_repl(void)
{
    LHost *host = lhost_default();
    LInterp *in = interp_new(host);
    int tty = _isatty(_fileno(stdin));
    static char buf[65536];
    size_t blen = 0;
    char line[8192];
    if (tty) {
        printf("Lumen 1.0.0（C 引擎）交互式求值\n"
               "输入表达式回车；多行块会自动续行；:help 看命令与 ASCII 别名，Ctrl+Z 回车退出。\n\n");
        fflush(stdout);
    }
    while (1) {
        if (tty) {
            fputs(blen ? "... " : "> ", stdout);
            fflush(stdout);
        }
        if (!fgets(line, sizeof(line), stdin))
            break;
        size_t L = strlen(line);
        while (L > 0 && (line[L - 1] == '\n' || line[L - 1] == '\r'))
            line[--L] = '\0';
        if (L == 0)
            continue;
        if (blen == 0 && line[0] == ':') {
            if (!strcmp(line, ":quit") || !strcmp(line, ":q") || !strcmp(line, ":exit")) {
                break;
            }
            if (!strcmp(line, ":help")) {
                puts(":help 显示本帮助；:quit 退出；:clear 清空当前多行缓冲");
                puts("直接输入表达式，例如：1 + 2；绑定 total 用 bind；打印用 beam");
                puts("符号不好打时用 ASCII 别名（控制台字体缺箭头字形也能用）：");
                puts("  bind / gets / is   绑定（符号版是双线左箭头）");
                puts("  mut / reassign     重绑（符号版是双线右箭头）");
                puts("  give / yield / ^   返回（符号版是双线右长箭头）");
                puts("  beam / show / shine  打印（符号版是菱形）");
                puts("  when / if / ?      分支； while / repeat 循环； each ... of 遍历");
                puts("  def / define / fn  函数； attempt / try 捕获错误");
                continue;
            }
            if (!strcmp(line, ":clear")) {
                blen = 0;
                puts("已清空");
                continue;
            }
            printf("未知命令：%s（可试 :help）\n", line);
            continue;
        }
        if (blen + L + 2 >= sizeof(buf)) {
            puts("{\"error\":{\"kind\":\"runtime\",\"message\":\"repl-buffer-full\"}}");
            blen = 0;
            continue;
        }
        memcpy(buf + blen, line, L);
        blen += L;
        buf[blen++] = '\n';
        LErr err;
        memset(&err, 0, sizeof(err));
        LVal *val = NULL;
        if (!interp_eval(in, buf, (uint32_t)blen, "repl", &val, &err)) {
            if (repl_incomplete(&err)) {
                free(err.message);
                continue;               /* 等后续行把块补齐 */
            }
            emit_err(&err);
            free(err.message);
            blen = 0;
            continue;
        }
        char *json = lval_json(val, 0, 0, 0);
        puts(json ? json : "null");
        free(json);
        if (val)
            lval_release(val);
        blen = 0;
    }
    if (tty)
        putchar('\n');
    interp_free(in);
    lhost_default_free(host);
    return 0;
}

/* ---------------------------------------------------------------- test */
static int failures = 0;

static void check_eq(LVal *got, const char *want_json, const char *what)
{
    char *got_json = lval_json(got, 0, 0, 0);
    if (!got_json || strcmp(got_json, want_json) != 0) {
        printf("FAIL %s: expected %s got %s\n", what, want_json,
               got_json ? got_json : "(null)");
        failures++;
    } else {
        printf("ok   %s\n", what);
    }
    free(got_json);
}

static void check_eval(const char *src, const char *want_json, const char *what)
{
    LHost *host = lhost_default();
    LInterp *in = interp_new(host);
    LErr err;
    memset(&err, 0, sizeof(err));
    LVal *val = NULL;
    if (!interp_eval(in, src, (uint32_t)strlen(src), "test", &val, &err)) {
        printf("FAIL %s: error %s: %s\n", what, err.kind ? err.kind : "?",
               err.message ? err.message : "?");
        failures++;
        free(err.message);
        interp_free(in);
        lhost_default_free(host);
        return;
    }
    check_eq(val, want_json, what);
    if (val)
        lval_release(val);
    interp_free(in);
    lhost_default_free(host);
}

static void check_kind(const char *src, const char *want_kind,
                       const char *what)
{
    LHost *host = lhost_default();
    LInterp *in = interp_new(host);
    LErr err;
    memset(&err, 0, sizeof(err));
    LVal *val = NULL;
    if (interp_eval(in, src, (uint32_t)strlen(src), "test", &val, &err)) {
        printf("FAIL %s: expected error %s but got value\n", what, want_kind);
        failures++;
        if (val)
            lval_release(val);
    } else if (!err.kind || strcmp(err.kind, want_kind) != 0) {
        printf("FAIL %s: expected kind %s got %s\n", what, want_kind,
               err.kind ? err.kind : "(null)");
        failures++;
    } else {
        printf("ok   %s\n", what);
    }
    free(err.message);
    interp_free(in);
    lhost_default_free(host);
}

static int cmd_test(void)
{
    check_eval("1 + 2 * 3;", "7", "arith-precedence");
    check_eval("3.5 * 2;", "7", "float-normalize");
    check_eval("7 / 2;", "3.5", "div-float");
    check_eval("6 / 2;", "3", "div-int");
    check_eval("2 ** 10;", "1024", "pow");
    check_eval("2 ** -1;", "0.5", "pow-neg");
    check_eval("7 % 3;", "1", "mod");
    check_eval("-7 % 3;", "-1", "mod-neg");
    check_eval("\"a\" + 'b' + ⟪c⟫;", "\"abc\"", "string-concat");
    check_eval("[1, 2, 3];", "[1,2,3]", "list");
    check_eval("@{ a: 1, \"b\": 2 };", "{\"a\":1,\"b\":2}", "record");
    check_eval("keys(@{ z: 1, a: 2, m: 3 });", "[\"z\",\"a\",\"m\"]",
               "record-order");
    check_eval("json(@{ z: 1, a: 2 });", "\"{\\\"z\\\":1,\\\"a\\\":2}\"",
               "json");
    check_eval("✓;", "true", "bool-true");
    check_eval("off;", "false", "bool-off");
    check_eval("␀;", "null", "nil");
    check_eval("x ⇐ 0; x ⇚ 1; x mut 2; x;", "2", "rebind");
    check_eval("f ⇐ (a, b) { ⇒ a + b; }; f(2, 3);", "5", "func");
    check_eval("fib ⇐ (n) { when (n < 2) { ⇒ n; } ⇒ fib(n - 1) + fib(n - 2); };"
               " fib(10);", "55", "recursion");
    check_eval("mk ⇐ (n) { inner ⇐ (m) { ⇒ n + m; }; ⇒ inner; };"
               " f ⇐ mk(5); f(37);", "42", "closure");
    check_eval("total ⇐ 0; each x of [1, 2, 3, 4] { total ⇚ total + x; }; total;",
               "10", "each");
    check_eval("i ⇐ 0; t ⇐ 0; repeat (i < 4) { t ⇚ t + i; i ⇚ i + 1; }; t;", "6",
               "while");
    check_eval("acc ⇐ []; each i of [1,2,3,4,5] { when (i == 4) { break; } "
               "acc ⇚ push(acc, i); }; acc;", "[1,2,3]", "break");
    check_eval("acc ⇐ []; each i of [1,2,3,4] { when (i % 2 == 0) { again; } "
               "acc ⇚ push(acc, i); }; acc;", "[1,3]", "continue");
    check_eval("[len(\"abc\"), length(\"abcd\"), size(\"ab\"), ⟦⟧(\"a\")];",
               "[3,4,2,1]", "len-aliases");
    check_eval("split(\"a,b\", \",\");", "[\"a\",\"b\"]", "split");
    check_eval("join([\"a\",\"b\"], \"-\");", "\"a-b\"", "join");
    check_eval("[has(\"abc\",\"b\"), contains([1,2],2), holds(@{a:1},\"a\")];",
               "[true,true,true]", "contains");
    check_eval("slice(\"abcd\", 1, 3);", "\"bc\"", "slice");
    check_eval("sort([3,1,2]);", "[1,2,3]", "sort");
    check_eval("sum([1,2,3]);", "6", "sum");
    check_eval("assoc(@{a:1}, \"b\", 2);", "{\"a\":1,\"b\":2}", "assoc");
    check_eval("[kind(1), kind(1.5), kind(\"s\"), kind([]), kind(@{}), kind(✓)];",
               "[\"int\",\"float\",\"string\",\"list\",\"record\",\"bool\"]",
               "kind");
    check_eval("attempt(() { ⇒ 1 / 0; });",
               "{\"ok\":false,\"error\":\"divide-by-zero\",\"kind\":\"runtime\"}",
               "attempt-error");
    check_eval("attempt(() { ⇒ 42; });", "{\"ok\":true,\"value\":42}",
               "attempt-ok");
    check_eval("store.put(\"t\", @{ title: \"a\" }); store.count(\"t\");", "1",
               "host-store");
    check_eval("store.clear(\"t\"); store.put(\"t\", @{ id: 1 });"
               " store.put(\"t\", @{ id: 2 }); store.remove(\"t\", 1);"
               " store.count(\"t\");", "1", "host-remove");
    check_kind("1 +;", "parse", "err-parse");
    check_kind("x;", "name", "err-name");
    check_kind("1 + \"a\";", "type", "err-type");
    check_kind("1 / 0;", "runtime", "err-div0");
    check_kind("\"unterminated;", "lex", "err-lex");
    printf("%s: %d failure(s)\n", failures == 0 ? "PASS" : "FAIL", failures);
    return failures == 0 ? 0 : 1;
}

/* ---------------------------------------------------------------- batch
 *
 * batch <programs-dir>   —— 从 stdin 读一行一个 JSON 请求，在**同一个宿主**上
 * 顺序执行（与 tools/serve.py 的 Engine 语义一致：一个请求一个全新解释器，
 * 但共享 store）。输出一行一个 JSON 响应。
 *
 * 用法给 diff_golden 用，保证 tests/suite.json 的 42 步能累积状态。
 */
static int cmd_batch(const char *prog_dir)
{
    char line[65536];
    LHost *host = lhost_default();     /* 全程共享：store 在 host 里 */
    host->out = out_to_stderr;
    host->out_ud = NULL;
    while (fgets(line, sizeof(line), stdin)) {
        size_t L = strlen(line);
        while (L > 0 && (line[L - 1] == '\n' || line[L - 1] == '\r'))
            line[--L] = '\0';
        if (L == 0)
            continue;
        LVal *req = parse_json(line);
        if (!req) {
            puts("{\"error\":{\"kind\":\"runtime\",\"message\":\"bad-request\"}}");
            continue;
        }
        LVal *action = lrec_get(req, "action");
        const char *act = (action && action->kind == L_STR)
                              ? action->u.s->data
                              : "";
        const char *prog = "calc";
        if (strncmp(act, "forum.", 6) == 0)
            prog = "forum";
        else if (strncmp(act, "zoo.", 4) == 0 || strncmp(act, "selftest.", 9) == 0)
            prog = "zoo";
        else if (strncmp(act, "demo.", 5) == 0)
            prog = "demo";
        char path[1024];
        snprintf(path, sizeof(path), "%s/%s.lum", prog_dir, prog);
        uint32_t n = 0;
        char *src = read_file(path, &n);
        if (!src) {
            puts("{\"error\":{\"kind\":\"runtime\",\"message\":\"program-missing\"}}");
            lval_release(req);
            continue;
        }
        LInterp *in = interp_new(host);   /* 每请求一个全新解释器 */
        interp_set_out(in, out_to_stderr, NULL);
        LErr err;
        memset(&err, 0, sizeof(err));
        LVal *tmp = NULL;
        if (!interp_eval(in, src, n, path, &tmp, &err)) {
            SBuf sb;
            sb_init_buf(&sb);
            sb_puts(&sb, "{\"error\":{\"kind\":\"runtime\",\"message\":\"engine-error\"}}");
            puts(sb.buf);
            sb_free(&sb);
            free(err.message);
            free(src);
            interp_free(in);
            lval_release(req);
            continue;
        }
        if (tmp)
            lval_release(tmp);
        free(src);
        LVal **args = (LVal **)calloc(1, sizeof(LVal *));
        args[0] = req;
        LVal *resp = NULL;
        int ok = interp_call(in, "handle", args, 1, &resp, &err);
        free(args);
        lval_release(req);
        if (!ok) {
            puts("{\"error\":{\"kind\":\"runtime\",\"message\":\"engine-error\"}}");
            free(err.message);
            interp_free(in);
            continue;
        }
        char *json = lval_json(resp, 0, 0, 0);
        puts(json ? json : "null");
        free(json);
        lval_release(resp);
        interp_free(in);
    }
    lhost_default_free(host);
    return 0;
}


/* ---------------------------------------------------------------- main */
/* 把 UTF-16 命令行参数转成 UTF-8（Windows 的 main() 只给 ANSI，会吃掉符号） */
static char *wide_to_utf8(const wchar_t *w)
{
    if (!w)
        return NULL;
    int need = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (need <= 0)
        return NULL;
    char *out = (char *)malloc((size_t)need);
    if (!out)
        return NULL;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, need, NULL, NULL);
    return out;
}

static int real_main(int argc, char **argv);

int wmain(int argc, wchar_t **wargv)
{
    /* 控制台统一用 UTF-8：否则中文提示在 GBK 代码页下会变乱码 */
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    /* 二进制模式：避免 Windows 把 \n 改写成 \r\n（golden 需要逐字节一致） */
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    char **argv = (char **)calloc((size_t)argc + 1, sizeof(char *));
    if (!argv)
        return 70;
    for (int i = 0; i < argc; i++)
        argv[i] = wide_to_utf8(wargv[i]);
    int rc = real_main(argc, argv);
    for (int i = 0; i < argc; i++)
        free(argv[i]);
    free(argv);
    return rc;
}

static int real_main(int argc, char **argv)
{
    if (argc < 2)
        return cmd_repl();          /* 双击 exe：直接进入交互式求值 */
    const char *cmd = argv[1];
    if (strcmp(cmd, "tokens") == 0) {
        if (argc < 3) {
            fprintf(stderr, "usage: tokens <file>\n");
            return 2;
        }
        return cmd_tokens(argv[2]);
    }
    if (strcmp(cmd, "ast") == 0) {
        if (argc < 3) {
            fprintf(stderr, "usage: ast <file>\n");
            return 2;
        }
        return cmd_ast(argv[2]);
    }
    if (strcmp(cmd, "run") == 0) {
        if (argc < 3) {
            fprintf(stderr, "usage: run <file> [request]\n");
            return 2;
        }
        return cmd_run(argv[2], argc > 3 ? argv[3] : NULL);
    }
    if (strcmp(cmd, "test") == 0)
        return cmd_test();
    if (strcmp(cmd, "repl") == 0)
        return cmd_repl();
    if (strcmp(cmd, "batch") == 0) {
        const char *dir = argc > 2 ? argv[2] : "示例程序";
        return cmd_batch(dir);
    }
    fprintf(stderr, "unknown command: %s\n", cmd);
    return 2;
}
