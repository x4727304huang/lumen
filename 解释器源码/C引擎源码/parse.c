/*
 * lumen_c/parse.c — LUMEN 递归下降语法分析器
 *
 * 结构照 lumen.py 的 Parser：一组互递归函数 + 一个「游标结构」P。
 * 所有「看起来多余」的判定都保留原样，因为它们决定了语法歧义怎么消解：
 *
 *   _diamond_is_print / skip_terminators / _at_clause_boundary /
 *   _arrow_ahead / _expr_start / _valid_record_key
 */
#include "parse.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- 关键字表 */
static const char *BIND_OPS[] = {"⇐", ":=", "gets", "bind", "is", NULL};
static const char *REBIND_OPS[] = {"⇚", "reassign", "setv", "mut", NULL};
static const char *PRINT_KW[] = {"beam", "show", "shine", NULL};
static const char *IF_KW[] = {"when", "if", "whether", "?", NULL};
static const char *ELIF_KW[] = {"or", "elif", "otherwise", NULL};
static const char *ELSE_KW[] = {"else", "fallback", "::", NULL};
static const char *WHILE_KW[] = {"repeat", "while", "◎", NULL};
static const char *EACH_KW[] = {"each", "for", "every", "⟳", NULL};
static const char *EACH_CONN[] = {"of", "in", "across", "within", NULL};
static const char *DEF_KW[] = {"define", "def", "fn", "λ", NULL};
static const char *RETURN_KW[] = {"⇒", "give", "yield", "^", NULL};
static const char *BREAK_KW[] = {"break", "leave", "cut", "⊘", NULL};
static const char *CONT_KW[] = {"continue", "next", "again", "⊚", NULL};
static const char *TRUE_KW[] = {"true", "on", "yes", NULL};
static const char *FALSE_KW[] = {"false", "off", "no", NULL};
static const char *NIL_KW[] = {"nil", "null", "none", "void", NULL};
static const char *OR_SYMS[] = {"||", "⊗", NULL};
static const char *AND_SYMS[] = {"&&", "⊕", NULL};
static const char *NOT_SYMS[] = {"!", "∼", NULL};
static const char *CMP_OPS[] = {"<", "<=", ">", ">=", "==", "!=", NULL};
static const char *BUILTIN_SYMS[] = {
    "⟦⟧", "⌗", "⌘", "Σ", "⇡", "⇣", "⇢", "⤷", "⇅", "∋", "⋮", "⧺",
    "⌗⌗", "⌸⌸", "⌸", "⌹", NULL,
};
static const char *EXPR_START_SYMS[] = {
    "(", "[", "@", "✓", "✗", "␀", "-", "!", "∼", NULL,
};

static int in_list(const char **list, const char *s)
{
    if (!s)
        return 0;
    for (int i = 0; list[i]; i++) {
        if (strcmp(list[i], s) == 0)
            return 1;
    }
    return 0;
}

/* ---------------------------------------------------------------- 解析器状态 */
typedef struct {
    TokList *tl;
    int i;
    LErr *err;
    int failed;
} P;

static Token *pk(P *p, int k)
{
    int j = p->i + k;
    if (j >= p->tl->len)
        j = p->tl->len - 1;
    if (j < 0)
        j = 0;
    return &p->tl->toks[j];
}

static const char *ptext(P *p, int k) { return pk(p, k)->text; }
static TKind pkind(P *p, int k) { return pk(p, k)->kind; }
static int pline(P *p, int k) { return pk(p, k)->line; }

static int perr(P *p, const char *kind, const char *msg, int line)
{
    if (!p->failed) {
        p->failed = 1;
        p->err->kind = kind;
        p->err->message = (char *)malloc(strlen(msg) + 1);
        if (p->err->message)
            strcpy(p->err->message, msg);
        p->err->line = line;
    }
    return 0;
}

/* at(...)：文本匹配（字符串/数字/host 字面量不参与匹配） */
static int at(P *p, const char *s)
{
    Token *t = pk(p, 0);
    if (t->kind == T_STR || t->kind == T_NUM || t->kind == T_HOST)
        return 0;
    return t->text && strcmp(t->text, s) == 0;
}

static int at_any(P *p, const char **list)
{
    for (int i = 0; list[i]; i++) {
        if (at(p, list[i]))
            return 1;
    }
    return 0;
}

static int take(P *p)
{
    p->i++;
    return 1;
}

static int expect(P *p, const char *s)
{
    if (!at(p, s)) {
        char msg[256];
        snprintf(msg, sizeof(msg), "expected %s but got %s", s, ptext(p, 0));
        return perr(p, "parse", msg, pline(p, 0));
    }
    p->i++;
    return 1;
}

static char *expect_name(P *p)
{
    if (pkind(p, 0) != T_NAME) {
        char msg[256];
        snprintf(msg, sizeof(msg), "expected name but got %s", ptext(p, 0));
        perr(p, "parse", msg, pline(p, 0));
        return NULL;
    }
    char *s = strdup(ptext(p, 0));
    p->i++;
    return s;
}

/* ---------------------------------------------------------------- 记录键 */
/* _valid_record_key：键不能是「纯数字」（可选正负号） */
static int valid_record_key(const char *key)
{
    if (!key || !*key)
        return 0;
    const char *s = key;
    if (s[0] == '+' || s[0] == '-')
        s++;
    if (!*s)
        return 1;
    for (const char *q = s; *q; q++) {
        if (*q < '0' || *q > '9')
            return 1;
    }
    return 0;
}

/* ---------------------------------------------------------------- 前向声明 */
static Node *parse_statements(P *p, const char *end);
static Node *parse_statement(P *p);
static Node *parse_expr(P *p);
static Node *parse_or(P *p);
static Node *parse_and(P *p);
static Node *parse_cmp(P *p);
static Node *parse_add(P *p);
static Node *parse_mul(P *p);
static Node *parse_pow(P *p);
static Node *parse_unary(P *p);
static Node *parse_postfix(P *p);
static Node *parse_primary(P *p);
static Node *parse_block(P *p);
static int parse_args(P *p, NodeList *out);

/* ---------------------------------------------------------------- ◇ 消歧 */
static int expr_start(P *p, int k)
{
    Token *t = pk(p, k);
    if (t->kind == T_NUM || t->kind == T_STR || t->kind == T_HOST)
        return 1;
    if (t->kind == T_NAME) {
        if (in_list(ELIF_KW, t->text) || in_list(ELSE_KW, t->text))
            return 0;
        if (strcmp(t->text, "and") == 0 || strcmp(t->text, "or") == 0)
            return 0;
        return 1;
    }
    if (in_list(EXPR_START_SYMS, t->text) || in_list(BUILTIN_SYMS, t->text))
        return 1;
    return 0;
}

static int diamond_is_print(P *p)
{
    Token *t = pk(p, 0);
    if (t->kind != T_SYM || strcmp(t->text, "◇") != 0)
        return 0;
    Token *nxt = pk(p, 1);
    if (nxt->kind == T_EOF)
        return 0;
    if (nxt->line != t->line)
        return 0;
    return expr_start(p, 1);
}

static int at_terminator(P *p)
{
    Token *t = pk(p, 0);
    if (t->kind != T_SYM)
        return 0;
    return strcmp(t->text, ";") == 0 || strcmp(t->text, "◇") == 0;
}

static int at_clause_boundary(P *p)
{
    Token *t = pk(p, 0);
    if (t->kind == T_EOF)
        return 1;
    if (t->kind == T_SYM && strcmp(t->text, "}") == 0)
        return 1;
    if (t->kind == T_NAME) {
        if (in_list(ELIF_KW, t->text) || in_list(ELSE_KW, t->text))
            return 1;
    }
    if (t->kind == T_SYM && strcmp(t->text, "::") == 0)
        return 1;
    return 0;
}

static void skip_terminators(P *p, int *at_start)
{
    for (;;) {
        Token *t = pk(p, 0);
        if (t->kind != T_SYM)
            return;
        if (strcmp(t->text, ";") == 0) {
            p->i++;
            *at_start = 1;
        } else if (strcmp(t->text, "◇") == 0 &&
                   !(*at_start && diamond_is_print(p))) {
            p->i++;
            *at_start = 1;
        } else {
            return;
        }
    }
}

/* ---------------------------------------------------------------- 块 / 参数 */
static Node *parse_block(P *p)
{
    Token *t = pk(p, 0);
    if (!(t->kind == T_SYM && strcmp(t->text, "{") == 0)) {
        char msg[256];
        snprintf(msg, sizeof(msg), "expected { but got %s", t->text);
        perr(p, "parse", msg, t->line);
        return NULL;
    }
    p->i++;
    Node *body = parse_statements(p, "}");
    if (!body)
        return NULL;
    if (!expect(p, "}"))
        return NULL;
    return body;
}

/* (name, name, ...) → 写入 out（Node 的 params） */
static int parse_params(P *p, Node *fn)
{
    if (!expect(p, "("))
        return 0;
    while (!at(p, ")")) {
        char *nm = expect_name(p);
        if (!nm)
            return 0;
        node_add_param(fn, nm);
        free(nm);
        if (at(p, ",")) {
            p->i++;
            continue;
        }
        if (!at(p, ")")) {
            perr(p, "parse", "expected , or ) in parameter list", pline(p, 0));
            return 0;
        }
    }
    return expect(p, ")");
}

/* toks[pos] 是 '('；其配对 ')' 后紧跟 '{' 才算 lambda / 函数头 */
static int arrow_ahead(P *p, int pos)
{
    if (pos >= p->tl->len)
        return 0;
    Token *t = &p->tl->toks[pos];
    if (t->kind != T_SYM || strcmp(t->text, "(") != 0)
        return 0;
    int depth = 0;
    int j = pos;
    while (j < p->tl->len) {
        Token *u = &p->tl->toks[j];
        if (u->kind == T_EOF)
            return 0;
        if (u->kind == T_SYM && strcmp(u->text, "(") == 0)
            depth++;
        else if (u->kind == T_SYM && strcmp(u->text, ")") == 0) {
            depth--;
            if (depth == 0) {
                if (j + 1 < p->tl->len)
                    return strcmp(p->tl->toks[j + 1].text, "{") == 0;
                return 0;
            }
        }
        j++;
    }
    return 0;
}

/* ---------------------------------------------------------------- 语句 */
static Node *parse_if(P *p)
{
    int line = pline(p, 0);
    p->i++;
    Node *n = node_new(N_IF, line);
    for (;;) {
        Node *cond;
        if (at(p, "(")) {
            p->i++;
            cond = parse_expr(p);
            if (!cond || !expect(p, ")"))
                return NULL;
        } else {
            cond = parse_expr(p);
            if (!cond)
                return NULL;
        }
        Node *body = parse_block(p);
        if (!body)
            return NULL;
        Branch b;
        b.cond = cond;
        b.body = body;
        branchlist_push(&n->branches, b);
        if (at_any(p, ELIF_KW)) {
            p->i++;
            continue;
        }
        break;
    }
    if (at_any(p, ELSE_KW)) {
        p->i++;
        Node *eb = parse_block(p);
        if (!eb)
            return NULL;
        n->a = eb;
    }
    return n;
}

static Node *parse_while(P *p)
{
    int line = pline(p, 0);
    p->i++;
    Node *cond;
    if (at(p, "(")) {
        p->i++;
        cond = parse_expr(p);
        if (!cond || !expect(p, ")"))
            return NULL;
    } else {
        cond = parse_expr(p);
        if (!cond)
            return NULL;
    }
    Node *body = parse_block(p);
    if (!body)
        return NULL;
    Node *n = node_new(N_WHILE, line);
    n->a = cond;
    n->list = body->list;
    body->list.items = NULL;
    body->list.len = 0;
    node_free(body);
    return n;
}

static Node *parse_each(P *p)
{
    int line = pline(p, 0);
    p->i++;
    char *var = expect_name(p);
    if (!var)
        return NULL;
    if (!at_any(p, EACH_CONN)) {
        perr(p, "parse", "expected loop connector", pline(p, 0));
        free(var);
        return NULL;
    }
    p->i++;
    Node *iter = parse_expr(p);
    if (!iter) {
        free(var);
        return NULL;
    }
    Node *body = parse_block(p);
    if (!body) {
        free(var);
        return NULL;
    }
    Node *n = node_new(N_EACH, line);
    n->name = var;
    n->a = iter;
    n->list = body->list;
    body->list.items = NULL;
    body->list.len = 0;
    node_free(body);
    return n;
}

static Node *parse_statement(P *p)
{
    Token *t = pk(p, 0);
    const char *txt = t->text;
    TKind k = t->kind;

    if (k == T_SYM && (strcmp(txt, ";") == 0 || strcmp(txt, "◇") == 0)) {
        if (strcmp(txt, "◇") == 0 && diamond_is_print(p)) {
            p->i++;
            Node *e = parse_expr(p);
            if (!e)
                return NULL;
            Node *n = node_new(N_PRINT, t->line);
            n->a = e;
            return n;
        }
        p->i++;
        return node_new(N_EMPTY, t->line);
    }

    if (k == T_NAME) {
        Token *nxt = pk(p, 1);
        const char *ntxt = nxt->text;
        int nxt_sym_or_name = (nxt->kind == T_SYM || nxt->kind == T_NAME);

        if (nxt_sym_or_name && in_list(BIND_OPS, ntxt)) {
            if (arrow_ahead(p, p->i + 2)) {
                p->i += 2;
                Node *fn = node_new(N_FUNCDEF, t->line);
                fn->name = strdup(txt);
                fn->form = strdup("arrow");
                if (!parse_params(p, fn))
                    return NULL;
                Node *body = parse_block(p);
                if (!body)
                    return NULL;
                fn->list = body->list;
                body->list.items = NULL;
                body->list.len = 0;
                node_free(body);
                return fn;
            }
            p->i += 2;
            Node *v = parse_expr(p);
            if (!v)
                return NULL;
            Node *n = node_new(N_BIND, t->line);
            n->name = strdup(txt);
            n->a = v;
            return n;
        }
        if (nxt_sym_or_name && in_list(REBIND_OPS, ntxt)) {
            p->i += 2;
            Node *v = parse_expr(p);
            if (!v)
                return NULL;
            Node *n = node_new(N_REASSIGN, t->line);
            n->name = strdup(txt);
            n->a = v;
            return n;
        }
        if (in_list(DEF_KW, txt)) {
            p->i++;
            char *nm = expect_name(p);
            if (!nm)
                return NULL;
            Node *fn = node_new(N_FUNCDEF, t->line);
            fn->name = nm;
            fn->form = strdup("prefix");
            if (at(p, "(")) {
                if (!parse_params(p, fn))
                    return NULL;
            }
            Node *body = parse_block(p);
            if (!body)
                return NULL;
            fn->list = body->list;
            body->list.items = NULL;
            body->list.len = 0;
            node_free(body);
            return fn;
        }
        if (in_list(PRINT_KW, txt)) {
            p->i++;
            Node *e = parse_expr(p);
            if (!e)
                return NULL;
            Node *n = node_new(N_PRINT, t->line);
            n->a = e;
            return n;
        }
        if (in_list(IF_KW, txt))
            return parse_if(p);
        if (in_list(WHILE_KW, txt))
            return parse_while(p);
        if (in_list(EACH_KW, txt))
            return parse_each(p);
        if (in_list(RETURN_KW, txt)) {
            p->i++;
            Node *e = parse_expr(p);
            if (!e)
                return NULL;
            Node *n = node_new(N_RETURN, t->line);
            n->a = e;
            return n;
        }
        if (in_list(BREAK_KW, txt) && strcmp(ntxt, "(") != 0) {
            p->i++;
            return node_new(N_BREAK, t->line);
        }
        if (in_list(CONT_KW, txt) && strcmp(ntxt, "(") != 0) {
            p->i++;
            return node_new(N_CONTINUE, t->line);
        }
    } else if (k == T_SYM) {
        if (in_list(IF_KW, txt))
            return parse_if(p);
        if (in_list(WHILE_KW, txt))
            return parse_while(p);
        if (in_list(EACH_KW, txt))
            return parse_each(p);
        if (in_list(RETURN_KW, txt)) {
            p->i++;
            Node *e = parse_expr(p);
            if (!e)
                return NULL;
            Node *n = node_new(N_RETURN, t->line);
            n->a = e;
            return n;
        }
        if (in_list(BREAK_KW, txt)) {
            p->i++;
            return node_new(N_BREAK, t->line);
        }
        if (in_list(CONT_KW, txt)) {
            p->i++;
            return node_new(N_CONTINUE, t->line);
        }
        if (in_list(PRINT_KW, txt)) {
            p->i++;
            Node *e = parse_expr(p);
            if (!e)
                return NULL;
            Node *n = node_new(N_PRINT, t->line);
            n->a = e;
            return n;
        }
        if (strcmp(txt, "λ") == 0) {
            p->i++;
            char *nm = expect_name(p);
            if (!nm)
                return NULL;
            Node *fn = node_new(N_FUNCDEF, t->line);
            fn->name = nm;
            fn->form = strdup("prefix");
            if (at(p, "(")) {
                if (!parse_params(p, fn))
                    return NULL;
            }
            Node *body = parse_block(p);
            if (!body)
                return NULL;
            fn->list = body->list;
            body->list.items = NULL;
            body->list.len = 0;
            node_free(body);
            return fn;
        }
    }

    Node *e = parse_expr(p);
    if (!e)
        return NULL;
    Node *n = node_new(N_EXPRSTMT, t->line);
    n->a = e;
    return n;
}

static Node *parse_statements(P *p, const char *end)
{
    Node *prog = node_new(N_PROGRAM, 0);
    int at_start = 1;
    for (;;) {
        int before = p->i;
        skip_terminators(p, &at_start);
        if (p->i != before)
            at_start = 1;
        if (end && at(p, end))
            break;
        if (pkind(p, 0) == T_EOF)
            break;
        Node *st = parse_statement(p);
        if (!st)
            return NULL;
        nodelist_push(&prog->list, st);
        at_start = 0;
        if (!(at_terminator(p) || at_clause_boundary(p))) {
            if (st->kind == N_IF || st->kind == N_WHILE || st->kind == N_EACH ||
                st->kind == N_FUNCDEF)
                continue;
            perr(p, "parse", "expected ; or ◇ after statement", pline(p, 0));
            return NULL;
        }
    }
    return prog;
}

/* ---------------------------------------------------------------- 表达式 */
static int op_is(P *p, const char **syms, const char **names)
{
    Token *t = pk(p, 0);
    if (t->kind == T_SYM && syms && in_list(syms, t->text))
        return 1;
    if (t->kind == T_NAME && names && in_list(names, t->text))
        return 1;
    return 0;
}

static const char *OR_NAMES[] = {"or", NULL};
static const char *AND_NAMES[] = {"and", NULL};
static const char *NOT_NAMES[] = {"not", NULL};

static Node *mk_binary(NKind k, const char *op, Node *l, Node *r)
{
    Node *n = node_new(k, 0);
    n->name = strdup(op);
    n->a = l;
    n->b = r;
    return n;
}

static Node *parse_or(P *p)
{
    Node *left = parse_and(p);
    if (!left)
        return NULL;
    while (op_is(p, OR_SYMS, OR_NAMES)) {
        const char *op = ptext(p, 0);
        p->i++;
        Node *right = parse_and(p);
        if (!right)
            return NULL;
        left = mk_binary(N_LOGICAL, "or", left, right);
    }
    return left;
}

static Node *parse_and(P *p)
{
    Node *left = parse_cmp(p);
    if (!left)
        return NULL;
    while (op_is(p, AND_SYMS, AND_NAMES)) {
        p->i++;
        Node *right = parse_cmp(p);
        if (!right)
            return NULL;
        left = mk_binary(N_LOGICAL, "and", left, right);
    }
    return left;
}

static Node *parse_cmp(P *p)
{
    Node *left = parse_add(p);
    if (!left)
        return NULL;
    while (op_is(p, CMP_OPS, NULL)) {
        const char *op = ptext(p, 0);
        p->i++;
        Node *right = parse_add(p);
        if (!right)
            return NULL;
        left = mk_binary(N_BINARY, op, left, right);
    }
    return left;
}

static Node *parse_add(P *p)
{
    static const char *ops[] = {"+", "-", NULL};
    Node *left = parse_mul(p);
    if (!left)
        return NULL;
    while (op_is(p, ops, NULL)) {
        const char *op = ptext(p, 0);
        p->i++;
        Node *right = parse_mul(p);
        if (!right)
            return NULL;
        left = mk_binary(N_BINARY, op, left, right);
    }
    return left;
}

static Node *parse_mul(P *p)
{
    static const char *ops[] = {"*", "/", "%", NULL};
    Node *left = parse_pow(p);
    if (!left)
        return NULL;
    while (op_is(p, ops, NULL)) {
        const char *op = ptext(p, 0);
        p->i++;
        Node *right = parse_pow(p);
        if (!right)
            return NULL;
        left = mk_binary(N_BINARY, op, left, right);
    }
    return left;
}

static Node *parse_pow(P *p)
{
    static const char *ops[] = {"**", NULL};
    Node *left = parse_unary(p);
    if (!left)
        return NULL;
    if (op_is(p, ops, NULL)) {
        p->i++;
        Node *right = parse_pow(p);
        if (!right)
            return NULL;
        return mk_binary(N_BINARY, "**", left, right);
    }
    return left;
}

static Node *parse_unary(P *p)
{
    Token *t = pk(p, 0);
    if (t->kind == T_SYM && in_list(NOT_SYMS, t->text)) {
        p->i++;
        Node *e = parse_unary(p);
        if (!e)
            return NULL;
        Node *n = node_new(N_UNARY, 0);
        n->name = strdup("not");
        n->a = e;
        return n;
    }
    if (t->kind == T_NAME && in_list(NOT_NAMES, t->text)) {
        p->i++;
        Node *e = parse_unary(p);
        if (!e)
            return NULL;
        Node *n = node_new(N_UNARY, 0);
        n->name = strdup("not");
        n->a = e;
        return n;
    }
    if (t->kind == T_SYM && strcmp(t->text, "-") == 0) {
        p->i++;
        Node *e = parse_unary(p);
        if (!e)
            return NULL;
        Node *n = node_new(N_UNARY, 0);
        n->name = strdup("-");
        n->a = e;
        return n;
    }
    return parse_postfix(p);
}

static Node *parse_postfix(P *p)
{
    Node *e = parse_primary(p);
    if (!e)
        return NULL;
    for (;;) {
        if (at(p, ".")) {
            p->i++;
            char *nm = expect_name(p);
            if (!nm)
                return NULL;
            Node *n = node_new(N_FIELD, 0);
            n->a = e;
            n->name = nm;
            e = n;
        } else if (at(p, "[")) {
            p->i++;
            Node *idx = parse_expr(p);
            if (!idx)
                return NULL;
            if (!expect(p, "]"))
                return NULL;
            Node *n = node_new(N_INDEX, 0);
            n->a = e;
            n->b = idx;
            e = n;
        } else if (at(p, "(")) {
            Node *n = node_new(N_CALL, 0);
            n->a = e;
            if (!parse_args(p, &n->list))
                return NULL;
            e = n;
        } else {
            break;
        }
    }
    return e;
}

static int parse_args(P *p, NodeList *out)
{
    if (!expect(p, "("))
        return 0;
    while (!at(p, ")")) {
        Node *a = parse_expr(p);
        if (!a)
            return 0;
        nodelist_push(out, a);
        if (at(p, ",")) {
            p->i++;
            continue;
        }
        if (!at(p, ")")) {
            perr(p, "parse", "expected , or ) in argument list", pline(p, 0));
            return 0;
        }
    }
    return expect(p, ")");
}

static Node *parse_primary(P *p)
{
    Token *t = pk(p, 0);
    const char *txt = t->text;
    TKind k = t->kind;

    if (k == T_NUM) {
        p->i++;
        Node *n = node_new(N_NUMBER, 0);
        n->value = lval_retain(t->num);
        return n;
    }
    if (k == T_STR) {
        p->i++;
        Node *n = node_new(N_STR, 0);
        n->strv = strdup(txt);
        return n;
    }
    if (k == T_HOST) {
        p->i++;
        Node *n = node_new(N_HOSTCALL, t->line);
        n->name = strdup(txt);
        if (at(p, "(")) {
            if (!parse_args(p, &n->list))
                return NULL;
        }
        return n;
    }
    if (k == T_NAME) {
        p->i++;
        if (in_list(TRUE_KW, txt)) {
            Node *n = node_new(N_BOOL, 0);
            n->value = lval_bool(1);
            return n;
        }
        if (in_list(FALSE_KW, txt)) {
            Node *n = node_new(N_BOOL, 0);
            n->value = lval_bool(0);
            return n;
        }
        if (in_list(NIL_KW, txt))
            return node_new(N_NIL, 0);
        Node *n = node_new(N_NAME, t->line);
        n->name = strdup(txt);
        return n;
    }
    if (strcmp(txt, "(") == 0) {
        if (arrow_ahead(p, p->i)) {
            Node *fn = node_new(N_LAMBDA, t->line);
            if (!parse_params(p, fn))
                return NULL;
            Node *body = parse_block(p);
            if (!body)
                return NULL;
            fn->list = body->list;
            body->list.items = NULL;
            body->list.len = 0;
            node_free(body);
            return fn;
        }
        p->i++;
        Node *e = parse_expr(p);
        if (!e)
            return NULL;
        if (!expect(p, ")"))
            return NULL;
        return e;
    }
    if (strcmp(txt, "[") == 0) {
        p->i++;
        Node *n = node_new(N_LIST, 0);
        while (!at(p, "]")) {
            Node *it = parse_expr(p);
            if (!it)
                return NULL;
            nodelist_push(&n->list, it);
            if (at(p, ","))
                p->i++;
        }
        if (!expect(p, "]"))
            return NULL;
        return n;
    }
    if (strcmp(txt, "@") == 0) {
        p->i++;
        if (!expect(p, "{"))
            return NULL;
        Node *n = node_new(N_RECORD, 0);
        while (!at(p, "}")) {
            Token *kt = pk(p, 0);
            if (kt->kind != T_STR && kt->kind != T_NAME) {
                char msg[256];
                snprintf(msg, sizeof(msg), "expected record key but got %s",
                         kt->text);
                perr(p, "parse", msg, kt->line);
                return NULL;
            }
            char *key = strdup(kt->text);
            p->i++;
            if (!valid_record_key(key)) {
                char msg[256];
                snprintf(msg, sizeof(msg), "bad-record-key: %s", key);
                perr(p, "type", msg, kt->line);
                free(key);
                return NULL;
            }
            if (!expect(p, ":")) {
                free(key);
                return NULL;
            }
            Node *val = parse_expr(p);
            if (!val) {
                free(key);
                return NULL;
            }
            recitem_push(&n->entries, key, val);
            free(key);
            if (at(p, ","))
                p->i++;
        }
        if (!expect(p, "}"))
            return NULL;
        return n;
    }
    if (strcmp(txt, "✓") == 0) {
        p->i++;
        Node *n = node_new(N_BOOL, 0);
        n->value = lval_bool(1);
        return n;
    }
    if (strcmp(txt, "✗") == 0) {
        p->i++;
        Node *n = node_new(N_BOOL, 0);
        n->value = lval_bool(0);
        return n;
    }
    if (strcmp(txt, "␀") == 0) {
        p->i++;
        return node_new(N_NIL, 0);
    }
    if (in_list(BUILTIN_SYMS, txt)) {
        p->i++;
        Node *n = node_new(N_NAME, t->line);
        n->name = strdup(txt);
        return n;
    }
    {
        char msg[256];
        snprintf(msg, sizeof(msg), "unexpected token: %s", txt);
        perr(p, "parse", msg, t->line);
        return NULL;
    }
}

static Node *parse_expr(P *p) { return parse_or(p); }

/* ---------------------------------------------------------------- 入口 */
Node *parse_tokens(TokList *tl, LErr *err)
{
    P p;
    p.tl = tl;
    p.i = 0;
    p.err = err;
    p.failed = 0;
    Node *prog = parse_statements(&p, NULL);
    if (!prog || p.failed)
        return NULL;
    if (pkind(&p, 0) != T_EOF) {
        char msg[256];
        snprintf(msg, sizeof(msg), "unexpected token: %s", ptext(&p, 0));
        perr(&p, "parse", msg, pline(&p, 0));
        node_free(prog);
        return NULL;
    }
    return prog;
}

Node *parse_source(const char *src, uint32_t nbytes, LErr *err)
{
    /* 去掉 BOM，规范化换行（clean_source） */
    SBuf sb;
    sb_init_buf(&sb);
    uint32_t i = 0;
    if (nbytes >= 3 && (unsigned char)src[0] == 0xEF &&
        (unsigned char)src[1] == 0xBB && (unsigned char)src[2] == 0xBF)
        i = 3;
    for (; i < nbytes; i++) {
        if (src[i] == '\r') {
            if (i + 1 < nbytes && src[i + 1] == '\n') {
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
    int ok = lex_source(sb.buf ? sb.buf : "", (uint32_t)sb.len, &tl, err);
    sb_free(&sb);
    if (!ok) {
        toklist_free(&tl);
        return NULL;
    }
    Node *prog = parse_tokens(&tl, err);
    toklist_free(&tl);
    return prog;
}
