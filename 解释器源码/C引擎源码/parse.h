/*
 * lumen_c/parse.h — LUMEN 递归下降语法分析器（C99）
 *
 * 与 lumen.py 的 Parser 逐规则一致，包括那些「看起来奇怪但必须照做」的判定：
 *
 *   * `◇` 既是终止符又是打印关键字：在「语句可以开始」的位置、且同一行后面
 *     跟着一个表达式 → 打印；其它位置 → 终止符。
 *   * `x ⇐ 1 ◇ x + 1` = 绑定 + 裸表达式（不打印）。
 *   * 块形状语句（If/While/Each/FuncDef）可以省掉尾随 `;`。
 *   * `(params) { body }` 与 `(expr)` 的区分：匹配 `)` 后紧跟 `{` 才是 lambda。
 *   * @{...} 的键必须是裸标识符或字符串，纯数字键 → type 错误。
 *   * 前缀式 `define f(a) { }` / `λ f(a) { }`。
 *   * 优先级：后缀 → 一元 → ** → * / % → + - → 比较 → and → or。
 */
#ifndef LUMEN_C_PARSE_H
#define LUMEN_C_PARSE_H

#include "ast.h"
#include "lex.h"

/* 成功返回 AST（N_PROGRAM），失败返回 NULL 并填 err */
Node *parse_source(const char *src, uint32_t nbytes, LErr *err);
Node *parse_tokens(TokList *tl, LErr *err);

#endif /* LUMEN_C_PARSE_H */
