/*
 * lumen_c/lex.c — LUMEN 词法分析器
 *
 * 逐字节照 lumen.py 的 tokenize() 实现：同一份源码必须产出完全相同的
 * Token 序列（kind / text / line / col 四项全部对齐 golden/tokens.json）。
 */
#include "lex.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 两字符符号（顺序敏感：必须先匹配长的） */
static const char *SYM2[] = {"⌗⌗", "⌸⌸", "⟦⟧", "**", "<=", ">=", "==", "!=",
                             "&&", "||", ":=", "::", NULL};

/* 单字符符号（用 UTF-8 字节串比较） */
static const char *SYM1[] = {
    ";", "◇", "⇐", "⇚", "⇒", "⊘", "⊚", "⊕", "⊗", "∼",
    "*", "/", "%", "+", "-", "<", ">", "=", "!", "(", ")", "[", "]",
    "{", "}", ",", ":", ".", "@", "?", "^", "✓", "✗", "␀",
    "⟦", "⟧", "⌗", "⌸", "⌹", "⌘", "Σ", "⇡", "⇣", "⇢",
    "⤷", "⇅", "∋", "⋮", "⧺", "◎", "⟳", "λ", "◫", "⏹", "⏭",
    NULL
};

/* 开引号 → 闭引号 */
static const struct {
    const char *open;
    const char *close;
} QUOTES[] = {
    {"\"", "\""}, {"'", "'"}, {"⟪", "⟫"}, {"«", "»"}, {"⟨", "⟩"}, {NULL, NULL}
};

const char *tok_kind_name(TKind k)
{
    switch (k) {
    case T_EOF: return "eof";
    case T_NAME: return "name";
    case T_SYM: return "sym";
    case T_NUM: return "num";
    case T_STR: return "str";
    case T_HOST: return "host";
    }
    return "?";
}

/* ---------------------------------------------------------------- 工具 */
static int utf8_seq_len(unsigned char c)
{
    if (c < 0x80)
        return 1;
    if ((c & 0xE0) == 0xC0)
        return 2;
    if ((c & 0xF0) == 0xE0)
        return 3;
    if ((c & 0xF8) == 0xF0)
        return 4;
    return 1;
}

/* 源码里从 i 开始是否匹配字面串 s */
static int at(const char *src, uint32_t n, uint32_t i, const char *s)
{
    size_t m = strlen(s);
    if (i + m > n)
        return 0;
    return memcmp(src + i, s, m) == 0;
}

static int ident_start(unsigned char c)
{
    if (c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))
        return 1;
    return c >= 0x80;
}

static int ident_cont(unsigned char c)
{
    if (ident_start(c))
        return 1;
    return c >= '0' && c <= '9';
}


/* col 必须按 Unicode 码点计数（Python 的字符串索引是字符，不是字节） */
static int cp_col(const char *src, uint32_t line_start, uint32_t pos)
{
    int n = 1;
    for (uint32_t k = line_start; k < pos; k++) {
        if (((unsigned char)src[k] & 0xC0) != 0x80)
            n++;
    }
    return n;
}

/* ---------------------------------------------------------------- 容器 */
void toklist_init(TokList *tl)
{
    tl->toks = NULL;
    tl->len = 0;
    tl->cap = 0;
}

void toklist_free(TokList *tl)
{
    if (!tl)
        return;
    for (int i = 0; i < tl->len; i++) {
        free(tl->toks[i].text);
        if (tl->toks[i].num)
            lval_release(tl->toks[i].num);
    }
    free(tl->toks);
    tl->toks = NULL;
    tl->len = tl->cap = 0;
}

int toklist_push(TokList *tl, Token t)
{
    if (tl->len == tl->cap) {
        int cap = tl->cap ? tl->cap * 2 : 64;
        Token *nt = (Token *)realloc(tl->toks, (size_t)cap * sizeof(Token));
        if (!nt)
            return 0;
        tl->toks = nt;
        tl->cap = cap;
    }
    tl->toks[tl->len++] = t;
    return 1;
}

/* ---------------------------------------------------------------- 错误 */
static int fail(LErr *err, const char *kind, const char *msg, int line)
{
    if (err) {
        err->kind = kind;
        err->message = (char *)malloc(strlen(msg) + 1);
        if (err->message)
            strcpy(err->message, msg);
        err->line = line;
    }
    return 0;
}

/* ---------------------------------------------------------------- 数字 */
/* 把数字原文转成语言值：与 Python 的 norm(float(raw)) / int(raw) 一致 */
static LVal *make_number(const char *raw, size_t len, int *is_float)
{
    char buf[64];
    if (len >= sizeof(buf))
        len = sizeof(buf) - 1;
    memcpy(buf, raw, len);
    buf[len] = '\0';
    *is_float = 0;
    for (size_t i = 0; i < len; i++) {
        if (buf[i] == '.' || buf[i] == 'e' || buf[i] == 'E') {
            *is_float = 1;
            break;
        }
    }
    if (*is_float) {
        double d = strtod(buf, NULL);
        return num_normalize_double(d);
    }
    /* 整数：先按 int64 解析；超过 2^53 就按 double 再规范化 */
    errno = 0;
    long long v = strtoll(buf, NULL, 10);
    if (errno == ERANGE || llabs(v) > 9007199254740992LL) {
        double d = strtod(buf, NULL);
        return num_normalize_double(d);
    }
    return lval_int((int64_t)v);
}

/* ---------------------------------------------------------------- 主函数 */
int lex_source(const char *src, uint32_t n, TokList *out, LErr *err)
{
    uint32_t i = 0;
    int line = 1;
    uint32_t ls = 0;     /* 当前行起始字节 */

    while (i < n) {
        unsigned char c = (unsigned char)src[i];

        /* 空白 */
        if (c == '\n' || c == '\r' || c == ' ' || c == '\t' || c == 0x0b ||
            c == 0x0c) {
            if (c == '\n') {
                line++;
                ls = i + 1;
            }
            i++;
            continue;
        }

        /* 注释：# 或 // 到行尾 */
        if (c == '#' || (c == '/' && i + 1 < n && src[i + 1] == '/')) {
            while (i < n && src[i] != '\n')
                i++;
            continue;
        }

        int col = cp_col(src, ls, i);

        /* 字符串 */
        int qidx = -1;
        for (int q = 0; QUOTES[q].open; q++) {
            if (at(src, n, i, QUOTES[q].open)) {
                qidx = q;
                break;
            }
        }
        if (qidx >= 0) {
            const char *close = QUOTES[qidx].close;
            i += (uint32_t)strlen(QUOTES[qidx].open);
            SBuf sb;
            sb_init_buf(&sb);
            int closed = 0;
            while (i < n) {
                if (at(src, n, i, close)) {
                    i += (uint32_t)strlen(close);
                    closed = 1;
                    break;
                }
                if (src[i] == '\\') {
                    i++;
                    if (i >= n) {
                        sb_free(&sb);
                        return fail(err, "lex", "unterminated string", line);
                    }
                    char e = src[i];
                    if (e == 'n') { sb_putc(&sb, '\n'); i++; }
                    else if (e == 't') { sb_putc(&sb, '\t'); i++; }
                    else if (e == 'r') { sb_putc(&sb, '\r'); i++; }
                    else if (e == '0') { sb_putc(&sb, '\0'); i++; }
                    else if (e == 'u') {
                        if (i + 4 >= n) {
                            sb_free(&sb);
                            return fail(err, "lex", "bad escape", line);
                        }
                        char hex[5];
                        memcpy(hex, src + i + 1, 4);
                        hex[4] = '\0';
                        int cp = 0;
                        int okh = 1;
                        for (int h = 0; h < 4; h++) {
                            char hc = hex[h];
                            int d;
                            if (hc >= '0' && hc <= '9') d = hc - '0';
                            else if (hc >= 'a' && hc <= 'f') d = hc - 'a' + 10;
                            else if (hc >= 'A' && hc <= 'F') d = hc - 'A' + 10;
                            else { okh = 0; break; }
                            cp = cp * 16 + d;
                        }
                        if (!okh) {
                            sb_free(&sb);
                            return fail(err, "lex", "bad escape", line);
                        }
                        /* UTF-8 编码 */
                        if (cp < 0x80) {
                            sb_putc(&sb, (char)cp);
                        } else if (cp < 0x800) {
                            sb_putc(&sb, (char)(0xC0 | (cp >> 6)));
                            sb_putc(&sb, (char)(0x80 | (cp & 0x3F)));
                        } else {
                            sb_putc(&sb, (char)(0xE0 | (cp >> 12)));
                            sb_putc(&sb, (char)(0x80 | ((cp >> 6) & 0x3F)));
                            sb_putc(&sb, (char)(0x80 | (cp & 0x3F)));
                        }
                        i += 5;
                    } else {
                        /* \"  \\  \x → x 原样 */
                        sb_putc(&sb, e);
                        i++;
                    }
                    continue;
                }
                if (src[i] == '\n')
                    line++;
                sb_putc(&sb, src[i]);
                i++;
            }
            if (!closed) {
                sb_free(&sb);
                return fail(err, "lex", "unterminated string", line);
            }
            Token t;
            t.kind = T_STR;
            t.num = NULL;
            t.line = line;
            t.col = col;
            /* text 就是解码后的字符串内容 */
            t.text = sb.buf;
            sb.buf = NULL;
            sb_free(&sb);
            if (!toklist_push(out, t)) {
                free(t.text);
                return fail(err, "lex", "out of memory", line);
            }
            continue;
        }

        /* 宿主名 `...` */
        if (c == '`') {
            uint32_t start = ++i;
            while (i < n && src[i] != '`') {
                if (src[i] == '\n')
                    return fail(err, "lex", "unterminated host name", line);
                i++;
            }
            if (i >= n)
                return fail(err, "lex", "unterminated host name", line);
            uint32_t m = i - start;
            /* strip */
            while (m > 0 && (src[start] == ' ' || src[start] == '\t')) {
                start++;
                m--;
            }
            while (m > 0 && (src[start + m - 1] == ' ' || src[start + m - 1] == '\t'))
                m--;
            i++;  /* 跳过收尾反引号 */
            if (m == 0)
                return fail(err, "lex", "empty host name", line);
            Token t;
            t.kind = T_HOST;
            t.num = NULL;
            t.line = line;
            t.col = col;
            t.text = (char *)malloc(m + 1);
            if (!t.text)
                return fail(err, "lex", "out of memory", line);
            memcpy(t.text, src + start, m);
            t.text[m] = '\0';
            if (!toklist_push(out, t)) {
                free(t.text);
                return fail(err, "lex", "out of memory", line);
            }
            continue;
        }

        /* 数字 */
        if (c >= '0' && c <= '9') {
            uint32_t j = i;
            while (j < n && src[j] >= '0' && src[j] <= '9')
                j++;
            int isf = 0;
            if (j + 1 < n && src[j] == '.' && src[j + 1] >= '0' && src[j + 1] <= '9') {
                isf = 1;
                j++;
                while (j < n && src[j] >= '0' && src[j] <= '9')
                    j++;
            }
            if (j < n && (src[j] == 'e' || src[j] == 'E')) {
                uint32_t k = j + 1;
                if (k < n && (src[k] == '+' || src[k] == '-'))
                    k++;
                if (k < n && src[k] >= '0' && src[k] <= '9') {
                    isf = 1;
                    j = k;
                    while (j < n && src[j] >= '0' && src[j] <= '9')
                        j++;
                }
            }
            Token t;
            t.kind = T_NUM;
            t.num = make_number(src + i, j - i, &isf);
            t.line = line;
            t.col = col;
            size_t m = j - i;
            t.text = (char *)malloc(m + 1);
            if (!t.text) {
                lval_release(t.num);
                return fail(err, "lex", "out of memory", line);
            }
            memcpy(t.text, src + i, m);
            t.text[m] = '\0';
            i = j;
            if (!toklist_push(out, t)) {
                free(t.text);
                lval_release(t.num);
                return fail(err, "lex", "out of memory", line);
            }
            continue;
        }

        /* 两字符符号 */
        int matched = 0;
        for (int s = 0; SYM2[s]; s++) {
            if (at(src, n, i, SYM2[s])) {
                Token t;
                t.kind = T_SYM;
                t.num = NULL;
                t.line = line;
                t.col = col;
                size_t m = strlen(SYM2[s]);
                t.text = (char *)malloc(m + 1);
                if (!t.text)
                    return fail(err, "lex", "out of memory", line);
                memcpy(t.text, SYM2[s], m + 1);
                i += (uint32_t)m;
                toklist_push(out, t);
                matched = 1;
                break;
            }
        }
        if (matched)
            continue;

        /* 单字符符号 */
        for (int s = 0; SYM1[s]; s++) {
            if (at(src, n, i, SYM1[s])) {
                Token t;
                t.kind = T_SYM;
                t.num = NULL;
                t.line = line;
                t.col = col;
                size_t m = strlen(SYM1[s]);
                t.text = (char *)malloc(m + 1);
                if (!t.text)
                    return fail(err, "lex", "out of memory", line);
                memcpy(t.text, SYM1[s], m + 1);
                i += (uint32_t)m;
                toklist_push(out, t);
                matched = 1;
                break;
            }
        }
        if (matched)
            continue;

        /* 标识符 */
        if (ident_start(c)) {
            uint32_t j = i;
            while (j < n && ident_cont((unsigned char)src[j])) {
                if ((unsigned char)src[j] >= 0x80) {
                    int L = utf8_seq_len((unsigned char)src[j]);
                    if (j + (uint32_t)L <= n)
                        j += (uint32_t)L;
                    else
                        j++;
                } else {
                    j++;
                }
            }
            Token t;
            t.kind = T_NAME;
            t.num = NULL;
            t.line = line;
            t.col = col;
            size_t m = j - i;
            t.text = (char *)malloc(m + 1);
            if (!t.text)
                return fail(err, "lex", "out of memory", line);
            memcpy(t.text, src + i, m);
            t.text[m] = '\0';
            i = j;
            toklist_push(out, t);
            continue;
        }

        /* 其它字符：报错（带原字符） */
        {
            char msg[128];
            int L = utf8_seq_len(c);
            char ch[8] = {0};
            for (int k = 0; k < L && i + (uint32_t)k < n; k++)
                ch[k] = src[i + (uint32_t)k];
            snprintf(msg, sizeof(msg), "unexpected character: %s", ch);
            return fail(err, "lex", msg, line);
        }
    }

    Token eof;
    eof.kind = T_EOF;
    eof.num = NULL;
    eof.line = line;
    eof.col = cp_col(src, ls, i);
    eof.text = (char *)malloc(6);
    if (!eof.text)
        return fail(err, "lex", "out of memory", line);
    strcpy(eof.text, "<eof>");
    toklist_push(out, eof);
    return 1;
}
