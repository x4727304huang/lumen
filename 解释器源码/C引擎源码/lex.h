/*
 * lumen_c/lex.h — LUMEN 词法分析器（C99）
 *
 * 与 lumen.py 的 tokenize() 逐字段一致：
 *   kind ∈ name / sym / num / str / host / eof
 *   text = 原文（num 是数字原文，str 是**解码后**的字符串，host 是反引号里的名字）
 *   line / col 从 1 开始
 *
 * 词法规则（照抄参考实现）：
 *   * 空白：\n \r 空格 \t \x0b \x0c
 *   * 注释：# 到行尾；// 到行尾（/// 同样）
 *   * 字符串：开引号 " ' ⟪ ⟫ « »  ⟨ ⟩ 五个开引号，各自配对；
 *     转义 \n \t \r \0 \" \\ \uXXXX，其它 \x 原样保留 x
 *   * 宿主名：`store.list` 反引号内，禁止换行，名字 strip 后非空
 *   * 数字：整数 / 小数 / 指数；整数超出 ±2^53 时降级成 float
 *   * 符号：先试两字符表，再试单字符表；否则按标识符（含 >=0x80 的字节）
 *   * 标识符首字符：字母 / _ / 任意非 ASCII 字节；后续再加数字
 */
#ifndef LUMEN_C_LEX_H
#define LUMEN_C_LEX_H

#include <stdint.h>

#include "val.h"

typedef enum {
    T_EOF = 0,
    T_NAME,
    T_SYM,
    T_NUM,
    T_STR,
    T_HOST
} TKind;

typedef struct {
    TKind kind;
    char *text;        /* UTF-8，自有 */
    LVal *num;         /* 仅 T_NUM：int 或 float */
    int line;
    int col;
} Token;

typedef struct {
    Token *toks;
    int len;
    int cap;
} TokList;

/* 词汇错误：kind = "lex"，message / line 与参考实现一致 */
typedef struct LErr LErr;
struct LErr {
    const char *kind;   /* lex / parse / type / name / runtime / host */
    char *message;      /* malloc */
    int line;           /* 0 = 未知 */
};

void toklist_init(TokList *tl);
void toklist_free(TokList *tl);
int toklist_push(TokList *tl, Token t);

/* 成功返回 1；失败返回 0 并填 err */
int lex_source(const char *src, uint32_t nbytes, TokList *out, LErr *err);

const char *tok_kind_name(TKind k);

#endif /* LUMEN_C_LEX_H */
