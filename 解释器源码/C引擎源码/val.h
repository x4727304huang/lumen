/*
 * lumen_c/val.h — LUMEN 的值模型（C99，只用标准库）
 *
 * 与 lumen.py 的值模型一一对应：
 *   L_NIL / L_BOOL / L_INT / L_FLOAT / L_STR / L_LIST / L_REC / L_FUNC / L_BUILTIN
 *
 * 设计要点
 *   * 一切值都是引用计数（rc）的堆对象；nil / bool 是全局单例，不计数。
 *   * 整数用 int64_t；超出 ±2^53 的整数按 Python 语义**降级为 float**
 *     （见 ladder 的 norm_int）。
 *   * 浮点用 double，格式化必须与 Python 的 repr/最短往返一致，
 *     所以 val_float_str() 自己写最短往返（grisu-lite：先用 %.17g 逐步收紧）。
 *   * 记录保持插入顺序（插入序 → 索引序），用线性小数组（字段少）+
 *     超过 12 个字段时再用哈希索引（本项目没有超大记录）。
 *   * 字符串是 UTF-8 字节序列 + 长度；「字符」按 Unicode 码点切分，
 *     所以 str_len / str_slice 需要 utf8 解码（实现见 val.c）。
 */
#ifndef LUMEN_C_VAL_H
#define LUMEN_C_VAL_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* ------------------------------------------------------------------ 类型 */
typedef enum {
    L_NIL = 0,
    L_BOOL,
    L_INT,
    L_FLOAT,
    L_STR,
    L_LIST,
    L_REC,
    L_FUNC,
    L_BUILTIN
} LKind;

typedef struct LVal LVal;

/* 字符串 */
typedef struct {
    int32_t rc;
    uint32_t len;      /* 字节数 */
    uint32_t hash;     /* 惰性计算的哈希（0 表示未算） */
    char *data;        /* 以 \0 结尾，len 不含结尾 */
} LStr;

/* 列表 */
typedef struct {
    int32_t rc;
    uint32_t len;
    uint32_t cap;
    LVal **items;
} LList;

/* 记录条目 */
typedef struct {
    char *key;         /* UTF-8，自有 */
    LVal *val;
} LEntry;

/* 记录（保持插入顺序） */
typedef struct {
    int32_t rc;
    uint32_t len;
    uint32_t cap;
    LEntry *ent;
} LRec;

/* 语法树节点（前置声明：闭包只持有 body 的指针与形参名） */
typedef struct Node Node;
typedef struct NodeList NodeList;      /* ast.h 里给出完整定义 */

/* 函数 / 内置 */
typedef struct LInterp LInterp;

/* 闭包：形参名 + 函数体 + 定义时的环境 */
struct Env;
typedef struct LClosure {
    int32_t rc;
    char *name;
    char **params;
    int nparams;
    NodeList *body;
    struct Env *env;
} LClosure;
struct LErr;
typedef LVal *(*LBuiltinFn)(LInterp *in, LVal **args, int nargs,
                              int line, struct LErr *err);

typedef struct {
    int32_t rc;
    char *name;
    LBuiltinFn fn;
} LBuiltin;

struct LVal {
    LKind kind;
    union {
        int b;                 /* L_BOOL */
        int64_t i;             /* L_INT */
        double d;              /* L_FLOAT */
        LStr *s;               /* L_STR */
        LList *l;              /* L_LIST */
        LRec *r;               /* L_REC */
        LClosure *c;           /* L_FUNC */
        LBuiltin *bi;          /* L_BUILTIN */
    } u;
};

/* ------------------------------------------------------------------ 生命周期 */
LVal *lval_nil(void);
LVal *lval_bool(int b);
LVal *lval_int(int64_t i);
LVal *lval_float(double d);
LVal *lval_str_take(char *utf8, uint32_t len);   /* 接管 data */
LVal *lval_str(const char *utf8);
LVal *lval_str_n(const char *utf8, uint32_t len);
LVal *lval_list(uint32_t cap_hint);
LVal *lval_rec(uint32_t cap_hint);
LVal *lval_func(LClosure *c);
LVal *lval_builtin(const char *name, LBuiltinFn fn);

LVal *lval_retain(LVal *v);
void lval_release(LVal *v);

/* 类型名（与 Python 的 type_name 一致） */
const char *lval_kind_name(LVal *v);
int lval_truthy(LVal *v);
int lval_is_num(LVal *v);

/* 数值 */
int64_t lval_as_int(LVal *v);          /* 调用者保证是数字 */
double lval_as_double(LVal *v);
LVal *num_normalize_double(double d);  /* 整值且在 2^53 内 → int */

/* 列表 / 记录操作 */
int llist_push(LVal *lst, LVal *item);
LVal *llist_get(LVal *lst, int64_t idx);          /* 越界 → NULL */
LVal *lrec_get(LVal *rec, const char *key);
int lrec_set(LVal *rec, const char *key, LVal *val);
int lrec_del(LVal *rec, const char *key);
int32_t lrec_index(LVal *rec, const char *key);

/* 字符串 */
char *lstr_cstr(LVal *v);
uint32_t lstr_len(LVal *v);
uint32_t str_utf8_len(const char *s, uint32_t nbytes);      /* 码点数 */
uint32_t str_utf8_off(const char *s, uint32_t nbytes, uint32_t cpidx);
char *str_utf8_slice(const char *s, uint32_t nbytes,
                     uint32_t cstart, uint32_t cend, uint32_t *out_len);

/* 深拷贝 / 深比较（与 Python deep_copy / deep_eq 一致） */
LVal *lval_deep_copy(LVal *v);
int lval_deep_eq(LVal *a, LVal *b);

/* 文本化：text(x) / JSON */
void sb_init(void);
char *lval_text(LVal *v);              /* 返回 malloc 的字符串，调用者 free */
char *lval_json(LVal *v, int pretty, int indent, int level);
char *lval_float_repr(double d);       /* Python 最短往返 repr */

/* 小工具：可变字符串缓冲 */
typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} SBuf;

void sb_init_buf(SBuf *sb);
void sb_free(SBuf *sb);
void sb_putc(SBuf *sb, char c);
void sb_puts(SBuf *sb, const char *s);
void sb_putn(SBuf *sb, const char *s, size_t n);
void sb_printf(SBuf *sb, const char *fmt, ...);

#endif /* LUMEN_C_VAL_H */
