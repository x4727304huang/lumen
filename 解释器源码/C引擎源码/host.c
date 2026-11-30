/*
 * lumen_c/host.c — 默认宿主（store.* / clock.now / lib.* / lang.*）
 *
 * 与 lumen.py 的 default_host() 逐条对齐：
 *   store.list(collection)              → list（深拷贝）
 *   store.get(collection, key)          → record | void
 *   store.put(collection, record)       → record（有 id 且存在则替换，否则 max+1 追加）
 *   store.patch(collection, key, changes)→ record | void（浅合并，id 保持）
 *   store.remove(collection, key)       → bool
 *   store.count(collection)             → int
 *   store.clear(collection)             → int（清空前的条数）
 *   clock.now()                         → "YYYY-MM-DDTHH:MM:SS.mmmZ"（UTC）
 *   lib.say(text)                       → void（进日志）
 *   lib.emit(payload)                   → void（进 emitted 列表）
 *   lang.eval(source)                   → 用全新解释器求值
 *   lang.run(file, fn, args)            → 全新解释器加载 programs/<file> 后调用
 *   lang.names()                        → 内置函数名列表
 *
 * 出错一律抛语言级 host 错误（err.kind = "host"），不让宿主崩。
 */
#include "interp.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---------------------------------------------------------------- 内存集合 */
typedef struct {
    char *name;
    LVal *items;      /* L_LIST */
} Coll;

typedef struct {
    Coll *items;
    int len;
    int cap;
    LVal *emitted;    /* L_LIST */
    char **lines;     /* lib.say 的输出（给 CLI 打印） */
    int nlines;
    int caplines;
} StoreData;

static StoreData *sdata(LHost *h)
{
    return h && h->ud ? (StoreData *)h->ud->payload : NULL;
}

static LVal *coll_of(StoreData *sd, const char *name)
{
    for (int i = 0; i < sd->len; i++) {
        if (strcmp(sd->items[i].name, name) == 0)
            return sd->items[i].items;
    }
    if (sd->len == sd->cap) {
        int cap = sd->cap ? sd->cap * 2 : 8;
        Coll *ni = (Coll *)realloc(sd->items, (size_t)cap * sizeof(Coll));
        if (!ni)
            return NULL;
        sd->items = ni;
        sd->cap = cap;
    }
    size_t n = strlen(name);
    sd->items[sd->len].name = (char *)malloc(n + 1);
    memcpy(sd->items[sd->len].name, name, n + 1);
    sd->items[sd->len].items = lval_list(4);
    return sd->items[sd->len++].items;
}

static int host_fail(LErr *err, const char *msg)
{
    err->kind = "host";
    err->message = (char *)malloc(strlen(msg) + 1);
    if (err->message)
        strcpy(err->message, msg);
    err->line = 0;
    return 0;
}

/* id_of(rec)：记录的 id（数字）或 0 */
static int64_t rec_id(LVal *rec)
{
    if (!rec || rec->kind != L_REC)
        return 0;
    LVal *v = lrec_get(rec, "id");
    if (!v || !lval_is_num(v))
        return 0;
    return lval_as_int(v);
}

/* as_key(v)：把 key 规范成 int64；非法 → 0 并置 ok=0 */
static int64_t as_key(LVal *v, int *ok)
{
    *ok = 1;
    if (!v)
        goto bad;
    if (v->kind == L_INT)
        return v->u.i;
    if (v->kind == L_FLOAT) {
        if (v->u.d == (double)(int64_t)v->u.d)
            return (int64_t)v->u.d;
        goto bad;
    }
    if (v->kind == L_STR) {
        char *stop = NULL;
        long long n = strtoll(v->u.s->data, &stop, 10);
        if (stop == v->u.s->data)
            goto bad;
        while (*stop == ' ' || *stop == '\t')
            stop++;
        if (*stop != '\0')
            goto bad;
        return (int64_t)n;
    }
bad:
    *ok = 0;
    return 0;
}

/* ---------------------------------------------------------------- store.* */
static LVal *h_store_list(LHost *h, LVal **args, int nargs, LErr *err, int line)
{
    (void)line;
    if (nargs != 1 || args[0]->kind != L_STR) {
        host_fail(err, "store: collection must be a non-empty string");
        return NULL;
    }
    if (args[0]->u.s->len == 0) {
        host_fail(err, "store: collection must be a non-empty string");
        return NULL;
    }
    LVal *c = coll_of(sdata(h), args[0]->u.s->data);
    if (!c) {
        host_fail(err, "store: out of memory");
        return NULL;
    }
    LVal *out = lval_list(c->u.l->len + 1);
    for (uint32_t i = 0; i < c->u.l->len; i++) {
        LVal *cp = lval_deep_copy(c->u.l->items[i]);
        llist_push(out, cp);
        lval_release(cp);
    }
    return out;
}

static LVal *h_store_get(LHost *h, LVal **args, int nargs, LErr *err, int line)
{
    (void)line;
    if (nargs != 2 || args[0]->kind != L_STR) {
        host_fail(err, "store: collection must be a non-empty string");
        return NULL;
    }
    int ok = 1;
    int64_t key = as_key(args[1], &ok);
    if (!ok) {
        host_fail(err, "store: bad key");
        return NULL;
    }
    LVal *c = coll_of(sdata(h), args[0]->u.s->data);
    for (uint32_t i = 0; i < c->u.l->len; i++) {
        LVal *rec = c->u.l->items[i];
        if (rec_id(rec) == key)
            return lval_deep_copy(rec);
    }
    return lval_retain(lval_nil());
}

static LVal *h_store_put(LHost *h, LVal **args, int nargs, LErr *err, int line)
{
    (void)line;
    if (nargs != 2 || args[0]->kind != L_STR || args[1]->kind != L_REC) {
        host_fail(err, "store: record expected");
        return NULL;
    }
    LVal *c = coll_of(sdata(h), args[0]->u.s->data);
    LVal *rec = lval_deep_copy(args[1]);
    int64_t rid = rec_id(rec);
    if (rid != 0) {
        for (uint32_t i = 0; i < c->u.l->len; i++) {
            if (rec_id(c->u.l->items[i]) == rid) {
                lval_retain(rec);
                lval_release(c->u.l->items[i]);
                c->u.l->items[i] = rec;
                lval_release(rec);
                return lval_deep_copy(rec);
            }
        }
    }
    int64_t mx = 0;
    for (uint32_t i = 0; i < c->u.l->len; i++) {
        int64_t v = rec_id(c->u.l->items[i]);
        if (v > mx)
            mx = v;
    }
    char idbuf[32];
    snprintf(idbuf, sizeof(idbuf), "%lld", (long long)(mx + 1));
    lrec_set(rec, "id", lval_int(mx + 1));
    llist_push(c, rec);
    lval_release(rec);
    return lval_deep_copy(c->u.l->items[c->u.l->len - 1]);
}

static LVal *h_store_patch(LHost *h, LVal **args, int nargs, LErr *err, int line)
{
    (void)line;
    if (nargs != 3 || args[0]->kind != L_STR || args[2]->kind != L_REC) {
        host_fail(err, "store: record expected");
        return NULL;
    }
    int ok = 1;
    int64_t key = as_key(args[1], &ok);
    if (!ok) {
        host_fail(err, "store: bad key");
        return NULL;
    }
    LVal *c = coll_of(sdata(h), args[0]->u.s->data);
    for (uint32_t i = 0; i < c->u.l->len; i++) {
        LVal *rec = c->u.l->items[i];
        if (rec_id(rec) != key)
            continue;
        for (uint32_t k = 0; k < args[2]->u.r->len; k++)
            lrec_set(rec, args[2]->u.r->ent[k].key, args[2]->u.r->ent[k].val);
        lrec_set(rec, "id", lval_int(key));
        return lval_deep_copy(rec);
    }
    return lval_retain(lval_nil());
}

static LVal *h_store_remove(LHost *h, LVal **args, int nargs, LErr *err,
                            int line)
{
    (void)line;
    if (nargs != 2 || args[0]->kind != L_STR) {
        host_fail(err, "store: collection must be a non-empty string");
        return NULL;
    }
    int ok = 1;
    int64_t key = as_key(args[1], &ok);
    if (!ok) {
        host_fail(err, "store: bad key");
        return NULL;
    }
    LVal *c = coll_of(sdata(h), args[0]->u.s->data);
    for (uint32_t i = 0; i < c->u.l->len; i++) {
        if (rec_id(c->u.l->items[i]) == key) {
            lval_release(c->u.l->items[i]);
            for (uint32_t k = i; k + 1 < c->u.l->len; k++)
                c->u.l->items[k] = c->u.l->items[k + 1];
            c->u.l->len--;
            return lval_bool(1);
        }
    }
    return lval_bool(0);
}

static LVal *h_store_count(LHost *h, LVal **args, int nargs, LErr *err,
                           int line)
{
    (void)line;
    if (nargs != 1 || args[0]->kind != L_STR) {
        host_fail(err, "store: collection must be a non-empty string");
        return NULL;
    }
    LVal *c = coll_of(sdata(h), args[0]->u.s->data);
    return lval_int(c->u.l->len);
}

static LVal *h_store_clear(LHost *h, LVal **args, int nargs, LErr *err,
                           int line)
{
    (void)line;
    if (nargs != 1 || args[0]->kind != L_STR) {
        host_fail(err, "store: collection must be a non-empty string");
        return NULL;
    }
    LVal *c = coll_of(sdata(h), args[0]->u.s->data);
    int64_t n = c->u.l->len;
    for (uint32_t i = 0; i < c->u.l->len; i++)
        lval_release(c->u.l->items[i]);
    c->u.l->len = 0;
    return lval_int(n);
}

/* ---------------------------------------------------------------- clock / lib */
static LVal *h_clock_now(LHost *h, LVal **args, int nargs, LErr *err, int line)
{
    (void)h;
    (void)args;
    (void)nargs;
    (void)err;
    (void)line;
    char buf[64];
    time_t t = time(NULL);
    struct tm g;
    gmtime_s(&g, &t);
    strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", &g);
    char out[80];
    snprintf(out, sizeof(out), "%s.000Z", buf);
    return lval_str(out);
}

static LVal *h_lib_say(LHost *h, LVal **args, int nargs, LErr *err, int line)
{
    (void)err;
    (void)line;
    if (nargs != 1) {
        host_fail(err, "lib.say expects 1 argument");
        return NULL;
    }
    StoreData *sd = sdata(h);
    char *t = lval_text(args[0]);
    if (sd->nlines == sd->caplines) {
        int cap = sd->caplines ? sd->caplines * 2 : 8;
        char **ni = (char **)realloc(sd->lines, (size_t)cap * sizeof(char *));
        if (ni) {
            sd->lines = ni;
            sd->caplines = cap;
        }
    }
    if (sd->nlines < sd->caplines)
        sd->lines[sd->nlines++] = t ? t : strdup("");
    else
        free(t);
    return lval_retain(lval_nil());
}

static LVal *h_lib_emit(LHost *h, LVal **args, int nargs, LErr *err, int line)
{
    (void)line;
    if (nargs != 1) {
        host_fail(err, "lib.emit expects 1 argument");
        return NULL;
    }
    StoreData *sd = sdata(h);
    if (!sd->emitted)
        sd->emitted = lval_list(4);
    llist_push(sd->emitted, args[0]);
    return lval_retain(lval_nil());
}

/* ---------------------------------------------------------------- lang.* */
static LVal *h_lang_eval(LHost *h, LVal **args, int nargs, LErr *err, int line)
{
    (void)line;
    if (nargs != 1 || args[0]->kind != L_STR) {
        host_fail(err, "source-must-be-string");
        return NULL;
    }
    LInterp *fresh = interp_new(h);
    LErr sub;
    memset(&sub, 0, sizeof(sub));
    LVal *out = NULL;
    if (!interp_eval(fresh, args[0]->u.s->data, args[0]->u.s->len,
                     "lang.eval", &out, &sub)) {
        /* 原样透传内部错误的 kind/message/line（lumen.py 就是这么做的） */
        err->kind = sub.kind ? sub.kind : "runtime";
        err->message = sub.message ? sub.message : NULL;
        err->line = sub.line;
        interp_free(fresh);
        return NULL;
    }
    interp_free(fresh);
    return out;
}

static LVal *h_lang_run(LHost *h, LVal **args, int nargs, LErr *err, int line)
{
    (void)line;
    if (nargs != 3 || args[0]->kind != L_STR || args[1]->kind != L_STR ||
        args[2]->kind != L_LIST) {
        host_fail(err, "bad-lang-run");
        return NULL;
    }
    const char *dir = getenv("LUMEN_PROGRAMS");
    char path[1024];
    if (dir)
        snprintf(path, sizeof(path), "%s/%s", dir, args[0]->u.s->data);
    else
        snprintf(path, sizeof(path), "programs/%s", args[0]->u.s->data);
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        char msg[1200];
        snprintf(msg, sizeof(msg), "program-not-found:%s", args[0]->u.s->data);
        host_fail(err, msg);
        return NULL;
    }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    char *src = (char *)malloc((size_t)sz + 1);
    if (!src) {
        fclose(fp);
        host_fail(err, "out-of-memory");
        return NULL;
    }
    if (sz > 0)
        fread(src, 1, (size_t)sz, fp);
    src[sz] = '\0';
    fclose(fp);

    LInterp *fresh = interp_new(h);
    LErr sub;
    memset(&sub, 0, sizeof(sub));
    LVal *tmp = NULL;
    if (!interp_eval(fresh, src, (uint32_t)sz, args[0]->u.s->data, &tmp, &sub)) {
        err->kind = sub.kind ? sub.kind : "runtime";
        err->message = sub.message ? sub.message : NULL;
        err->line = sub.line;
        free(src);
        interp_free(fresh);
        return NULL;
    }
    if (tmp)
        lval_release(tmp);
    free(src);
    LVal **argv = (LVal **)calloc(args[2]->u.l->len ? args[2]->u.l->len : 1,
                                 sizeof(LVal *));
    for (uint32_t i = 0; i < args[2]->u.l->len; i++)
        argv[i] = lval_deep_copy(args[2]->u.l->items[i]);
    LVal *out = NULL;
    int ok = interp_call(fresh, args[1]->u.s->data, argv, (int)args[2]->u.l->len,
                         &out, &sub);
    for (uint32_t i = 0; i < args[2]->u.l->len; i++)
        lval_release(argv[i]);
    free(argv);
    interp_free(fresh);
    if (!ok) {
        err->kind = sub.kind ? sub.kind : "runtime";
        err->message = sub.message ? sub.message : NULL;
        err->line = sub.line;
        return NULL;
    }
    return out;
}

static LVal *h_lang_names(LHost *h, LVal **args, int nargs, LErr *err, int line)
{
    (void)h;
    (void)args;
    (void)nargs;
    (void)err;
    (void)line;
    return lval_list(1);
}

/* ---------------------------------------------------------------- 构造 */

void lhost_set_out(LHost *h, void (*out)(void *ud, const char *line), void *ud)
{
    if (!h)
        return;
    h->out = out;
    h->out_ud = ud;
}

LHost *lhost_default(void)
{
    LHost *h = lhost_new();
    StoreData *sd = (StoreData *)calloc(1, sizeof(StoreData));
    h->ud = (LHostBox *)calloc(1, sizeof(LHostBox));
    h->ud->payload = sd;
    h->ud->extra = NULL;
    lhost_add(h, "store.list", h_store_list);
    lhost_add(h, "store.get", h_store_get);
    lhost_add(h, "store.put", h_store_put);
    lhost_add(h, "store.patch", h_store_patch);
    lhost_add(h, "store.remove", h_store_remove);
    lhost_add(h, "store.count", h_store_count);
    lhost_add(h, "store.clear", h_store_clear);
    lhost_add(h, "clock.now", h_clock_now);
    lhost_add(h, "lib.say", h_lib_say);
    lhost_add(h, "lib.emit", h_lib_emit);
    lhost_add(h, "lang.eval", h_lang_eval);
    lhost_add(h, "lang.run", h_lang_run);
    lhost_add(h, "lang.names", h_lang_names);
    return h;
}

void lhost_default_free(LHost *h)
{
    if (!h)
        return;
    StoreData *sd = sdata(h);
    if (h->ud)
        h->ud->payload = NULL;   /* lhost_free 会释放盒本身 */
    if (sd) {
        for (int i = 0; i < sd->len; i++) {
            free(sd->items[i].name);
            lval_release(sd->items[i].items);
        }
        free(sd->items);
        if (sd->emitted)
            lval_release(sd->emitted);
        for (int i = 0; i < sd->nlines; i++)
            free(sd->lines[i]);
        free(sd->lines);
        free(sd);
    }
    lhost_free(h);
}

char *lhost_store_json(LHost *h)
{
    StoreData *sd = sdata(h);
    if (!sd)
        return NULL;
    LVal *root = lval_rec((uint32_t)(sd->len + 1));
    for (int i = 0; i < sd->len; i++)
        lrec_set(root, sd->items[i].name, sd->items[i].items);
    char *out = lval_json(root, 0, 0, 0);
    lval_release(root);
    return out;
}
