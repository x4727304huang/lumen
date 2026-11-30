/*
 * lumen_c/ast.c — AST 构造与 JSON dump
 *
 * JSON 形状必须与 lumen.py 的 ast 输出**逐键一致**。实测参考实现每个节点
 * 带的键（多一个少一个都算不一致）：
 *
 *   Program  body
 *   Bind/Reassign   name value line
 *   Print           value line
 *   ExprStmt        expr  line          ← 注意是 expr，不是 value
 *   FuncDef         name params body form line
 *   Return          value line
 *   Break/Continue  line
 *   If              branches line else
 *   While           cond body line
 *   Each            var iter body line
 *   Number Str Bool Nil List Record      —— 无 line
 *   Lambda          params body line
 *   Name            name line
 *   Field           obj name             —— 无 line
 *   Index           obj index            —— 无 line
 *   Call            callee args          —— 无 line
 *   Unary           op operand           —— 无 line
 *   Logical/Binary  op left right        —— 无 line
 *   HostCall        name args line
 */
#include "ast.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void node_ast_json(SBuf *sb, Node *n);

const char *nkind_name(NKind k)
{
    switch (k) {
    case N_PROGRAM: return "Program";
    case N_BIND: return "Bind";
    case N_REASSIGN: return "Reassign";
    case N_PRINT: return "Print";
    case N_EXPRSTMT: return "ExprStmt";
    case N_FUNCDEF: return "FuncDef";
    case N_RETURN: return "Return";
    case N_BREAK: return "Break";
    case N_CONTINUE: return "Continue";
    case N_IF: return "If";
    case N_WHILE: return "While";
    case N_EACH: return "Each";
    case N_EMPTY: return "Empty";
    case N_NUMBER: return "Number";
    case N_STR: return "Str";
    case N_BOOL: return "Bool";
    case N_NIL: return "Nil";
    case N_NAME: return "Name";
    case N_LIST: return "List";
    case N_RECORD: return "Record";
    case N_LAMBDA: return "Lambda";
    case N_FIELD: return "Field";
    case N_INDEX: return "Index";
    case N_CALL: return "Call";
    case N_UNARY: return "Unary";
    case N_LOGICAL: return "Logical";
    case N_BINARY: return "Binary";
    case N_HOSTCALL: return "HostCall";
    }
    return "?";
}

Node *node_new(NKind k, int line)
{
    Node *n = (Node *)calloc(1, sizeof(Node));
    if (!n) {
        fprintf(stderr, "lumen_c: out of memory (ast)\n");
        exit(70);
    }
    n->kind = k;
    n->line = line;
    n->value = NULL;
    return n;
}

static char *dupstr(const char *s)
{
    if (!s)
        return NULL;
    size_t n = strlen(s);
    char *d = (char *)malloc(n + 1);
    if (!d)
        return NULL;
    memcpy(d, s, n + 1);
    return d;
}

int nodelist_push(NodeList *l, Node *n)
{
    if (l->len == l->cap) {
        int cap = l->cap ? l->cap * 2 : 8;
        Node **ni = (Node **)realloc(l->items, (size_t)cap * sizeof(Node *));
        if (!ni)
            return 0;
        l->items = ni;
        l->cap = cap;
    }
    l->items[l->len++] = n;
    return 1;
}

int branchlist_push(BranchList *l, Branch b)
{
    if (l->len == l->cap) {
        int cap = l->cap ? l->cap * 2 : 4;
        Branch *ni = (Branch *)realloc(l->items, (size_t)cap * sizeof(Branch));
        if (!ni)
            return 0;
        l->items = ni;
        l->cap = cap;
    }
    l->items[l->len++] = b;
    return 1;
}

int recitem_push(RecItemList *l, const char *key, Node *val)
{
    if (l->len == l->cap) {
        int cap = l->cap ? l->cap * 2 : 4;
        RecItem *ni = (RecItem *)realloc(l->items, (size_t)cap * sizeof(RecItem));
        if (!ni)
            return 0;
        l->items = ni;
        l->cap = cap;
    }
    l->items[l->len].key = dupstr(key);
    l->items[l->len].val = val;
    l->len++;
    return 1;
}

int node_add_param(Node *fn, const char *name)
{
    if (fn->nparams == fn->nparams_cap) {
        int cap = fn->nparams_cap ? fn->nparams_cap * 2 : 4;
        char **np = (char **)realloc(fn->params, (size_t)cap * sizeof(char *));
        if (!np)
            return 0;
        fn->params = np;
        fn->nparams_cap = cap;
    }
    fn->params[fn->nparams++] = dupstr(name);
    return 1;
}

void node_free(Node *n)
{
    if (!n)
        return;
    free(n->name);
    free(n->strv);
    free(n->form);
    if (n->value)
        lval_release(n->value);
    if (n->a)
        node_free(n->a);
    if (n->b)
        node_free(n->b);
    for (int i = 0; i < n->list.len; i++)
        node_free(n->list.items[i]);
    free(n->list.items);
    for (int i = 0; i < n->branches.len; i++) {
        node_free(n->branches.items[i].cond);
        node_free(n->branches.items[i].body);
    }
    free(n->branches.items);
    for (int i = 0; i < n->entries.len; i++) {
        free(n->entries.items[i].key);
        node_free(n->entries.items[i].val);
    }
    free(n->entries.items);
    for (int i = 0; i < n->nparams; i++)
        free(n->params[i]);
    free(n->params);
    free(n);
}

/* ---------------------------------------------------------------- JSON */
static void put_quoted(SBuf *sb, const char *s)
{
    sb_putc(sb, '"');
    if (s) {
        for (const char *p = s; *p; p++) {
            unsigned char c = (unsigned char)*p;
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
    }
    sb_putc(sb, '"');
}

static void put_key(SBuf *sb, const char *k)
{
    sb_putc(sb, ',');
    put_quoted(sb, k);
    sb_putc(sb, ':');
}

static void put_line(SBuf *sb, int line)
{
    sb_puts(sb, ",\"line\":");
    sb_printf(sb, "%d", line);
}

/* Block: {"type":"Block","body":[...]} */
static void ast_block(SBuf *sb, NodeList *body)
{
    sb_puts(sb, "{\"type\":\"Block\",\"body\":[");
    for (int i = 0; i < body->len; i++) {
        if (i)
            sb_putc(sb, ',');
        node_ast_json(sb, body->items[i]);
    }
    sb_puts(sb, "]}");
}

void node_ast_json(SBuf *sb, Node *n)
{
    if (!n) {
        sb_puts(sb, "null");
        return;
    }
    sb_puts(sb, "{\"type\":\"");
    sb_puts(sb, nkind_name(n->kind));
    sb_putc(sb, '"');

    switch (n->kind) {
    case N_PROGRAM:
        sb_puts(sb, ",\"body\":[");
        for (int i = 0; i < n->list.len; i++) {
            if (i)
                sb_putc(sb, ',');
            node_ast_json(sb, n->list.items[i]);
        }
        sb_putc(sb, ']');
        break;

    case N_BIND:
    case N_REASSIGN:
        put_key(sb, "name");
        put_quoted(sb, n->name);
        put_key(sb, "value");
        node_ast_json(sb, n->a);
        put_line(sb, n->line);
        break;

    case N_PRINT:
        put_key(sb, "value");
        node_ast_json(sb, n->a);
        put_line(sb, n->line);
        break;

    case N_EXPRSTMT:
        put_key(sb, "expr");
        node_ast_json(sb, n->a);
        put_line(sb, n->line);
        break;

    case N_RETURN:
        put_key(sb, "value");
        node_ast_json(sb, n->a);
        put_line(sb, n->line);
        break;

    case N_BREAK:
    case N_CONTINUE:
        put_line(sb, n->line);
        break;

    case N_EMPTY:
        put_line(sb, n->line);
        break;

    case N_FUNCDEF:
        put_key(sb, "name");
        put_quoted(sb, n->name);
        put_key(sb, "params");
        sb_putc(sb, '[');
        for (int i = 0; i < n->nparams; i++) {
            if (i)
                sb_putc(sb, ',');
            put_quoted(sb, n->params[i]);
        }
        sb_putc(sb, ']');
        put_key(sb, "body");
        ast_block(sb, &n->list);
        put_key(sb, "form");
        put_quoted(sb, n->form ? n->form : "arrow");
        put_line(sb, n->line);
        break;

    case N_IF:
        put_key(sb, "branches");
        sb_putc(sb, '[');
        for (int i = 0; i < n->branches.len; i++) {
            if (i)
                sb_putc(sb, ',');
            sb_puts(sb, "{\"cond\":");
            node_ast_json(sb, n->branches.items[i].cond);
            sb_puts(sb, ",\"body\":");
            Node *body = n->branches.items[i].body;
            ast_block(sb, body ? &body->list : &(NodeList){0});
            sb_putc(sb, '}');
        }
        sb_putc(sb, ']');
        put_key(sb, "else");
        if (n->a) {
            ast_block(sb, &n->a->list);
        } else {
            sb_puts(sb, "null");
        }
        put_line(sb, n->line);
        break;

    case N_WHILE:
        put_key(sb, "cond");
        node_ast_json(sb, n->a);
        put_key(sb, "body");
        ast_block(sb, &n->list);
        put_line(sb, n->line);
        break;

    case N_EACH:
        put_key(sb, "var");
        put_quoted(sb, n->name);
        put_key(sb, "iter");
        node_ast_json(sb, n->a);
        put_key(sb, "body");
        ast_block(sb, &n->list);
        put_line(sb, n->line);
        break;

    case N_NUMBER:
        put_key(sb, "value");
        {
            char *q = lval_json(n->value, 0, 0, 0);
            sb_puts(sb, q);
            free(q);
        }
        break;

    case N_STR:
        put_key(sb, "value");
        put_quoted(sb, n->strv);
        break;

    case N_BOOL:
        put_key(sb, "value");
        sb_puts(sb, (n->value && lval_truthy(n->value)) ? "true" : "false");
        break;

    case N_NIL:
        break;

    case N_NAME:
        put_key(sb, "name");
        put_quoted(sb, n->name);
        put_line(sb, n->line);
        break;

    case N_LIST:
        put_key(sb, "items");
        sb_putc(sb, '[');
        for (int i = 0; i < n->list.len; i++) {
            if (i)
                sb_putc(sb, ',');
            node_ast_json(sb, n->list.items[i]);
        }
        sb_putc(sb, ']');
        break;

    case N_RECORD:
        put_key(sb, "entries");
        sb_putc(sb, '[');
        for (int i = 0; i < n->entries.len; i++) {
            if (i)
                sb_putc(sb, ',');
            sb_putc(sb, '[');
            put_quoted(sb, n->entries.items[i].key);
            sb_putc(sb, ',');
            node_ast_json(sb, n->entries.items[i].val);
            sb_putc(sb, ']');
        }
        sb_putc(sb, ']');
        break;

    case N_LAMBDA:
        put_key(sb, "params");
        sb_putc(sb, '[');
        for (int i = 0; i < n->nparams; i++) {
            if (i)
                sb_putc(sb, ',');
            put_quoted(sb, n->params[i]);
        }
        sb_putc(sb, ']');
        put_key(sb, "body");
        ast_block(sb, &n->list);
        put_line(sb, n->line);
        break;

    case N_FIELD:
        put_key(sb, "obj");
        node_ast_json(sb, n->a);
        put_key(sb, "name");
        put_quoted(sb, n->name);
        break;

    case N_INDEX:
        put_key(sb, "obj");
        node_ast_json(sb, n->a);
        put_key(sb, "index");
        node_ast_json(sb, n->b);
        break;

    case N_CALL:
        put_key(sb, "callee");
        node_ast_json(sb, n->a);
        put_key(sb, "args");
        sb_putc(sb, '[');
        for (int i = 0; i < n->list.len; i++) {
            if (i)
                sb_putc(sb, ',');
            node_ast_json(sb, n->list.items[i]);
        }
        sb_putc(sb, ']');
        break;

    case N_UNARY:
        put_key(sb, "op");
        put_quoted(sb, n->name);
        put_key(sb, "operand");
        node_ast_json(sb, n->a);
        break;

    case N_LOGICAL:
    case N_BINARY:
        put_key(sb, "op");
        put_quoted(sb, n->name);
        put_key(sb, "left");
        node_ast_json(sb, n->a);
        put_key(sb, "right");
        node_ast_json(sb, n->b);
        break;

    case N_HOSTCALL:
        put_key(sb, "name");
        put_quoted(sb, n->name);
        put_key(sb, "args");
        sb_putc(sb, '[');
        for (int i = 0; i < n->list.len; i++) {
            if (i)
                sb_putc(sb, ',');
            node_ast_json(sb, n->list.items[i]);
        }
        sb_putc(sb, ']');
        put_line(sb, n->line);
        break;
    }
    sb_putc(sb, '}');
}

char *node_to_json(Node *n)
{
    SBuf sb;
    sb_init_buf(&sb);
    node_ast_json(&sb, n);
    char *res = sb.buf;
    sb.buf = NULL;
    sb_free(&sb);
    return res;
}
