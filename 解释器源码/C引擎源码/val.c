/*
 * lumen_c/val.c — LUMEN 值模型的实现（C99，只用标准库）
 *
 * 这里最关键的一段是 lval_float_repr：LUMEN 的 text(float) / JSON 输出必须
 * 与 Python 的最短往返表示逐字节一致（1e21 → "1e+21"、0.00001 → "0.00001"、
 * 1e-7 → "1e-7"）。C 的 %.17g 不是最短的，所以本实现：
 *   1) 用 %.17g / %.16g / … / %.1g 逐个精度试，取第一个能精确回转的数位串；
 *   2) 再按 Python 的规则排版（小数点位置 -5..21 用定点，否则用 e 记法）。
 * 这样 0.1+0.2 → "0.30000000000000004"、2**0.5 → "1.4142135623730951"，
 * 与 lumen.py 完全一致。
 */
#include "val.h"

#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* ====================================================================== */
/* 字符串缓冲                                                              */
/* ====================================================================== */
void sb_init_buf(SBuf *sb)
{
    sb->cap = 64;
    sb->len = 0;
    sb->buf = (char *)malloc(sb->cap);
    if (sb->buf)
        sb->buf[0] = '\0';
}

void sb_free(SBuf *sb)
{
    free(sb->buf);
    sb->buf = NULL;
    sb->len = sb->cap = 0;
}

static void sb_grow(SBuf *sb, size_t need)
{
    if (!sb->buf)
        sb_init_buf(sb);
    if (sb->len + need + 1 <= sb->cap)
        return;
    size_t cap = sb->cap ? sb->cap : 64;
    while (cap < sb->len + need + 1)
        cap *= 2;
    char *nb = (char *)realloc(sb->buf, cap);
    if (!nb)
        return;
    sb->buf = nb;
    sb->cap = cap;
}

void sb_putc(SBuf *sb, char c)
{
    sb_grow(sb, 1);
    sb->buf[sb->len++] = c;
    sb->buf[sb->len] = '\0';
}

void sb_putn(SBuf *sb, const char *s, size_t n)
{
    if (!s || !n)
        return;
    sb_grow(sb, n);
    memcpy(sb->buf + sb->len, s, n);
    sb->len += n;
    sb->buf[sb->len] = '\0';
}

void sb_puts(SBuf *sb, const char *s)
{
    if (!s)
        return;
    sb_putn(sb, s, strlen(s));
}

void sb_printf(SBuf *sb, const char *fmt, ...)
{
    char tmp[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if ((size_t)n < sizeof(tmp)) {
        sb_putn(sb, tmp, (size_t)n);
        return;
    }
    char *big = (char *)malloc((size_t)n + 1);
    if (!big)
        return;
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    sb_putn(sb, big, (size_t)n);
    free(big);
}

/* ====================================================================== */
/* 单例                                                                    */
/* ====================================================================== */
static LVal G_NIL = {L_NIL, {0}};
static LVal G_TRUE = {L_BOOL, {1}};
static LVal G_FALSE = {L_BOOL, {0}};

LVal *lval_nil(void) { return &G_NIL; }
LVal *lval_bool(int b) { return b ? &G_TRUE : &G_FALSE; }

/* ====================================================================== */
/* 构造                                                                    */
/* ====================================================================== */
static LVal *lval_new(LKind k)
{
    LVal *v = (LVal *)calloc(1, sizeof(LVal));
    if (!v) {
        fprintf(stderr, "lumen_c: out of memory\n");
        exit(70);
    }
    v->kind = k;
    return v;
}

LVal *lval_int(int64_t i)
{
    LVal *v = lval_new(L_INT);
    v->u.i = i;
    return v;
}

LVal *lval_float(double d)
{
    LVal *v = lval_new(L_FLOAT);
    v->u.d = d;
    return v;
}

LVal *num_normalize_double(double d)
{
    if (isfinite(d) && d == floor(d) && fabs(d) <= 9007199254740992.0)
        return lval_int((int64_t)d);
    return lval_float(d);
}

LVal *lval_str_take(char *utf8, uint32_t len)
{
    LStr *s = (LStr *)calloc(1, sizeof(LStr));
    if (!s) {
        free(utf8);
        return lval_nil();
    }
    s->rc = 1;
    s->len = len;
    s->hash = 0;
    s->data = utf8;
    LVal *v = lval_new(L_STR);
    v->u.s = s;
    return v;
}

LVal *lval_str_n(const char *utf8, uint32_t len)
{
    char *copy = (char *)malloc(len + 1);
    if (!copy)
        return lval_nil();
    if (len)
        memcpy(copy, utf8, len);
    copy[len] = '\0';
    return lval_str_take(copy, len);
}

LVal *lval_str(const char *utf8)
{
    if (!utf8)
        return lval_str_n("", 0);
    return lval_str_n(utf8, (uint32_t)strlen(utf8));
}

LVal *lval_list(uint32_t cap_hint)
{
    LList *l = (LList *)calloc(1, sizeof(LList));
    if (!l)
        return lval_nil();
    l->rc = 1;
    l->cap = cap_hint ? cap_hint : 4;
    l->len = 0;
    l->items = (LVal **)calloc(l->cap, sizeof(LVal *));
    LVal *v = lval_new(L_LIST);
    v->u.l = l;
    return v;
}

LVal *lval_rec(uint32_t cap_hint)
{
    LRec *r = (LRec *)calloc(1, sizeof(LRec));
    if (!r)
        return lval_nil();
    r->rc = 1;
    r->cap = cap_hint ? cap_hint : 4;
    r->len = 0;
    r->ent = (LEntry *)calloc(r->cap, sizeof(LEntry));
    LVal *v = lval_new(L_REC);
    v->u.r = r;
    return v;
}

LVal *lval_func(LClosure *c)
{
    LVal *v = lval_new(L_FUNC);
    v->u.c = c;
    return v;
}

LVal *lval_builtin(const char *name, LBuiltinFn fn)
{
    LBuiltin *b = (LBuiltin *)calloc(1, sizeof(LBuiltin));
    if (!b)
        return lval_nil();
    b->rc = 1;
    b->name = (char *)malloc(strlen(name) + 1);
    if (b->name)
        strcpy(b->name, name);
    b->fn = fn;
    LVal *v = lval_new(L_BUILTIN);
    v->u.bi = b;
    return v;
}

/* ====================================================================== */
/* 引用计数                                                                */
/* ====================================================================== */
void lval_release(LVal *v);

static void lstr_free(LStr *s)
{
    if (!s)
        return;
    free(s->data);
    free(s);
}

static void llist_free(LList *l)
{
    if (!l)
        return;
    for (uint32_t i = 0; i < l->len; i++)
        lval_release(l->items[i]);
    free(l->items);
    free(l);
}

static void lrec_free(LRec *r)
{
    if (!r)
        return;
    for (uint32_t i = 0; i < r->len; i++) {
        free(r->ent[i].key);
        lval_release(r->ent[i].val);
    }
    free(r->ent);
    free(r);
}

/* 闭包与内置在 func.c 里释放 */
void lclosure_free(LClosure *c);

static void lbuiltin_free(LBuiltin *b)
{
    if (!b)
        return;
    free(b->name);
    free(b);
}

LVal *lval_retain(LVal *v)
{
    if (!v)
        return v;
    switch (v->kind) {
    case L_STR:
        v->u.s->rc++;
        break;
    case L_LIST:
        v->u.l->rc++;
        break;
    case L_REC:
        v->u.r->rc++;
        break;
    case L_FUNC:
        v->u.c->rc++;
        break;
    case L_BUILTIN:
        v->u.bi->rc++;
        break;
    default:
        break;
    }
    return v;
}

void lval_release(LVal *v)
{
    if (!v)
        return;
    switch (v->kind) {
    case L_STR:
        if (--v->u.s->rc <= 0) {
            lstr_free(v->u.s);
            free(v);
        }
        return;
    case L_LIST:
        if (--v->u.l->rc <= 0) {
            llist_free(v->u.l);
            free(v);
        }
        return;
    case L_REC:
        if (--v->u.r->rc <= 0) {
            lrec_free(v->u.r);
            free(v);
        }
        return;
    case L_FUNC:
        /* 由 func.c 里的 lclosure_free 处理（先减 rc） */
        if (--v->u.c->rc <= 0) {
            lclosure_free(v->u.c);
            free(v);
        }
        return;
    case L_BUILTIN:
        if (--v->u.bi->rc <= 0) {
            lbuiltin_free(v->u.bi);
            free(v);
        }
        return;
    default:
        /* nil / bool 是单例，不 free */
        return;
    }
}

/* ====================================================================== */
/* 类型                                                                    */
/* ====================================================================== */
const char *lval_kind_name(LVal *v)
{
    if (!v)
        return "void";
    switch (v->kind) {
    case L_NIL: return "void";
    case L_BOOL: return "bool";
    case L_INT: return "int";
    case L_FLOAT: return "float";
    case L_STR: return "string";
    case L_LIST: return "list";
    case L_REC: return "record";
    case L_FUNC: return "function";
    case L_BUILTIN: return "function";
    }
    return "value";
}

int lval_is_num(LVal *v)
{
    return v && (v->kind == L_INT || v->kind == L_FLOAT);
}

int lval_truthy(LVal *v)
{
    if (!v || v->kind == L_NIL)
        return 0;
    switch (v->kind) {
    case L_BOOL: return v->u.b != 0;
    case L_INT: return v->u.i != 0;
    case L_FLOAT: return v->u.d != 0.0;
    case L_STR: return v->u.s->len > 0;
    case L_LIST: return v->u.l->len > 0;
    case L_REC: return v->u.r->len > 0;
    default: return 1;
    }
}

int64_t lval_as_int(LVal *v)
{
    if (!v)
        return 0;
    if (v->kind == L_INT)
        return v->u.i;
    if (v->kind == L_FLOAT)
        return (int64_t)v->u.d;
    return 0;
}

double lval_as_double(LVal *v)
{
    if (!v)
        return 0.0;
    if (v->kind == L_INT)
        return (double)v->u.i;
    if (v->kind == L_FLOAT)
        return v->u.d;
    return 0.0;
}

/* ====================================================================== */
/* 列表                                                                    */
/* ====================================================================== */
int llist_push(LVal *lst, LVal *item)
{
    if (!lst || lst->kind != L_LIST)
        return 0;
    LList *l = lst->u.l;
    if (l->len == l->cap) {
        uint32_t cap = l->cap ? l->cap * 2 : 4;
        LVal **ni = (LVal **)realloc(l->items, cap * sizeof(LVal *));
        if (!ni)
            return 0;
        l->items = ni;
        l->cap = cap;
    }
    l->items[l->len++] = lval_retain(item);
    return 1;
}

LVal *llist_get(LVal *lst, int64_t idx)
{
    if (!lst || lst->kind != L_LIST)
        return NULL;
    LList *l = lst->u.l;
    if (idx < 0)
        idx += (int64_t)l->len;
    if (idx < 0 || idx >= (int64_t)l->len)
        return NULL;
    return l->items[idx];
}

/* ====================================================================== */
/* 记录                                                                    */
/* ====================================================================== */
int32_t lrec_index(LVal *rec, const char *key)
{
    if (!rec || rec->kind != L_REC || !key)
        return -1;
    LRec *r = rec->u.r;
    for (uint32_t i = 0; i < r->len; i++) {
        if (strcmp(r->ent[i].key, key) == 0)
            return (int32_t)i;
    }
    return -1;
}

LVal *lrec_get(LVal *rec, const char *key)
{
    int32_t i = lrec_index(rec, key);
    if (i < 0)
        return NULL;
    return rec->u.r->ent[i].val;
}

int lrec_set(LVal *rec, const char *key, LVal *val)
{
    if (!rec || rec->kind != L_REC || !key)
        return 0;
    LRec *r = rec->u.r;
    int32_t i = lrec_index(rec, key);
    if (i >= 0) {
        lval_retain(val);
        lval_release(r->ent[i].val);
        r->ent[i].val = val;
        return 1;
    }
    if (r->len == r->cap) {
        uint32_t cap = r->cap ? r->cap * 2 : 4;
        LEntry *ne = (LEntry *)realloc(r->ent, cap * sizeof(LEntry));
        if (!ne)
            return 0;
        r->ent = ne;
        r->cap = cap;
    }
    size_t n = strlen(key);
    char *k = (char *)malloc(n + 1);
    if (!k)
        return 0;
    memcpy(k, key, n + 1);
    r->ent[r->len].key = k;
    r->ent[r->len].val = lval_retain(val);
    r->len++;
    return 1;
}

int lrec_del(LVal *rec, const char *key)
{
    int32_t i = lrec_index(rec, key);
    if (i < 0)
        return 0;
    LRec *r = rec->u.r;
    free(r->ent[i].key);
    lval_release(r->ent[i].val);
    for (uint32_t j = (uint32_t)i; j + 1 < r->len; j++)
        r->ent[j] = r->ent[j + 1];
    r->len--;
    return 1;
}

/* ====================================================================== */
/* UTF-8 工具                                                              */
/* ====================================================================== */
char *lstr_cstr(LVal *v)
{
    if (!v || v->kind != L_STR)
        return "";
    return v->u.s->data;
}

uint32_t lstr_len(LVal *v)
{
    if (!v || v->kind != L_STR)
        return 0;
    return v->u.s->len;
}

/* 码点计数 */
uint32_t str_utf8_len(const char *s, uint32_t nbytes)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < nbytes; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c & 0xC0) != 0x80)
            n++;
    }
    return n;
}

/* 第 cpidx 个码点的字节偏移（cpidx 可以等于码点数 → 返回 nbytes） */
uint32_t str_utf8_off(const char *s, uint32_t nbytes, uint32_t cpidx)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < nbytes; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c & 0xC0) != 0x80) {
            if (n == cpidx)
                return i;
            n++;
        }
    }
    return nbytes;
}

char *str_utf8_slice(const char *s, uint32_t nbytes,
                     uint32_t cstart, uint32_t cend, uint32_t *out_len)
{
    uint32_t b0 = str_utf8_off(s, nbytes, cstart);
    uint32_t b1 = str_utf8_off(s, nbytes, cend);
    if (b1 < b0)
        b1 = b0;
    uint32_t n = b1 - b0;
    char *out = (char *)malloc(n + 1);
    if (!out) {
        if (out_len)
            *out_len = 0;
        return NULL;
    }
    memcpy(out, s + b0, n);
    out[n] = '\0';
    if (out_len)
        *out_len = n;
    return out;
}

/* ====================================================================== */
/* 深拷贝 / 深比较                                                         */
/* ====================================================================== */
LVal *lval_deep_copy(LVal *v)
{
    if (!v)
        return lval_nil();
    switch (v->kind) {
    case L_NIL:
    case L_BOOL:
    case L_INT:
    case L_FLOAT:
    case L_BUILTIN:
        return lval_retain(v);
    case L_STR:
        return lval_str_n(v->u.s->data, v->u.s->len);
    case L_LIST: {
        LVal *out = lval_list(v->u.l->len ? v->u.l->len : 4);
        for (uint32_t i = 0; i < v->u.l->len; i++) {
            LVal *c = lval_deep_copy(v->u.l->items[i]);
            llist_push(out, c);
            lval_release(c);
        }
        return out;
    }
    case L_REC: {
        LVal *out = lval_rec(v->u.r->len ? v->u.r->len : 4);
        for (uint32_t i = 0; i < v->u.r->len; i++) {
            LVal *c = lval_deep_copy(v->u.r->ent[i].val);
            lrec_set(out, v->u.r->ent[i].key, c);
            lval_release(c);
        }
        return out;
    }
    case L_FUNC:
        return lval_retain(v);
    }
    return lval_nil();
}

int lval_deep_eq(LVal *a, LVal *b)
{
    if (!a)
        a = lval_nil();
    if (!b)
        b = lval_nil();
    if (a->kind == L_BOOL || b->kind == L_BOOL) {
        return a->kind == L_BOOL && b->kind == L_BOOL && a->u.b == b->u.b;
    }
    if (a->kind == L_NIL || b->kind == L_NIL)
        return a->kind == L_NIL && b->kind == L_NIL;
    if (lval_is_num(a) && lval_is_num(b)) {
        if (a->kind == L_INT && b->kind == L_INT)
            return a->u.i == b->u.i;
        return lval_as_double(a) == lval_as_double(b);
    }
    if (a->kind == L_STR && b->kind == L_STR) {
        if (a->u.s->len != b->u.s->len)
            return 0;
        return memcmp(a->u.s->data, b->u.s->data, a->u.s->len) == 0;
    }
    if (a->kind == L_LIST && b->kind == L_LIST) {
        if (a->u.l->len != b->u.l->len)
            return 0;
        for (uint32_t i = 0; i < a->u.l->len; i++) {
            if (!lval_deep_eq(a->u.l->items[i], b->u.l->items[i]))
                return 0;
        }
        return 1;
    }
    if (a->kind == L_REC && b->kind == L_REC) {
        if (a->u.r->len != b->u.r->len)
            return 0;
        for (uint32_t i = 0; i < a->u.r->len; i++) {
            LVal *bv = lrec_get(b, a->u.r->ent[i].key);
            if (!bv)
                return 0;
            if (!lval_deep_eq(a->u.r->ent[i].val, bv))
                return 0;
        }
        return 1;
    }
    if ((a->kind == L_FUNC || a->kind == L_BUILTIN) &&
        (b->kind == L_FUNC || b->kind == L_BUILTIN))
        return a == b;
    return 0;
}

/* ====================================================================== */
/* 浮点最短往返（与 Python repr 对齐）                                      */
/* ====================================================================== */
char *lval_float_repr(double d)
{
    char out[64];
    if (isnan(d)) {
        strcpy(out, "null");        /* LUMEN: 非有限值在 JSON 里是 null */
        char *r = (char *)malloc(8);
        if (r)
            strcpy(r, out);
        return r;
    }
    if (isinf(d)) {
        char *r = (char *)malloc(8);
        if (r)
            strcpy(r, d > 0 ? "null" : "null");
        return r;
    }
    if (d == 0.0) {
        char *r = (char *)malloc(2);
        if (r)
            strcpy(r, "0");
        return r;
    }

    /* 1) 找最短的、能精确回转的有效位数 */
    char cand[64];
    cand[0] = '\0';
    for (int prec = 1; prec <= 17; prec++) {
        snprintf(out, sizeof(out), "%.*g", prec, d);
        double back = strtod(out, NULL);
        if (back == d) {
            strcpy(cand, out);
            break;
        }
    }
    if (cand[0] == '\0')
        snprintf(cand, sizeof(cand), "%.17g", d);

    /* 2) 拆成 sign / 数字 / 指数 */
    const char *p = cand;
    int neg = 0;
    if (*p == '-') {
        neg = 1;
        p++;
    }
    char digits[64];
    int nd = 0;
    int exp10 = 0;
    const char *e = p;
    while (*e && *e != 'e' && *e != 'E') {
        if (*e >= '0' && *e <= '9')
            digits[nd++] = *e;
        else if (*e == '.')
            exp10 -= 1;   /* 占位，稍后由整数位数修正 */
        e++;
    }
    digits[nd] = '\0';
    /* 计算小数点位置：digits 里第一个数字所在的十进制位 */
    /* 用整数部分长度修正 exp10 */
    exp10 = 0;
    {
        /* 整数部分长度：必须在 'e' / 'E' 处停下（1e-05 的整数部分只有 1 位） */
        const char *ip = p;
        int intlen = 0;
        while (*ip && *ip != '.' && *ip != 'e' && *ip != 'E') {
            intlen++;
            ip++;
        }
        exp10 = intlen;
        if (*e == 'e' || *e == 'E')
            exp10 += atoi(e + 1);
    }
    /* 去掉 digits 的前导 0（保持 exp10 不变，因为前导 0 不算有效位） */
    int start = 0;
    while (start < nd - 1 && digits[start] == '0') {
        start++;
        exp10--;
    }
    char dig2[64];
    int n2 = 0;
    for (int i = start; i < nd; i++)
        dig2[n2++] = digits[i];
    dig2[n2] = '\0';
    /* 去掉尾随 0 */
    while (n2 > 1 && dig2[n2 - 1] == '0') {
        dig2[--n2] = '\0';
    }
    if (n2 == 1 && dig2[0] == '0') {
        char *r = (char *)malloc(2);
        if (r)
            strcpy(r, "0");
        return r;
    }

    SBuf sb;
    sb_init_buf(&sb);
    if (neg)
        sb_putc(&sb, '-');
    int pointpos = exp10;   /* 小数点在第 pointpos 个数字之后 */
    if (pointpos > -5 && pointpos <= 21) {
        if (pointpos <= 0) {
            sb_puts(&sb, "0.");
            for (int i = 0; i < -pointpos; i++)
                sb_putc(&sb, '0');
            sb_puts(&sb, dig2);
        } else if (pointpos >= n2) {
            sb_puts(&sb, dig2);
            for (int i = 0; i < pointpos - n2; i++)
                sb_putc(&sb, '0');
        } else {
            char head[64];
            memcpy(head, dig2, (size_t)pointpos);
            head[pointpos] = '\0';
            sb_puts(&sb, head);
            sb_putc(&sb, '.');
            sb_puts(&sb, dig2 + pointpos);
        }
    } else {
        sb_putc(&sb, dig2[0]);
        if (n2 > 1) {
            sb_putc(&sb, '.');
            sb_puts(&sb, dig2 + 1);
        }
        int ex = pointpos - 1;
        sb_printf(&sb, "e%c%d", ex >= 0 ? '+' : '-', ex >= 0 ? ex : -ex);
    }
    char *res = sb.buf;
    sb.buf = NULL;
    sb_free(&sb);
    return res;
}

/* ====================================================================== */
/* text / JSON                                                             */
/* ====================================================================== */
static void json_quote_into(SBuf *sb, const char *s, uint32_t n)
{
    sb_putc(sb, '"');
    for (uint32_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"': sb_puts(sb, "\\\""); break;
        case '\\': sb_puts(sb, "\\\\"); break;
        case '\b': sb_puts(sb, "\\b"); break;
        case '\f': sb_puts(sb, "\\f"); break;
        case '\n': sb_puts(sb, "\\n"); break;
        case '\r': sb_puts(sb, "\\r"); break;
        case '\t': sb_puts(sb, "\\t"); break;
        default:
            if (c < 0x20)
                sb_printf(sb, "\\u%04x", c);
            else
                sb_putc(sb, (char)c);
        }
    }
    sb_putc(sb, '"');
}

static void json_into(SBuf *sb, LVal *v, int pretty, int indent, int level)
{
    if (!v) {
        sb_puts(sb, "null");
        return;
    }
    switch (v->kind) {
    case L_NIL:
        sb_puts(sb, "null");
        return;
    case L_BOOL:
        sb_puts(sb, v->u.b ? "true" : "false");
        return;
    case L_INT:
        sb_printf(sb, "%lld", (long long)v->u.i);
        return;
    case L_FLOAT: {
        char *r = lval_float_repr(v->u.d);
        sb_puts(sb, r ? r : "null");
        free(r);
        return;
    }
    case L_STR:
        json_quote_into(sb, v->u.s->data, v->u.s->len);
        return;
    case L_LIST: {
        if (v->u.l->len == 0) {
            sb_puts(sb, "[]");
            return;
        }
        sb_putc(sb, '[');
        for (uint32_t i = 0; i < v->u.l->len; i++) {
            if (i)
                sb_putc(sb, ',');
            if (pretty) {
                sb_putc(sb, '\n');
                for (int k = 0; k < indent * (level + 1); k++)
                    sb_putc(sb, ' ');
            }
            json_into(sb, v->u.l->items[i], pretty, indent, level + 1);
        }
        if (pretty) {
            sb_putc(sb, '\n');
            for (int k = 0; k < indent * level; k++)
                sb_putc(sb, ' ');
        }
        sb_putc(sb, ']');
        return;
    }
    case L_REC: {
        if (v->u.r->len == 0) {
            sb_puts(sb, "{}");
            return;
        }
        sb_putc(sb, '{');
        for (uint32_t i = 0; i < v->u.r->len; i++) {
            if (i)
                sb_putc(sb, ',');
            if (pretty) {
                sb_putc(sb, '\n');
                for (int k = 0; k < indent * (level + 1); k++)
                    sb_putc(sb, ' ');
            }
            json_quote_into(sb, v->u.r->ent[i].key,
                            (uint32_t)strlen(v->u.r->ent[i].key));
            sb_puts(sb, pretty ? ": " : ":");
            json_into(sb, v->u.r->ent[i].val, pretty, indent, level + 1);
        }
        if (pretty) {
            sb_putc(sb, '\n');
            for (int k = 0; k < indent * level; k++)
                sb_putc(sb, ' ');
        }
        sb_putc(sb, '}');
        return;
    }
    default:
        sb_puts(sb, "null");
        return;
    }
}

char *lval_json(LVal *v, int pretty, int indent, int level)
{
    SBuf sb;
    sb_init_buf(&sb);
    json_into(&sb, v, pretty, indent, level);
    char *res = sb.buf;
    sb.buf = NULL;
    sb_free(&sb);
    return res;
}

char *lval_text(LVal *v)
{
    if (!v || v->kind == L_NIL) {
        char *r = (char *)malloc(1);
        if (r)
            r[0] = '\0';
        return r;
    }
    switch (v->kind) {
    case L_BOOL: {
        char *r = (char *)malloc(6);
        if (r)
            strcpy(r, v->u.b ? "true" : "false");
        return r;
    }
    case L_INT: {
        char buf[32];
        snprintf(buf, sizeof(buf), "%lld", (long long)v->u.i);
        char *r = (char *)malloc(strlen(buf) + 1);
        if (r)
            strcpy(r, buf);
        return r;
    }
    case L_FLOAT:
        return lval_float_repr(v->u.d);
    case L_STR: {
        char *r = (char *)malloc(v->u.s->len + 1);
        if (r) {
            memcpy(r, v->u.s->data, v->u.s->len);
            r[v->u.s->len] = '\0';
        }
        return r;
    }
    case L_LIST:
    case L_REC:
        return lval_json(v, 0, 0, 0);
    default: {
        char *r = (char *)malloc(12);
        if (r)
            strcpy(r, "<function>");
        return r;
    }
    }
}
