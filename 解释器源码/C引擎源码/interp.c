/*
 * lumen_c/interp.c — LUMEN 求值器（C99）
 *
 * 与 lumen.py 的 Interpreter 对齐：
 *   * 环境：链式作用域（Env），Bind 定义在本层，块/循环体/函数体新开一层；
 *     Reassign 沿链找到就改，找不到 → name 错误（与 Python 一致）。
 *   * 控制流：return/break/continue 用"信号"枚举 + 解析器里一路向上传递，
 *     不用 setjmp，保证行为可预测。
 *   * 算术：整数保持 int64；/ 能整除返回 int；** 用 pow；% 对整数做
 *     「向零截断」的余数（与 Python 的 a - trunc(a/b)*b 一致，注意
 *     Python 的 % 其实是向负无穷取整，lumen.py 里专门实现了 trunc 语义，
 *     见 arith 的 % 分支）。
 *   * 值规范化：整值浮点 → int（|x| ≤ 2^53）。
 *   * 内置 19 组函数，每组 3-4 个拼写（见 BUILTIN_DEFS）。
 *   * 宿主调用 `` `name`(args) ``：查 host 表，参数先深拷贝成纯 JSON 值。
 */
#include "interp.h"

#include "parse.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SAFE_INT_D 9007199254740992.0

/* ====================================================================== */
/* 环境                                                                    */
/* ====================================================================== */
typedef struct {
    char *name;
    LVal *val;
} Bind;

struct Env {
    Env *parent;
    Bind *items;
    int len;
    int cap;
    int refs;
};

Env *env_new(Env *parent)
{
    Env *e = (Env *)calloc(1, sizeof(Env));
    if (!e) {
        fprintf(stderr, "lumen_c: out of memory (env)\n");
        exit(70);
    }
    e->parent = parent;
    if (parent)
        parent->refs++;
    e->refs = 1;
    return e;
}

void env_free(Env *e)
{
    if (!e)
        return;
    if (e->parent && --e->parent->refs <= 0)
        env_free(e->parent);
    for (int i = 0; i < e->len; i++) {
        free(e->items[i].name);
        lval_release(e->items[i].val);
    }
    free(e->items);
    free(e);
}

static int env_index(Env *e, const char *name)
{
    for (int i = 0; i < e->len; i++) {
        if (strcmp(e->items[i].name, name) == 0)
            return i;
    }
    return -1;
}

int env_define(Env *e, const char *name, LVal *v)
{
    int i = env_index(e, name);
    if (i >= 0) {
        lval_retain(v);
        lval_release(e->items[i].val);
        e->items[i].val = v;
        return 1;
    }
    if (e->len == e->cap) {
        int cap = e->cap ? e->cap * 2 : 8;
        Bind *ni = (Bind *)realloc(e->items, (size_t)cap * sizeof(Bind));
        if (!ni)
            return 0;
        e->items = ni;
        e->cap = cap;
    }
    size_t n = strlen(name);
    e->items[e->len].name = (char *)malloc(n + 1);
    if (!e->items[e->len].name)
        return 0;
    memcpy(e->items[e->len].name, name, n + 1);
    e->items[e->len].val = lval_retain(v);
    e->len++;
    return 1;
}

LVal *env_get(Env *e, const char *name)
{
    for (Env *c = e; c; c = c->parent) {
        int i = env_index(c, name);
        if (i >= 0)
            return c->items[i].val;
    }
    return NULL;
}

int env_has(Env *e, const char *name) { return env_get(e, name) != NULL; }

int env_assign(Env *e, const char *name, LVal *v)
{
    for (Env *c = e; c; c = c->parent) {
        int i = env_index(c, name);
        if (i >= 0) {
            lval_retain(v);
            lval_release(c->items[i].val);
            c->items[i].val = v;
            return 1;
        }
    }
    return 0;
}

/* ====================================================================== */
/* 闭包                                                                    */
/* ====================================================================== */
LClosure *closure_new(const char *name, char **params, int nparams,
                      NodeList *body, Env *env)
{
    LClosure *c = (LClosure *)calloc(1, sizeof(LClosure));
    if (!c) {
        fprintf(stderr, "lumen_c: out of memory (closure)\n");
        exit(70);
    }
    c->rc = 1;
    c->name = name ? strdup(name) : strdup("<lambda>");
    c->nparams = nparams;
    if (nparams > 0) {
        c->params = (char **)calloc((size_t)nparams, sizeof(char *));
        for (int i = 0; i < nparams; i++) {
            c->params[i] = params[i] ? strdup(params[i]) : strdup("");
        }
    }
    c->body = body;
    c->env = env;
    if (env)
        env->refs++;
    return c;
}

void lclosure_free(LClosure *c)
{
    if (!c)
        return;
    free(c->name);
    for (int i = 0; i < c->nparams; i++)
        free(c->params[i]);
    free(c->params);
    if (c->env && --c->env->refs <= 0)
        env_free(c->env);
    free(c);
}

/* ====================================================================== */
/* 宿主                                                                    */
/* ====================================================================== */
LHost *lhost_new(void)
{
    LHost *h = (LHost *)calloc(1, sizeof(LHost));
    if (!h)
        return NULL;
    h->ud = (LHostBox *)calloc(1, sizeof(LHostBox));
    return h;
}

void lhost_add(LHost *h, const char *name, LHostFn fn)
{
    h->names = (char **)realloc(h->names, (size_t)(h->n + 1) * sizeof(char *));
    h->fns = (LHostFn *)realloc(h->fns, (size_t)(h->n + 1) * sizeof(LHostFn));
    h->names[h->n] = strdup(name);
    h->fns[h->n] = fn;
    h->n++;
}

LHostFn lhost_find(LHost *h, const char *name)
{
    if (!h || !name)
        return NULL;
    for (int i = 0; i < h->n; i++) {
        if (strcmp(h->names[i], name) == 0)
            return h->fns[i];
    }
    return NULL;
}

void lhost_free(LHost *h)
{
    if (!h)
        return;
    for (int i = 0; i < h->n; i++)
        free(h->names[i]);
    free(h->names);
    free(h->fns);
    free(h->ud);        /* 盒里的 payload / extra 由构造方负责释放 */
    h->ud = NULL;
    free(h);
}

/* 宿主私有数据盒：payload 给内置默认宿主用，extra 给扩展方用，
 * 这样应用宿主可以在 lhost_default() 之上叠加而互不干扰。 */
void *lhost_payload(LHost *h) { return h && h->ud ? h->ud->payload : NULL; }
void *lhost_extra(LHost *h) { return h && h->ud ? h->ud->extra : NULL; }

void lhost_set_extra(LHost *h, void *extra)
{
    if (h && h->ud)
        h->ud->extra = extra;
}

/* ====================================================================== */
/* 控制流信号                                                              */
/* ====================================================================== */
typedef enum { SIG_NONE = 0, SIG_RETURN, SIG_BREAK, SIG_CONTINUE } Signal;

typedef struct {
    Signal sig;
    LVal *val;
} Flow;

static Flow flow_none(void)
{
    Flow f;
    f.sig = SIG_NONE;
    f.val = NULL;
    return f;
}

/* ====================================================================== */
/* 解释器                                                                  */
/* ====================================================================== */
struct LInterp {
    LHost *host;
    Env *global;
    void (*out)(void *ud, const char *line);
    void *out_ud;
    int depth;            /* 递归深度（上限保护） */
    /* 已求值的 AST 必须活到解释器销毁：闭包的 body 指向其中的节点 */
    NodeList *asts;
    int nasts;
    int casts;
};

#define MAX_DEPTH 360

static void interp_out(LInterp *in, const char *line)
{
    if (in->out)
        in->out(in->out_ud, line);
    else {
        fputs(line, stdout);
        fputc('\n', stdout);
    }
}

static int fail(LErr *err, const char *kind, const char *msg, int line)
{
    err->kind = kind;
    err->message = (char *)malloc(strlen(msg) + 1);
    if (err->message)
        strcpy(err->message, msg);
    err->line = line;
    return 0;
}

/* 前向声明 */
static Flow exec_block(LInterp *in, NodeList *body, Env *env, LErr *err);
static Flow exec_stmt(LInterp *in, Node *st, Env *env, LErr *err);
static LVal *eval_expr(LInterp *in, Node *n, Env *env, LErr *err);
static LVal *apply(LInterp *in, LVal *callee, LVal **args, int nargs,
                   int line, LErr *err);

/* ---------------------------------------------------------------- 内置声明 */
static LVal *b_len(LInterp *, LVal **, int, int, LErr *);
static LVal *b_text(LInterp *, LVal **, int, int, LErr *);
static LVal *b_number(LInterp *, LVal **, int, int, LErr *);
static LVal *b_norm(LInterp *, LVal **, int, int, LErr *);
static LVal *b_lower(LInterp *, LVal **, int, int, LErr *);
static LVal *b_upper(LInterp *, LVal **, int, int, LErr *);
static LVal *b_split(LInterp *, LVal **, int, int, LErr *);
static LVal *b_join(LInterp *, LVal **, int, int, LErr *);
static LVal *b_contains(LInterp *, LVal **, int, int, LErr *);
static LVal *b_keys(LInterp *, LVal **, int, int, LErr *);
static LVal *b_values(LInterp *, LVal **, int, int, LErr *);
static LVal *b_append(LInterp *, LVal **, int, int, LErr *);
static LVal *b_slice(LInterp *, LVal **, int, int, LErr *);
static LVal *b_sort(LInterp *, LVal **, int, int, LErr *);
static LVal *b_sum(LInterp *, LVal **, int, int, LErr *);
static LVal *b_setfield(LInterp *, LVal **, int, int, LErr *);
static LVal *b_json(LInterp *, LVal **, int, int, LErr *);
static LVal *b_kind(LInterp *, LVal **, int, int, LErr *);
static LVal *b_attempt(LInterp *, LVal **, int, int, LErr *);

typedef struct {
    const char *names[5];
    LBuiltinFn fn;
} BuiltinDef;

static const BuiltinDef BUILTIN_DEFS[] = {
    {{"len", "length", "size", "⟦⟧", NULL}, b_len},
    {{"text", "str", "string", "render", NULL}, b_text},
    {{"number", "num", "parse", "⌗", NULL}, b_number},
    {{"norm", "smooth", "calm", "⇢", NULL}, b_norm},
    {{"lower", "soft", "down", "⇣", NULL}, b_lower},
    {{"upper", "loud", "up", "⇡", NULL}, b_upper},
    {{"split", "cleave", "cut", "⋮", NULL}, b_split},
    {{"join", "stitch", "glue", "⧺", NULL}, b_join},
    {{"has", "contains", "holds", "∋", NULL}, b_contains},
    {{"keys", "fields", "facets", "⌸", NULL}, b_keys},
    {{"values", "contents", "beats", "⌹", NULL}, b_values},
    {{"push", "append", "add", "⤷", NULL}, b_append},
    {{"slice", "carve", "range", "⌗⌗", NULL}, b_slice},
    {{"sort", "order", "rank", "⇅", NULL}, b_sort},
    {{"sum", "total", "tally", "Σ", NULL}, b_sum},
    {{"assoc", "setfield", "with", "⌸⌸", NULL}, b_setfield},
    {{"json", "freeze", "serial", "⌘", NULL}, b_json},
    {{"kind", "typeof", "type", NULL, NULL}, b_kind},
    {{"attempt", "try", "capture", NULL, NULL}, b_attempt},
    {{NULL, NULL, NULL, NULL, NULL}, NULL},
};

const char **builtin_names(int *count)
{
    static const char *names[128];
    int n = 0;
    for (int i = 0; BUILTIN_DEFS[i].fn; i++) {
        for (int k = 0; BUILTIN_DEFS[i].names[k]; k++)
            names[n++] = BUILTIN_DEFS[i].names[k];
    }
    names[n] = NULL;
    if (count)
        *count = n;
    return names;
}

static LBuiltinFn builtin_lookup(const char *name)
{
    if (!name)
        return NULL;
    for (int i = 0; BUILTIN_DEFS[i].fn; i++) {
        for (int k = 0; BUILTIN_DEFS[i].names[k]; k++) {
            if (strcmp(BUILTIN_DEFS[i].names[k], name) == 0)
                return BUILTIN_DEFS[i].fn;
        }
    }
    return NULL;
}

/* ---------------------------------------------------------------- 解释器生命周期 */
LInterp *interp_new(LHost *host)
{
    LInterp *in = (LInterp *)calloc(1, sizeof(LInterp));
    if (!in) {
        fprintf(stderr, "lumen_c: out of memory (interp)\n");
        exit(70);
    }
    in->host = host;
    in->global = env_new(NULL);
    /* 继承宿主的默认日志出口（这样 lang.eval 派生解释器的 print 不会漏到 stdout） */
    if (host && host->out) {
        in->out = host->out;
        in->out_ud = host->out_ud;
    }
    return in;
}

void interp_set_out(LInterp *in, void (*sink)(void *ud, const char *line),
                    void *ud)
{
    in->out = sink;
    in->out_ud = ud;
}

void interp_free(LInterp *in)
{
    if (!in)
        return;
    for (int i = 0; i < in->nasts; i++) {
        if (in->asts[i].items) {
            for (int k = 0; k < in->asts[i].len; k++)
                node_free(in->asts[i].items[k]);
            free(in->asts[i].items);
        }
    }
    free(in->asts);
    if (in->global && --in->global->refs <= 0)
        env_free(in->global);
    free(in);
}

/* 把一棵 AST 挂到解释器上，返回它（解释器销毁时统一 free） */
static void interp_hold_ast(LInterp *in, Node *prog)
{
    if (in->nasts == in->casts) {
        int cap = in->casts ? in->casts * 2 : 4;
        NodeList *ni = (NodeList *)realloc(in->asts,
                                           (size_t)cap * sizeof(NodeList));
        if (!ni) {
            node_free(prog);
            return;
        }
        in->asts = ni;
        in->casts = cap;
    }
    memset(&in->asts[in->nasts], 0, sizeof(NodeList));
    in->asts[in->nasts].items = NULL;
    /* 借用一个单节点列表来承载指针 */
    in->asts[in->nasts].len = 0;
    in->nasts++;
    /* 用 items 数组存指针 */
    NodeList *slot = &in->asts[in->nasts - 1];
    slot->items = (Node **)malloc(sizeof(Node *));
    if (slot->items) {
        slot->items[0] = prog;
        slot->len = 1;
        slot->cap = 1;
    } else {
        node_free(prog);
        in->nasts--;
    }
}

/* ---------------------------------------------------------------- 数值运算 */
static int64_t trunc_div(int64_t a, int64_t b)
{
    return a / b;   /* C99 的整数除法就是向零截断 */
}

static LVal *norm_val(LVal *v)
{
    if (v && v->kind == L_FLOAT)
        return num_normalize_double(v->u.d);
    return v;
}

static LVal *arith(const char *op, LVal *a, LVal *b, int line, LErr *err)
{
    if (!lval_is_num(a) || !lval_is_num(b)) {
        char msg[160];
        snprintf(msg, sizeof(msg), "type-error: %s %s %s", lval_kind_name(a),
                 op, lval_kind_name(b));
        fail(err, "type", msg, line);
        return NULL;
    }
    int both_int = (a->kind == L_INT && b->kind == L_INT);
    if (strcmp(op, "/") == 0) {
        if (lval_as_double(b) == 0.0) {
            fail(err, "runtime", "divide-by-zero", line);
            return NULL;
        }
        if (both_int) {
            int64_t x = a->u.i, y = b->u.i;
            if (x % y == 0)
                return lval_int(x / y);
        }
        double d = lval_as_double(a) / lval_as_double(b);
        return num_normalize_double(d);
    }
    if (strcmp(op, "%") == 0) {
        if (lval_as_double(b) == 0.0) {
            fail(err, "runtime", "divide-by-zero", line);
            return NULL;
        }
        if (both_int) {
            int64_t x = a->u.i, y = b->u.i;
            int64_t r = x - trunc_div(x, y) * y;
            return lval_int(r);
        }
        double d = fmod(lval_as_double(a), lval_as_double(b));
        return num_normalize_double(d);
    }
    if (strcmp(op, "**") == 0) {
        double r = pow(lval_as_double(a), lval_as_double(b));
        return num_normalize_double(r);
    }
    if (both_int) {
        int64_t x = a->u.i, y = b->u.i, r;
        if (strcmp(op, "+") == 0)
            r = x + y;
        else if (strcmp(op, "-") == 0)
            r = x - y;
        else if (strcmp(op, "*") == 0)
            r = x * y;
        else {
            fail(err, "runtime", "unknown operator", line);
            return NULL;
        }
        if (llabs(r) <= 9007199254740992LL)
            return lval_int(r);
        return num_normalize_double((double)r);
    }
    double x = lval_as_double(a), y = lval_as_double(b), r;
    if (strcmp(op, "+") == 0)
        r = x + y;
    else if (strcmp(op, "-") == 0)
        r = x - y;
    else if (strcmp(op, "*") == 0)
        r = x * y;
    else {
        fail(err, "runtime", "unknown operator", line);
        return NULL;
    }
    return num_normalize_double(r);
}

static int cmp_strings(const char *a, const char *b)
{
    /* 按 Unicode 码点比较（与 Python 的字符串比较一致） */
    const unsigned char *pa = (const unsigned char *)a;
    const unsigned char *pb = (const unsigned char *)b;
    while (*pa && *pb) {
        /* 解码一个码点 */
        uint32_t ca = 0, cb = 0;
        int la = 1, lb = 1;
        if (*pa < 0x80) { ca = *pa; }
        else if ((*pa & 0xE0) == 0xC0) { ca = *pa & 0x1F; la = 2; }
        else if ((*pa & 0xF0) == 0xE0) { ca = *pa & 0x0F; la = 3; }
        else { ca = *pa & 0x07; la = 4; }
        for (int i = 1; i < la && pa[i]; i++)
            ca = (ca << 6) | (pa[i] & 0x3F);
        if (*pb < 0x80) { cb = *pb; }
        else if ((*pb & 0xE0) == 0xC0) { cb = *pb & 0x1F; lb = 2; }
        else if ((*pb & 0xF0) == 0xE0) { cb = *pb & 0x0F; lb = 3; }
        else { cb = *pb & 0x07; lb = 4; }
        for (int i = 1; i < lb && pb[i]; i++)
            cb = (cb << 6) | (pb[i] & 0x3F);
        if (ca != cb)
            return ca < cb ? -1 : 1;
        pa += la;
        pb += lb;
    }
    if (*pa == 0 && *pb == 0)
        return 0;
    return *pa == 0 ? -1 : 1;
}

static int cmp_values(LVal *a, LVal *b, int line, LErr *err, int *out)
{
    if (lval_is_num(a) && lval_is_num(b)) {
        double x = lval_as_double(a), y = lval_as_double(b);
        *out = (x < y) ? -1 : (x > y) ? 1 : 0;
        return 1;
    }
    if (a->kind == L_STR && b->kind == L_STR) {
        *out = cmp_strings(a->u.s->data, b->u.s->data);
        return 1;
    }
    char msg[160];
    snprintf(msg, sizeof(msg), "type-error: cannot compare %s with %s",
             lval_kind_name(a), lval_kind_name(b));
    fail(err, "type", msg, line);
    return 0;
}

/* ---------------------------------------------------------------- 后缀访问 */
static LVal *get_field(LVal *obj, const char *name)
{
    if (!obj || obj->kind == L_NIL)
        return lval_retain(lval_nil());
    if (obj->kind != L_REC)
        return NULL;
    LVal *v = lrec_get(obj, name);
    if (!v)
        return lval_retain(lval_nil());
    return lval_retain(v);
}

/* 索引：列表/字符串支持负下标；越界 → nil；记录要求字符串键 */
static LVal *get_index(LVal *obj, LVal *idx, int line, LErr *err)
{
    if (!obj || obj->kind == L_NIL)
        return lval_retain(lval_nil());
    if (obj->kind == L_LIST) {
        if (!lval_is_num(idx)) {
            fail(err, "type", "type-error: list index must be number", line);
            return NULL;
        }
        int64_t i = lval_as_int(idx);
        LVal *v = llist_get(obj, i);
        if (!v)
            return lval_retain(lval_nil());
        return lval_retain(v);
    }
    if (obj->kind == L_STR) {
        if (!lval_is_num(idx)) {
            fail(err, "type", "type-error: string index must be number", line);
            return NULL;
        }
        uint32_t n = str_utf8_len(obj->u.s->data, obj->u.s->len);
        int64_t i = lval_as_int(idx);
        if (i < 0)
            i += (int64_t)n;
        if (i < 0 || i >= (int64_t)n)
            return lval_retain(lval_nil());
        uint32_t len = 0;
        char *s = str_utf8_slice(obj->u.s->data, obj->u.s->len,
                                 (uint32_t)i, (uint32_t)i + 1, &len);
        LVal *v = lval_str_take(s, len);
        return v;
    }
    if (obj->kind == L_REC) {
        if (idx->kind != L_STR) {
            fail(err, "type", "type-error: record key must be string", line);
            return NULL;
        }
        LVal *v = lrec_get(obj, idx->u.s->data);
        if (!v)
            return lval_retain(lval_nil());
        return lval_retain(v);
    }
    char msg[160];
    snprintf(msg, sizeof(msg), "type-error: cannot index %s",
             lval_kind_name(obj));
    fail(err, "type", msg, line);
    return NULL;
}

/* ---------------------------------------------------------------- 调用 */
static LVal *call_host(LInterp *in, const char *name, LVal **args, int nargs,
                       int line, LErr *err)
{
    LHostFn fn = lhost_find(in->host, name);
    if (!fn) {
        char msg[256];
        snprintf(msg, sizeof(msg), "unknown-host: %s", name);
        fail(err, "host", msg, line);
        return NULL;
    }
    for (int i = 0; i < nargs; i++) {
        if (args[i]->kind == L_FUNC || args[i]->kind == L_BUILTIN) {
            fail(err, "host", "host: function argument not allowed", line);
            return NULL;
        }
        LVal *plain = lval_deep_copy(args[i]);
        lval_release(args[i]);
        args[i] = plain;
    }
    LVal *res = fn(in->host, args, nargs, err, line);
    if (!res) {
        if (!err->kind)
            fail(err, "host", "host-error", line);
        return NULL;
    }
    if (res->kind == L_FUNC || res->kind == L_BUILTIN) {
        lval_release(res);
        fail(err, "host", "host: function return not allowed", line);
        return NULL;
    }
    return res;
}

static LVal *apply(LInterp *in, LVal *callee, LVal **args, int nargs,
                   int line, LErr *err)
{
    if (!callee) {
        fail(err, "type", "type-error: not-callable: void", line);
        return NULL;
    }
    if (callee->kind == L_BUILTIN) {
        return callee->u.bi->fn(in, args, nargs, line, err);
    }
    if (callee->kind != L_FUNC) {
        char msg[160];
        snprintf(msg, sizeof(msg), "type-error: not-callable: %s",
                 lval_kind_name(callee));
        fail(err, "type", msg, line);
        return NULL;
    }
    LClosure *c = callee->u.c;
    if (nargs != c->nparams) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "arity: %s expects %d arguments, got %d",
                 c->name ? c->name : "<lambda>", c->nparams, nargs);
        fail(err, "type", msg, line);
        return NULL;
    }
    if (in->depth >= MAX_DEPTH) {
        fail(err, "runtime", "recursion-depth-exceeded", line);
        return NULL;
    }
    in->depth++;
    Env *env = env_new(c->env);
    for (int i = 0; i < nargs; i++)
        env_define(env, c->params[i], args[i]);
    Flow f = exec_block(in, c->body, env, err);
    in->depth--;
    LVal *result = NULL;
    if (err->kind) {
        if (env && --env->refs <= 0)
            env_free(env);
        return NULL;
    }
    if (f.sig == SIG_RETURN)
        result = f.val ? f.val : lval_retain(lval_nil());
    else if (f.sig == SIG_BREAK || f.sig == SIG_CONTINUE) {
        fail(err, "runtime", "break/continue outside loop", line);
    } else {
        result = lval_retain(lval_nil());
    }
    if (env && --env->refs <= 0)
        env_free(env);
    return result;
}

/* ---------------------------------------------------------------- 表达式 */
static LVal *eval_call(LInterp *in, Node *n, Env *env, LErr *err);

static LVal *eval_expr(LInterp *in, Node *n, Env *env, LErr *err)
{
    if (!n) {
        fail(err, "runtime", "bad-ast", 0);
        return NULL;
    }
    int line = n->line;
    switch (n->kind) {
    case N_NUMBER:
        return lval_retain(n->value);
    case N_STR:
        return lval_str(n->strv ? n->strv : "");
    case N_BOOL:
        return lval_retain(n->value);
    case N_NIL:
        return lval_retain(lval_nil());
    case N_NAME: {
        LVal *v = env_get(env, n->name);
        if (v)
            return lval_retain(v);
        LBuiltinFn fn = builtin_lookup(n->name);
        if (fn)
            return lval_builtin(n->name, fn);
        char msg[256];
        snprintf(msg, sizeof(msg), "undefined: %s", n->name);
        fail(err, "name", msg, line);
        return NULL;
    }
    case N_LIST: {
        LVal *lst = lval_list((uint32_t)(n->list.len ? n->list.len : 4));
        for (int i = 0; i < n->list.len; i++) {
            LVal *v = eval_expr(in, n->list.items[i], env, err);
            if (!v) {
                lval_release(lst);
                return NULL;
            }
            llist_push(lst, v);
            lval_release(v);
        }
        return lst;
    }
    case N_RECORD: {
        LVal *rec = lval_rec((uint32_t)(n->entries.len ? n->entries.len : 4));
        for (int i = 0; i < n->entries.len; i++) {
            LVal *v = eval_expr(in, n->entries.items[i].val, env, err);
            if (!v) {
                lval_release(rec);
                return NULL;
            }
            lrec_set(rec, n->entries.items[i].key, v);
            lval_release(v);
        }
        return rec;
    }
    case N_LAMBDA: {
        LClosure *c = closure_new("<lambda>", n->params, n->nparams,
                                  &n->list, env);
        return lval_func(c);
    }
    case N_FIELD: {
        LVal *obj = eval_expr(in, n->a, env, err);
        if (!obj)
            return NULL;
        LVal *v = get_field(obj, n->name);
        lval_release(obj);
        if (!v) {
            char msg[160];
            snprintf(msg, sizeof(msg),
                     "type-error: cannot read field %s", n->name);
            fail(err, "type", msg, line);
            return NULL;
        }
        return v;
    }
    case N_INDEX: {
        LVal *obj = eval_expr(in, n->a, env, err);
        if (!obj)
            return NULL;
        LVal *idx = eval_expr(in, n->b, env, err);
        if (!idx) {
            lval_release(obj);
            return NULL;
        }
        LVal *v = get_index(obj, idx, line, err);
        lval_release(obj);
        lval_release(idx);
        return v;
    }
    case N_UNARY: {
        LVal *v = eval_expr(in, n->a, env, err);
        if (!v)
            return NULL;
        if (strcmp(n->name, "-") == 0) {
            if (!lval_is_num(v)) {
                lval_release(v);
                fail(err, "type", "type-error: unary - expects number", line);
                return NULL;
            }
            LVal *r;
            if (v->kind == L_INT)
                r = lval_int(-v->u.i);
            else
                r = num_normalize_double(-v->u.d);
            lval_release(v);
            return r;
        }
        int t = lval_truthy(v);
        lval_release(v);
        return lval_bool(!t);
    }
    case N_LOGICAL: {
        LVal *l = eval_expr(in, n->a, env, err);
        if (!l)
            return NULL;
        int t = lval_truthy(l);
        lval_release(l);
        if (strcmp(n->name, "and") == 0) {
            if (!t)
                return lval_bool(0);
            LVal *r = eval_expr(in, n->b, env, err);
            if (!r)
                return NULL;
            int rt = lval_truthy(r);
            lval_release(r);
            return lval_bool(rt);
        }
        if (t)
            return lval_bool(1);
        LVal *r = eval_expr(in, n->b, env, err);
        if (!r)
            return NULL;
        int rt = lval_truthy(r);
        lval_release(r);
        return lval_bool(rt);
    }
    case N_BINARY: {
        LVal *l = eval_expr(in, n->a, env, err);
        if (!l)
            return NULL;
        LVal *r = eval_expr(in, n->b, env, err);
        if (!r) {
            lval_release(l);
            return NULL;
        }
        LVal *out = NULL;
        const char *op = n->name;
        if (strcmp(op, "==") == 0)
            out = lval_bool(lval_deep_eq(l, r));
        else if (strcmp(op, "!=") == 0)
            out = lval_bool(!lval_deep_eq(l, r));
        else if (strcmp(op, "+") == 0) {
            if (l->kind == L_STR && r->kind == L_STR) {
                SBuf sb;
                sb_init_buf(&sb);
                sb_putn(&sb, l->u.s->data, l->u.s->len);
                sb_putn(&sb, r->u.s->data, r->u.s->len);
                out = lval_str_take(sb.buf, (uint32_t)sb.len);
                sb.buf = NULL;
                sb_free(&sb);
            } else if (l->kind == L_LIST && r->kind == L_LIST) {
                out = lval_list(l->u.l->len + r->u.l->len);
                for (uint32_t i = 0; i < l->u.l->len; i++)
                    llist_push(out, l->u.l->items[i]);
                for (uint32_t i = 0; i < r->u.l->len; i++)
                    llist_push(out, r->u.l->items[i]);
            } else {
                out = arith("+", l, r, line, err);
            }
        } else if (strcmp(op, "-") == 0 || strcmp(op, "*") == 0 ||
                   strcmp(op, "/") == 0 || strcmp(op, "%") == 0 ||
                   strcmp(op, "**") == 0) {
            out = arith(op, l, r, line, err);
        } else {
            int c = 0;
            if (cmp_values(l, r, line, err, &c)) {
                if (strcmp(op, "<") == 0)
                    out = lval_bool(c < 0);
                else if (strcmp(op, "<=") == 0)
                    out = lval_bool(c <= 0);
                else if (strcmp(op, ">") == 0)
                    out = lval_bool(c > 0);
                else if (strcmp(op, ">=") == 0)
                    out = lval_bool(c >= 0);
                else {
                    char msg[128];
                    snprintf(msg, sizeof(msg), "unknown operator: %s", op);
                    fail(err, "runtime", msg, line);
                }
            }
        }
        lval_release(l);
        lval_release(r);
        return out;
    }
    case N_HOSTCALL: {
        LVal **args = NULL;
        int nargs = n->list.len;
        if (nargs > 0)
            args = (LVal **)calloc((size_t)nargs, sizeof(LVal *));
        for (int i = 0; i < nargs; i++) {
            args[i] = eval_expr(in, n->list.items[i], env, err);
            if (!args[i]) {
                for (int k = 0; k < i; k++)
                    lval_release(args[k]);
                free(args);
                return NULL;
            }
        }
        LVal *res = call_host(in, n->name, args, nargs, n->line, err);
        for (int i = 0; i < nargs; i++)
            lval_release(args[i]);
        free(args);
        return res;
    }
    case N_CALL:
        return eval_call(in, n, env, err);
    default:
        fail(err, "runtime", "unknown expression", line);
        return NULL;
    }
}

/* 把 a.b.c 形式的 callee 压平成点号名（宿主方法名判定用） */
static char *flatten_name(Node *n)
{
    if (!n)
        return NULL;
    if (n->kind == N_NAME)
        return strdup(n->name);
    if (n->kind == N_FIELD) {
        char *base = flatten_name(n->a);
        if (!base)
            return NULL;
        size_t need = strlen(base) + strlen(n->name) + 2;
        char *out = (char *)malloc(need);
        if (!out) {
            free(base);
            return NULL;
        }
        snprintf(out, need, "%s.%s", base, n->name);
        free(base);
        return out;
    }
    return NULL;
}

static LVal *eval_call(LInterp *in, Node *n, Env *env, LErr *err)
{
    int line = n->line;
    char *dotted = flatten_name(n->a);
    if (dotted && strchr(dotted, '.')) {
        char root[128];
        const char *dot = strchr(dotted, '.');
        size_t rl = (size_t)(dot - dotted);
        if (rl >= sizeof(root))
            rl = sizeof(root) - 1;
        memcpy(root, dotted, rl);
        root[rl] = '\0';
        if (lhost_find(in->host, dotted) && !env_has(env, root)) {
            int nargs = n->list.len;
            LVal **args = NULL;
            if (nargs > 0)
                args = (LVal **)calloc((size_t)nargs, sizeof(LVal *));
            for (int i = 0; i < nargs; i++) {
                args[i] = eval_expr(in, n->list.items[i], env, err);
                if (!args[i]) {
                    for (int k = 0; k < i; k++)
                        lval_release(args[k]);
                    free(args);
                    free(dotted);
                    return NULL;
                }
            }
            LVal *res = call_host(in, dotted, args, nargs, line, err);
            for (int i = 0; i < nargs; i++)
                lval_release(args[i]);
            free(args);
            free(dotted);
            return res;
        }
    }
    free(dotted);

    LVal *callee = eval_expr(in, n->a, env, err);
    if (!callee)
        return NULL;
    int nargs = n->list.len;
    LVal **args = NULL;
    if (nargs > 0)
        args = (LVal **)calloc((size_t)nargs, sizeof(LVal *));
    for (int i = 0; i < nargs; i++) {
        args[i] = eval_expr(in, n->list.items[i], env, err);
        if (!args[i]) {
            for (int k = 0; k < i; k++)
                lval_release(args[k]);
            free(args);
            lval_release(callee);
            return NULL;
        }
    }
    LVal *res = apply(in, callee, args, nargs, line, err);
    for (int i = 0; i < nargs; i++)
        lval_release(args[i]);
    free(args);
    lval_release(callee);
    return res;
}

/* ---------------------------------------------------------------- 语句 */
static Flow exec_block(LInterp *in, NodeList *body, Env *env, LErr *err)
{
    Flow last = flow_none();
    for (int i = 0; i < body->len; i++) {
        Flow f = exec_stmt(in, body->items[i], env, err);
        if (err->kind) {
            if (last.val)
                lval_release(last.val);
            return flow_none();
        }
        if (f.sig != SIG_NONE)
            return f;
        if (last.val)
            lval_release(last.val);
        last = f;
    }
    return last;
}

static Flow exec_stmt(LInterp *in, Node *st, Env *env, LErr *err)
{
    Flow none = flow_none();
    switch (st->kind) {
    case N_EMPTY:
        return none;
    case N_BIND: {
        LVal *v = eval_expr(in, st->a, env, err);
        if (!v)
            return none;
        env_define(env, st->name, v);
        lval_release(v);
        return none;
    }
    case N_REASSIGN: {
        LVal *v = eval_expr(in, st->a, env, err);
        if (!v)
            return none;
        if (!env_assign(env, st->name, v)) {
            char msg[256];
            snprintf(msg, sizeof(msg), "undefined: %s", st->name);
            fail(err, "name", msg, st->line);
            lval_release(v);
            return none;
        }
        lval_release(v);
        return none;
    }
    case N_PRINT: {
        LVal *v = eval_expr(in, st->a, env, err);
        if (!v)
            return none;
        char *t = lval_text(v);
        interp_out(in, t ? t : "");
        free(t);
        lval_release(v);
        return none;
    }
    case N_EXPRSTMT: {
        LVal *v = eval_expr(in, st->a, env, err);
        if (!v)
            return none;
        Flow f;
        f.sig = SIG_NONE;
        f.val = v;
        return f;
    }
    case N_FUNCDEF: {
        LClosure *c = closure_new(st->name, st->params, st->nparams,
                                  &st->list, env);
        LVal *fn = lval_func(c);
        env_define(env, st->name, fn);
        lval_release(fn);
        return none;
    }
    case N_RETURN: {
        LVal *v = eval_expr(in, st->a, env, err);
        if (!v)
            return none;
        Flow f;
        f.sig = SIG_RETURN;
        f.val = v;
        return f;
    }
    case N_BREAK: {
        Flow f;
        f.sig = SIG_BREAK;
        f.val = NULL;
        return f;
    }
    case N_CONTINUE: {
        Flow f;
        f.sig = SIG_CONTINUE;
        f.val = NULL;
        return f;
    }
    case N_IF: {
        for (int i = 0; i < st->branches.len; i++) {
            LVal *c = eval_expr(in, st->branches.items[i].cond, env, err);
            if (!c)
                return none;
            int t = lval_truthy(c);
            lval_release(c);
            if (t) {
                Env *scope = env_new(env);
                Flow f = exec_block(in, &st->branches.items[i].body->list,
                                    scope, err);
                if (--scope->refs <= 0)
                    env_free(scope);
                return f;
            }
        }
        if (st->a) {
            Env *scope = env_new(env);
            Flow f = exec_block(in, &st->a->list, scope, err);
            if (--scope->refs <= 0)
                env_free(scope);
            return f;
        }
        return none;
    }
    case N_WHILE: {
        for (;;) {
            LVal *c = eval_expr(in, st->a, env, err);
            if (!c)
                return none;
            int t = lval_truthy(c);
            lval_release(c);
            if (!t)
                break;
            Env *scope = env_new(env);
            Flow f = exec_block(in, &st->list, scope, err);
            if (--scope->refs <= 0)
                env_free(scope);
            if (err->kind)
                return none;
            if (f.sig == SIG_BREAK)
                break;
            if (f.sig == SIG_RETURN)
                return f;
            /* continue → 下一轮 */
        }
        return none;
    }
    case N_EACH: {
        LVal *it = eval_expr(in, st->a, env, err);
        if (!it)
            return none;
        uint32_t n = 0;
        if (it->kind == L_LIST)
            n = it->u.l->len;
        else if (it->kind == L_REC)
            n = it->u.r->len;
        else if (it->kind == L_STR)
            n = str_utf8_len(it->u.s->data, it->u.s->len);
        else {
            char msg[160];
            snprintf(msg, sizeof(msg), "type-error: cannot iterate %s",
                     lval_kind_name(it));
            fail(err, "type", msg, st->line);
            lval_release(it);
            return none;
        }
        for (uint32_t i = 0; i < n; i++) {
            LVal *item = NULL;
            if (it->kind == L_LIST)
                item = lval_retain(it->u.l->items[i]);
            else if (it->kind == L_REC)
                item = lval_str(it->u.r->ent[i].key);
            else {
                uint32_t len = 0;
                char *s = str_utf8_slice(it->u.s->data, it->u.s->len, i, i + 1,
                                         &len);
                item = lval_str_take(s, len);
            }
            Env *scope = env_new(env);
            env_define(scope, st->name, item);
            lval_release(item);
            Flow f = exec_block(in, &st->list, scope, err);
            if (--scope->refs <= 0)
                env_free(scope);
            if (err->kind) {
                lval_release(it);
                return none;
            }
            if (f.sig == SIG_BREAK)
                break;
            if (f.sig == SIG_RETURN) {
                lval_release(it);
                return f;
            }
        }
        lval_release(it);
        return none;
    }
    default:
        fail(err, "runtime", "unknown statement", st->line);
        return none;
    }
}

/* ---------------------------------------------------------------- 顶层 */
int interp_eval(LInterp *in, const char *src, uint32_t nbytes,
                const char *module_name, LVal **out, LErr *err)
{
    (void)module_name;
    Node *prog = parse_source(src, nbytes, err);
    if (!prog)
        return 0;
    interp_hold_ast(in, prog);
    LVal *last_ret = NULL;
    LVal *last_expr = NULL;
    for (int i = 0; i < prog->list.len; i++) {
        Node *st = prog->list.items[i];
        Flow f = exec_stmt(in, st, in->global, err);
        if (err->kind) {
            if (last_ret)
                lval_release(last_ret);
            if (last_expr)
                lval_release(last_expr);
            return 0;
        }
        if (f.sig == SIG_RETURN) {
            if (last_ret)
                lval_release(last_ret);
            last_ret = f.val;
            continue;
        }
        if (f.sig == SIG_BREAK || f.sig == SIG_CONTINUE) {
            if (last_ret)
                lval_release(last_ret);
            if (last_expr)
                lval_release(last_expr);
            fail(err, "runtime", "break outside loop", st->line);
            return 0;
        }
        if (st->kind == N_EXPRSTMT) {
            if (last_expr)
                lval_release(last_expr);
            last_expr = f.val;
        } else if (f.val) {
            lval_release(f.val);
        }
    }
    if (last_ret) {
        if (last_expr)
            lval_release(last_expr);
        *out = last_ret;
        return 1;
    }
    if (last_expr) {
        *out = last_expr;
        return 1;
    }
    *out = lval_retain(lval_nil());
    return 1;
}

/* 直接调宿主函数（给 C 端测试/工具用；语言里只能用反引号语法） */
int interp_call_host(LInterp *in, const char *name, LVal **args, int nargs,
                     LVal **out, LErr *err)
{
    LVal *res = call_host(in, name, args, nargs, 0, err);
    if (!res)
        return 0;
    *out = res;
    return 1;
}

int interp_call(LInterp *in, const char *name, LVal **args, int nargs,
                LVal **out, LErr *err)
{
    LVal *fn = env_get(in->global, name);
    if (!fn) {
        LBuiltinFn bf = builtin_lookup(name);
        if (!bf) {
            char msg[256];
            snprintf(msg, sizeof(msg), "undefined: %s", name);
            fail(err, "name", msg, 0);
            return 0;
        }
        fn = lval_builtin(name, bf);
        LVal *res = apply(in, fn, args, nargs, 0, err);
        lval_release(fn);
        if (!res)
            return 0;
        *out = res;
        return 1;
    }
    LVal *res = apply(in, fn, args, nargs, 0, err);
    if (!res)
        return 0;
    *out = res;
    return 1;
}

/* ====================================================================== */
/* 内置实现                                                                */
/* ====================================================================== */
static int arity(LErr *err, const char *name, int nargs, int want, int line)
{
    if (nargs != want) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "arity: %s expects %d arguments, got %d", name, want, nargs);
        fail(err, "type", msg, line);
        return 0;
    }
    return 1;
}

static LVal *b_len(LInterp *in, LVal **args, int nargs, int line, LErr *err)
{
    if (!arity(err, "len", nargs, 1, line))
        return NULL;
    LVal *v = args[0];
    if (v->kind == L_STR)
        return lval_int((int64_t)str_utf8_len(v->u.s->data, v->u.s->len));
    if (v->kind == L_LIST)
        return lval_int(v->u.l->len);
    if (v->kind == L_REC)
        return lval_int(v->u.r->len);
    char msg[160];
    snprintf(msg, sizeof(msg),
             "type-error: len expects string/list/record, got %s",
             lval_kind_name(v));
    fail(err, "type", msg, line);
    return NULL;
}

static LVal *b_text(LInterp *in, LVal **args, int nargs, int line, LErr *err)
{
    if (!arity(err, "text", nargs, 1, line))
        return NULL;
    char *t = lval_text(args[0]);
    LVal *v = lval_str(t ? t : "");
    free(t);
    return v;
}

static LVal *b_number(LInterp *in, LVal **args, int nargs, int line, LErr *err)
{
    if (!arity(err, "number", nargs, 1, line))
        return NULL;
    LVal *v = args[0];
    if (lval_is_num(v))
        return lval_retain(v);
    if (v->kind == L_STR) {
        const char *t = v->u.s->data;
        while (*t == ' ' || *t == '\t' || *t == '\n' || *t == '\r')
            t++;
        const char *end = t + strlen(t);
        while (end > t && (end[-1] == ' ' || end[-1] == '\t' ||
                           end[-1] == '\n' || end[-1] == '\r'))
            end--;
        if (t == end) {
            char msg[256];
            snprintf(msg, sizeof(msg), "not-a-number: %s", v->u.s->data);
            fail(err, "type", msg, line);
            return NULL;
        }
        char buf[128];
        size_t n = (size_t)(end - t);
        if (n >= sizeof(buf))
            n = sizeof(buf) - 1;
        memcpy(buf, t, n);
        buf[n] = '\0';
        char *stop = NULL;
        double d = strtod(buf, &stop);
        if (stop == buf || (stop && *stop != '\0')) {
            char msg[256];
            snprintf(msg, sizeof(msg), "not-a-number: %s", v->u.s->data);
            fail(err, "type", msg, line);
            return NULL;
        }
        if (!isfinite(d)) {
            char msg[256];
            snprintf(msg, sizeof(msg), "not-a-number: %s", v->u.s->data);
            fail(err, "type", msg, line);
            return NULL;
        }
        /* 整数字面量保持 int（"12" → 12 而不是 12.0 的 float） */
        if (!strchr(buf, '.') && !strchr(buf, 'e') && !strchr(buf, 'E')) {
            return lval_int((int64_t)d);
        }
        return num_normalize_double(d);
    }
    char msg[160];
    snprintf(msg, sizeof(msg), "not-a-number: %s", lval_kind_name(v));
    fail(err, "type", msg, line);
    return NULL;
}

static LVal *b_norm(LInterp *in, LVal **args, int nargs, int line, LErr *err)
{
    if (!arity(err, "norm", nargs, 1, line))
        return NULL;
    LVal *v = args[0];
    if (lval_is_num(v))
        return num_normalize_double(lval_as_double(v));
    if (v->kind == L_STR) {
        char buf[128];
        snprintf(buf, sizeof(buf), "%s", v->u.s->data);
        char *stop = NULL;
        double d = strtod(buf, &stop);
        if (stop != buf && stop && *stop == '\0')
            return num_normalize_double(d);
    }
    return lval_retain(v);
}

/* lower 的实现见下方 case_convert（定义在 upper 之前声明） */
static LVal *case_convert(LVal *v, int upper);

static LVal *b_lower(LInterp *in, LVal **args, int nargs, int line, LErr *err)
{
    if (!arity(err, "lower", nargs, 1, line))
        return NULL;
    if (args[0]->kind != L_STR) {
        fail(err, "type", "type-error: lower expects string", line);
        return NULL;
    }
    return case_convert(args[0], 0);
}

/* 常用拉丁字母的大小写映射（覆盖 é→É 这类，Python 的 upper 是全 Unicode） */
static uint32_t up_map(uint32_t cp)
{
    if (cp >= 'a' && cp <= 'z')
        return cp - 32;
    if (cp >= 0xE0 && cp <= 0xFE && cp != 0xF7)
        return cp - 32;
    if (cp == 0xFF)
        return 0x178;
    if (cp >= 0x100 && cp <= 0x17F) {
        if ((cp % 2) == 1 && cp != 0x131 && cp != 0x138 && cp != 0x149 &&
            cp != 0x17F)
            return cp - 1;
    }
    return cp;
}

static uint32_t low_map(uint32_t cp)
{
    if (cp >= 'A' && cp <= 'Z')
        return cp + 32;
    if (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7)
        return cp + 32;
    if (cp == 0x178)
        return 0xFF;
    if (cp >= 0x100 && cp <= 0x17F) {
        if ((cp % 2) == 0 && cp != 0x130 && cp != 0x138 && cp != 0x149 &&
            cp != 0x17D)
            return cp + 1;
    }
    return cp;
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

/* 把 UTF-8 字符串按 cp 映射重写 */
static LVal *case_convert(LVal *v, int upper)
{
    const unsigned char *p = (const unsigned char *)v->u.s->data;
    uint32_t n = v->u.s->len;
    SBuf sb;
    sb_init_buf(&sb);
    uint32_t i = 0;
    while (i < n) {
        uint32_t cp = 0;
        int len = 1;
        unsigned char c = p[i];
        if (c < 0x80) { cp = c; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; len = 2; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; len = 3; }
        else { cp = c & 0x07; len = 4; }
        for (int k = 1; k < len && i + (uint32_t)k < n; k++)
            cp = (cp << 6) | (p[i + (uint32_t)k] & 0x3F);
        i += (uint32_t)len;
        put_utf8(&sb, upper ? up_map(cp) : low_map(cp));
    }
    LVal *out = lval_str_take(sb.buf, (uint32_t)sb.len);
    sb.buf = NULL;
    sb_free(&sb);
    return out;
}

static LVal *b_upper(LInterp *in, LVal **args, int nargs, int line, LErr *err)
{
    if (!arity(err, "upper", nargs, 1, line))
        return NULL;
    if (args[0]->kind != L_STR) {
        fail(err, "type", "type-error: upper expects string", line);
        return NULL;
    }
    return case_convert(args[0], 1);
}

static LVal *b_split(LInterp *in, LVal **args, int nargs, int line, LErr *err)
{
    if (!arity(err, "split", nargs, 2, line))
        return NULL;
    if (args[0]->kind != L_STR || args[1]->kind != L_STR) {
        fail(err, "type", "type-error: split expects strings", line);
        return NULL;
    }
    const char *s = args[0]->u.s->data;
    const char *sep = args[1]->u.s->data;
    LVal *out = lval_list(4);
    if (sep[0] == '\0') {
        uint32_t n = str_utf8_len(s, args[0]->u.s->len);
        for (uint32_t i = 0; i < n; i++) {
            uint32_t len = 0;
            char *piece = str_utf8_slice(s, args[0]->u.s->len, i, i + 1, &len);
            LVal *v = lval_str_take(piece, len);
            llist_push(out, v);
            lval_release(v);
        }
        return out;
    }
    size_t seplen = strlen(sep);
    const char *p = s;
    for (;;) {
        const char *hit = strstr(p, sep);
        if (!hit) {
            LVal *v = lval_str(p);
            llist_push(out, v);
            lval_release(v);
            break;
        }
        LVal *v = lval_str_n(p, (uint32_t)(hit - p));
        llist_push(out, v);
        lval_release(v);
        p = hit + seplen;
    }
    return out;
}

static LVal *b_join(LInterp *in, LVal **args, int nargs, int line, LErr *err)
{
    if (!arity(err, "join", nargs, 2, line))
        return NULL;
    if (args[0]->kind != L_LIST || args[1]->kind != L_STR) {
        fail(err, "type", "type-error: join expects (list, string)", line);
        return NULL;
    }
    SBuf sb;
    sb_init_buf(&sb);
    for (uint32_t i = 0; i < args[0]->u.l->len; i++) {
        if (i)
            sb_puts(&sb, args[1]->u.s->data);
        char *t = lval_text(args[0]->u.l->items[i]);
        sb_puts(&sb, t ? t : "");
        free(t);
    }
    LVal *v = lval_str_take(sb.buf, (uint32_t)sb.len);
    sb.buf = NULL;
    sb_free(&sb);
    return v;
}

static LVal *b_contains(LInterp *in, LVal **args, int nargs, int line, LErr *err)
{
    if (!arity(err, "contains", nargs, 2, line))
        return NULL;
    LVal *hay = args[0], *needle = args[1];
    if (hay->kind == L_STR) {
        if (needle->kind != L_STR) {
            fail(err, "type", "type-error: contains(string) expects string", line);
            return NULL;
        }
        return lval_bool(strstr(hay->u.s->data, needle->u.s->data) != NULL);
    }
    if (hay->kind == L_LIST) {
        for (uint32_t i = 0; i < hay->u.l->len; i++) {
            if (lval_deep_eq(hay->u.l->items[i], needle))
                return lval_bool(1);
        }
        return lval_bool(0);
    }
    if (hay->kind == L_REC) {
        if (needle->kind != L_STR) {
            fail(err, "type", "type-error: contains(record) expects key", line);
            return NULL;
        }
        return lval_bool(lrec_get(hay, needle->u.s->data) != NULL);
    }
    fail(err, "type", "type-error: contains expects string/list/record", line);
    return NULL;
}

static LVal *b_keys(LInterp *in, LVal **args, int nargs, int line, LErr *err)
{
    if (!arity(err, "keys", nargs, 1, line))
        return NULL;
    if (args[0]->kind != L_REC) {
        fail(err, "type", "type-error: keys expects record", line);
        return NULL;
    }
    LVal *out = lval_list(args[0]->u.r->len + 1);
    for (uint32_t i = 0; i < args[0]->u.r->len; i++) {
        LVal *v = lval_str(args[0]->u.r->ent[i].key);
        llist_push(out, v);
        lval_release(v);
    }
    return out;
}

static LVal *b_values(LInterp *in, LVal **args, int nargs, int line, LErr *err)
{
    if (!arity(err, "values", nargs, 1, line))
        return NULL;
    if (args[0]->kind != L_REC) {
        fail(err, "type", "type-error: values expects record", line);
        return NULL;
    }
    LVal *out = lval_list(args[0]->u.r->len + 1);
    for (uint32_t i = 0; i < args[0]->u.r->len; i++)
        llist_push(out, args[0]->u.r->ent[i].val);
    return out;
}

static LVal *b_append(LInterp *in, LVal **args, int nargs, int line, LErr *err)
{
    if (!arity(err, "append", nargs, 2, line))
        return NULL;
    if (args[0]->kind != L_LIST) {
        fail(err, "type", "type-error: append expects list", line);
        return NULL;
    }
    LVal *out = lval_list(args[0]->u.l->len + 1);
    for (uint32_t i = 0; i < args[0]->u.l->len; i++)
        llist_push(out, args[0]->u.l->items[i]);
    llist_push(out, args[1]);
    return out;
}

static int slice_bounds(int64_t n, LVal *start, LVal *end, int64_t *out_s,
                        int64_t *out_e, int line, LErr *err)
{
    int64_t s = 0, e = n;
    if (start && start->kind != L_NIL) {
        if (!lval_is_num(start)) {
            fail(err, "type", "type-error: slice start must be number", line);
            return 0;
        }
        s = lval_as_int(start);
    }
    if (end && end->kind != L_NIL) {
        if (!lval_is_num(end)) {
            fail(err, "type", "type-error: slice end must be number or void",
                 line);
            return 0;
        }
        e = lval_as_int(end);
    }
    if (s < 0)
        s += n;
    if (e < 0)
        e += n;
    if (s < 0)
        s = 0;
    if (s > n)
        s = n;
    if (e < 0)
        e = 0;
    if (e > n)
        e = n;
    if (e < s)
        e = s;
    *out_s = s;
    *out_e = e;
    return 1;
}

static LVal *b_slice(LInterp *in, LVal **args, int nargs, int line, LErr *err)
{
    if (nargs != 2 && nargs != 3) {
        fail(err, "type", "arity: slice expects 3 arguments", line);
        return NULL;
    }
    LVal *start = args[1];
    LVal *end = nargs > 2 ? args[2] : NULL;
    if (args[0]->kind == L_STR) {
        uint32_t n = str_utf8_len(args[0]->u.s->data, args[0]->u.s->len);
        int64_t s, e;
        if (!slice_bounds((int64_t)n, start, end, &s, &e, line, err))
            return NULL;
        uint32_t len = 0;
        char *piece = str_utf8_slice(args[0]->u.s->data, args[0]->u.s->len,
                                     (uint32_t)s, (uint32_t)e, &len);
        return lval_str_take(piece, len);
    }
    if (args[0]->kind == L_LIST) {
        int64_t n = (int64_t)args[0]->u.l->len;
        int64_t s, e;
        if (!slice_bounds(n, start, end, &s, &e, line, err))
            return NULL;
        LVal *out = lval_list((uint32_t)(e - s) + 1);
        for (int64_t i = s; i < e; i++)
            llist_push(out, args[0]->u.l->items[i]);
        return out;
    }
    fail(err, "type", "type-error: slice expects string/list", line);
    return NULL;
}

static int sort_cmp(const void *pa, const void *pb, void *ud)
{
    (void)ud;
    LVal *a = *(LVal **)pa;
    LVal *b = *(LVal **)pb;
    if (lval_is_num(a) && lval_is_num(b)) {
        double x = lval_as_double(a), y = lval_as_double(b);
        return x < y ? -1 : x > y ? 1 : 0;
    }
    return cmp_strings(a->u.s->data, b->u.s->data);
}

static LVal *b_sort(LInterp *in, LVal **args, int nargs, int line, LErr *err)
{
    if (!arity(err, "sort", nargs, 1, line))
        return NULL;
    if (args[0]->kind != L_LIST) {
        fail(err, "type", "type-error: sort expects list", line);
        return NULL;
    }
    uint32_t n = args[0]->u.l->len;
    if (n == 0)
        return lval_list(1);
    int allnum = 1, allstr = 1;
    for (uint32_t i = 0; i < n; i++) {
        LVal *v = args[0]->u.l->items[i];
        if (!lval_is_num(v))
            allnum = 0;
        if (v->kind != L_STR)
            allstr = 0;
    }
    if (!allnum && !allstr) {
        fail(err, "type",
             "type-error: sort expects all numbers or all strings", line);
        return NULL;
    }
    LVal **tmp = (LVal **)calloc(n, sizeof(LVal *));
    for (uint32_t i = 0; i < n; i++)
        tmp[i] = args[0]->u.l->items[i];
    /* 插入排序（稳定，n 很小；避免 qsort_r 的平台差异） */
    for (uint32_t i = 1; i < n; i++) {
        LVal *key = tmp[i];
        int64_t j = (int64_t)i - 1;
        while (j >= 0) {
            int c;
            if (allnum) {
                double x = lval_as_double(key), y = lval_as_double(tmp[j]);
                c = x < y ? -1 : x > y ? 1 : 0;
            } else {
                c = cmp_strings(key->u.s->data, tmp[j]->u.s->data);
            }
            if (c >= 0)
                break;
            tmp[j + 1] = tmp[j];
            j--;
        }
        tmp[j + 1] = key;
    }
    LVal *out = lval_list(n);
    for (uint32_t i = 0; i < n; i++)
        llist_push(out, tmp[i]);
    free(tmp);
    return out;
}

static LVal *b_sum(LInterp *in, LVal **args, int nargs, int line, LErr *err)
{
    if (!arity(err, "sum", nargs, 1, line))
        return NULL;
    if (args[0]->kind != L_LIST) {
        fail(err, "type", "type-error: sum expects list", line);
        return NULL;
    }
    int isfloat = 0;
    double total = 0;
    for (uint32_t i = 0; i < args[0]->u.l->len; i++) {
        LVal *v = args[0]->u.l->items[i];
        if (!lval_is_num(v)) {
            char msg[160];
            snprintf(msg, sizeof(msg), "type-error: sum expects numbers, got %s",
                     lval_kind_name(v));
            fail(err, "type", msg, line);
            return NULL;
        }
        if (v->kind == L_FLOAT)
            isfloat = 1;
        total += lval_as_double(v);
    }
    if (isfloat)
        return num_normalize_double(total);
    return lval_int((int64_t)total);
}

static LVal *b_setfield(LInterp *in, LVal **args, int nargs, int line,
                        LErr *err)
{
    if (!arity(err, "setfield", nargs, 3, line))
        return NULL;
    if (args[0]->kind != L_REC || args[1]->kind != L_STR) {
        fail(err, "type", "type-error: setfield expects (record, string, any)",
             line);
        return NULL;
    }
    LVal *out = lval_rec(args[0]->u.r->len + 1);
    for (uint32_t i = 0; i < args[0]->u.r->len; i++)
        lrec_set(out, args[0]->u.r->ent[i].key, args[0]->u.r->ent[i].val);
    lrec_set(out, args[1]->u.s->data, args[2]);
    return out;
}

static LVal *b_json(LInterp *in, LVal **args, int nargs, int line, LErr *err)
{
    if (!arity(err, "json", nargs, 1, line))
        return NULL;
    char *s = lval_json(args[0], 0, 0, 0);
    LVal *v = lval_str(s ? s : "null");
    free(s);
    return v;
}

static LVal *b_kind(LInterp *in, LVal **args, int nargs, int line, LErr *err)
{
    if (!arity(err, "kind", nargs, 1, line))
        return NULL;
    return lval_str(lval_kind_name(args[0]));
}

static LVal *b_attempt(LInterp *in, LVal **args, int nargs, int line, LErr *err)
{
    if (!arity(err, "attempt", nargs, 1, line))
        return NULL;
    if (args[0]->kind != L_FUNC) {
        fail(err, "type", "type-error: attempt expects zero-argument function",
             line);
        return NULL;
    }
    LErr sub;
    memset(&sub, 0, sizeof(sub));
    LVal *res = apply(in, args[0], NULL, 0, line, &sub);
    LVal *out = lval_rec(3);
    if (res) {
        lrec_set(out, "ok", lval_bool(1));
        lrec_set(out, "value", res);
        lval_release(res);
        return out;
    }
    lrec_set(out, "ok", lval_bool(0));
    lrec_set(out, "error", lval_str(sub.message ? sub.message : "error"));
    lrec_set(out, "kind", lval_str(sub.kind ? sub.kind : "runtime"));
    free(sub.message);
    return out;
}
