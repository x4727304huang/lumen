/*
 * lumen_c/interp.h — LUMEN 解释器（C99）
 *
 * 公开 API 与 lumen.py 对齐：
 *   LInterp *interp_new(LHost *host);
 *   int      interp_eval(LInterp *in, const char *src, uint32_t nbytes,
 *                        const char *module_name, LErr *err);
 *   int      interp_call(LInterp *in, const char *name, LVal **args, int nargs,
 *                        LVal **out, LErr *err);
 *   void     interp_free(LInterp *in);
 *
 * 模块结果规则（SPEC §5.1）：最后一个顶层 return；否则最后一个顶层裸表达式；
 * 否则 void。
 */
#ifndef LUMEN_C_INTERP_H
#define LUMEN_C_INTERP_H

#include <stdint.h>

#include "ast.h"
#include "lex.h"
#include "val.h"

/* ---------------------------------------------------------------- 环境 */
typedef struct Env Env;

Env *env_new(Env *parent);
void env_free(Env *e);
int env_define(Env *e, const char *name, LVal *v);
LVal *env_get(Env *e, const char *name);          /* 找不到 → NULL */
int env_has(Env *e, const char *name);
int env_assign(Env *e, const char *name, LVal *v);/* 找不到 → 0 */

/* ---------------------------------------------------------------- 闭包 */
LClosure *closure_new(const char *name, char **params, int nparams,
                      NodeList *body, Env *env);
void lclosure_free(LClosure *c);

/* ---------------------------------------------------------------- 宿主 */
/* 宿主函数：返回新值（已 retain），出错时填 err 并返回 NULL */
typedef struct LHost LHost;
typedef LVal *(*LHostFn)(LHost *h, LVal **args, int nargs, LErr *err,
                         int line);

/* 宿主私有数据盒：payload 给内置的默认宿主函数用，extra 给扩展方用。
 * 这样应用宿主可以在 lhost_default() 之上叠加自己的函数而互不冲突。 */
typedef struct LHostBox {
    void *payload;
    void *extra;
} LHostBox;

struct LHost {
    LHostBox *ud;
    char **names;
    LHostFn *fns;
    int n;
    /* 默认日志出口：新建的解释器继承它（lang.eval / lang.run 派生出来的
       解释器也要把 print 送到同一个地方，否则会漏到 stdout） */
    void (*out)(void *ud, const char *line);
    void *out_ud;
};

LHost *lhost_new(void);
void lhost_add(LHost *h, const char *name, LHostFn fn);
LHostFn lhost_find(LHost *h, const char *name);
void lhost_free(LHost *h);
void *lhost_payload(LHost *h);
void *lhost_extra(LHost *h);
void lhost_set_extra(LHost *h, void *extra);
/* ---------------------------------------------------------------- 宿主输出 */
/* 设置宿主的默认输出（派生的解释器继承它） */
void lhost_set_out(LHost *h, void (*out)(void *ud, const char *line), void *ud);


/* 默认宿主（store.* / clock.now / lib.* / lang.*），与 lumen.py default_host 一致 */
LHost *lhost_default(void);
void lhost_default_free(LHost *h);
/* 读取默认宿主的 store（给 CLI 的 --store 导出用） */
char *lhost_store_json(LHost *h);

/* ---------------------------------------------------------------- 解释器 */
typedef struct LInterp LInterp;

LInterp *interp_new(LHost *host);
void interp_free(LInterp *in);
/* 模块结果写到 *out（调用者负责 release）；返回 1 成功 / 0 出错 */
int interp_eval(LInterp *in, const char *src, uint32_t nbytes,
                const char *module_name, LVal **out, LErr *err);
int interp_call(LInterp *in, const char *name, LVal **args, int nargs,
                LVal **out, LErr *err);
int interp_call_host(LInterp *in, const char *name, LVal **args, int nargs,
                     LVal **out, LErr *err);
void interp_set_out(LInterp *in, void (*sink)(void *ud, const char *line),
                    void *ud);

/* 内置函数名表（给 lang.names / 自检用） */
const char **builtin_names(int *count);

#endif /* LUMEN_C_INTERP_H */
