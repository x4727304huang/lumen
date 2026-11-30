/*
 * lumen_c/json.c — JSON 解析 / 文件读写（C99）
 *
 * 与 Python 的 json.loads / json.dump(ensure_ascii=False, indent=0) 对齐：
 *   * 对象保持键顺序（记录本来就是插入序）
 *   * 整数写成整数、浮点写成最短往返（lval_float_repr）
 *   * 非 ASCII 字符原样输出（不转 \uXXXX）
 *   * load 容忍 UTF-8 BOM
 */
#include "json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *s;
    size_t i;
    int fail;
    char msg[256];
} JP;

static void jerr(JP *p, const char *what)
{
    if (!p->fail) {
        p->fail = 1;
        snprintf(p->msg, sizeof(p->msg), "%s at offset %zu", what, p->i);
    }
}

static void skip_ws(JP *p)
{
    while (p->s[p->i] == ' ' || p->s[p->i] == '\t' || p->s[p->i] == '\n' ||
           p->s[p->i] == '\r')
        p->i++;
}

static void put_utf8(SBuf *sb, uint32_t cp)
{
    if (cp < 0x80) {
        sb_putc(sb, (char)cp);
    } else if (cp < 0x800) {
        sb_putc(sb, (char)(0xC0 | (cp >> 6)));
        sb_putc(sb, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        sb_putc(sb, (char)(0xE0 | (cp >> 12)));
        sb_putc(sb, (char)(0x80 | ((cp >> 6) & 0x3F)));
        sb_putc(sb, (char)(0x80 | (cp & 0x3F)));
    } else {
        sb_putc(sb, (char)(0xF0 | (cp >> 18)));
        sb_putc(sb, (char)(0x80 | ((cp >> 12) & 0x3F)));
        sb_putc(sb, (char)(0x80 | ((cp >> 6) & 0x3F)));
        sb_putc(sb, (char)(0x80 | (cp & 0x3F)));
    }
}

static int hex4(JP *p, uint32_t *out)
{
    uint32_t v = 0;
    for (int k = 0; k < 4; k++) {
        char c = p->s[p->i];
        int d;
        if (c >= '0' && c <= '9')
            d = c - '0';
        else if (c >= 'a' && c <= 'f')
            d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F')
            d = c - 'A' + 10;
        else {
            jerr(p, "bad \\u escape");
            return 0;
        }
        v = v * 16 + (uint32_t)d;
        p->i++;
    }
    *out = v;
    return 1;
}

/* 读字符串，返回 malloc 的 UTF-8（\0 结尾） */
static char *read_string(JP *p, uint32_t *out_len)
{
    if (p->s[p->i] != '"') {
        jerr(p, "expected string");
        return NULL;
    }
    p->i++;
    SBuf sb;
    sb_init_buf(&sb);
    for (;;) {
        char c = p->s[p->i];
        if (c == '\0') {
            jerr(p, "unterminated string");
            sb_free(&sb);
            return NULL;
        }
        if (c == '"') {
            p->i++;
            break;
        }
        if (c == '\\') {
            p->i++;
            char e = p->s[p->i];
            if (e == '\0') {
                jerr(p, "unterminated escape");
                sb_free(&sb);
                return NULL;
            }
            p->i++;
            switch (e) {
            case '"': sb_putc(&sb, '"'); break;
            case '\\': sb_putc(&sb, '\\'); break;
            case '/': sb_putc(&sb, '/'); break;
            case 'b': sb_putc(&sb, '\b'); break;
            case 'f': sb_putc(&sb, '\f'); break;
            case 'n': sb_putc(&sb, '\n'); break;
            case 'r': sb_putc(&sb, '\r'); break;
            case 't': sb_putc(&sb, '\t'); break;
            case 'u': {
                uint32_t cp = 0;
                if (!hex4(p, &cp)) {
                    sb_free(&sb);
                    return NULL;
                }
                /* 代理对 -> 单个码点 */
                if (cp >= 0xD800 && cp <= 0xDBFF && p->s[p->i] == '\\' &&
                    p->s[p->i + 1] == 'u') {
                    size_t save = p->i;
                    p->i += 2;
                    uint32_t lo = 0;
                    if (hex4(p, &lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    } else {
                        p->i = save;
                    }
                }
                put_utf8(&sb, cp);
                break;
            }
            default:
                jerr(p, "bad escape");
                sb_free(&sb);
                return NULL;
            }
            continue;
        }
        sb_putc(&sb, c);
        p->i++;
    }
    if (out_len)
        *out_len = (uint32_t)sb.len;
    char *res = sb.buf;
    sb.buf = NULL;
    sb_free(&sb);
    if (!res)
        res = (char *)calloc(1, 1);
    return res;
}

static LVal *read_value(JP *p);

static LVal *read_object(JP *p)
{
    p->i++;                      /* { */
    LVal *rec = lval_rec(8);
    skip_ws(p);
    if (p->s[p->i] == '}') {
        p->i++;
        return rec;
    }
    for (;;) {
        skip_ws(p);
        uint32_t klen = 0;
        char *key = read_string(p, &klen);
        (void)klen;
        if (!key) {
            lval_release(rec);
            return NULL;
        }
        skip_ws(p);
        if (p->s[p->i] != ':') {
            jerr(p, "expected :");
            free(key);
            lval_release(rec);
            return NULL;
        }
        p->i++;
        LVal *v = read_value(p);
        if (!v) {
            free(key);
            lval_release(rec);
            return NULL;
        }
        lrec_set(rec, key, v);
        lval_release(v);
        free(key);
        skip_ws(p);
        if (p->s[p->i] == ',') {
            p->i++;
            continue;
        }
        if (p->s[p->i] == '}') {
            p->i++;
            return rec;
        }
        jerr(p, "expected , or }");
        lval_release(rec);
        return NULL;
    }
}

static LVal *read_array(JP *p)
{
    p->i++;                      /* [ */
    LVal *lst = lval_list(8);
    skip_ws(p);
    if (p->s[p->i] == ']') {
        p->i++;
        return lst;
    }
    for (;;) {
        LVal *v = read_value(p);
        if (!v) {
            lval_release(lst);
            return NULL;
        }
        llist_push(lst, v);
        lval_release(v);
        skip_ws(p);
        if (p->s[p->i] == ',') {
            p->i++;
            continue;
        }
        if (p->s[p->i] == ']') {
            p->i++;
            return lst;
        }
        jerr(p, "expected , or ]");
        lval_release(lst);
        return NULL;
    }
}

static LVal *read_number(JP *p)
{
    const char *start = p->s + p->i;
    char *stop = NULL;
    double d = strtod(start, &stop);
    if (stop == start) {
        jerr(p, "bad number");
        return NULL;
    }
    size_t n = (size_t)(stop - start);
    p->i += n;
    int isfloat = 0;
    for (size_t k = 0; k < n; k++) {
        if (start[k] == '.' || start[k] == 'e' || start[k] == 'E') {
            isfloat = 1;
            break;
        }
    }
    if (!isfloat) {
        /* 整数：超出 int64 就退回 double（与 Python 的 int 精度差异忽略） */
        long long v = strtoll(start, NULL, 10);
        return lval_int((int64_t)v);
    }
    return num_normalize_double(d);
}

static LVal *read_value(JP *p)
{
    skip_ws(p);
    char c = p->s[p->i];
    switch (c) {
    case '{':
        return read_object(p);
    case '[':
        return read_array(p);
    case '"': {
        uint32_t n = 0;
        char *str = read_string(p, &n);
        if (!str)
            return NULL;
        LVal *v = lval_str_take(str, n);
        return v;
    }
    case 't':
        if (strncmp(p->s + p->i, "true", 4) == 0) {
            p->i += 4;
            return lval_bool(1);
        }
        jerr(p, "bad literal");
        return NULL;
    case 'f':
        if (strncmp(p->s + p->i, "false", 5) == 0) {
            p->i += 5;
            return lval_bool(0);
        }
        jerr(p, "bad literal");
        return NULL;
    case 'n':
        if (strncmp(p->s + p->i, "null", 4) == 0) {
            p->i += 4;
            return lval_retain(lval_nil());
        }
        jerr(p, "bad literal");
        return NULL;
    case '\0':
        jerr(p, "unexpected end");
        return NULL;
    default:
        if (c == '-' || (c >= '0' && c <= '9'))
            return read_number(p);
        jerr(p, "unexpected character");
        return NULL;
    }
}

LVal *json_parse(const char *text, const char **errmsg)
{
    JP p;
    p.s = text ? text : "";
    p.i = 0;
    p.fail = 0;
    p.msg[0] = '\0';
    /* 剥 BOM */
    if ((unsigned char)p.s[0] == 0xEF && (unsigned char)p.s[1] == 0xBB &&
        (unsigned char)p.s[2] == 0xBF)
        p.i = 3;
    LVal *v = read_value(&p);
    if (p.fail) {
        if (v)
            lval_release(v);
        if (errmsg)
            *errmsg = p.msg;
        return NULL;
    }
    skip_ws(&p);
    if (p.s[p.i] != '\0') {
        if (errmsg)
            *errmsg = "trailing garbage";
        if (v)
            lval_release(v);
        return NULL;
    }
    return v;
}

LVal *json_parse_or_null(const char *text)
{
    return json_parse(text, NULL);
}

LVal *json_read_file(const char *path)
{
    if (!path || !*path)
        return NULL;
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return NULL;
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
    LVal *v = json_parse(buf, NULL);
    free(buf);
    return v;
}

int json_write_file(const char *path, LVal *value)
{
    if (!path || !*path || !value)
        return 0;
    char *text = lval_json(value, 1, 2, 0);
    if (!text)
        return 0;
    size_t plen = strlen(path);
    char *tmp = (char *)malloc(plen + 5);
    if (!tmp) {
        free(text);
        return 0;
    }
    memcpy(tmp, path, plen);
    memcpy(tmp + plen, ".tmp", 5);
    FILE *fp = fopen(tmp, "wb");
    if (!fp) {
        free(tmp);
        free(text);
        return 0;
    }
    size_t n = strlen(text);
    size_t wrote = n > 0 ? fwrite(text, 1, n, fp) : 0;
    fclose(fp);
    free(text);
    if (wrote != n) {
        remove(tmp);
        free(tmp);
        return 0;
    }
    remove(path);
    int ok = (rename(tmp, path) == 0);
    if (!ok)
        remove(tmp);
    free(tmp);
    return ok;
}
