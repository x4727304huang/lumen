/*
 * lumen_c/ast.h — LUMEN 抽象语法树（C99）
 *
 * 与 lumen.py 的 AST JSON 一一对应（字段名、节点种类都一样），这样
 * tools/diff_golden.py 可以直接把 C 端 dump 的 AST 与 golden/ast.json
 * 做深比较。
 *
 * 节点种类（与 Python 完全一致）：
 *   Program
 *   Bind Reassign Print ExprStmt FuncDef Return Break Continue If While Each Empty
 *   Number Str Bool Nil Name List Record Lambda
 *   Field Index Call Unary Logical Binary HostCall
 */
#ifndef LUMEN_C_AST_H
#define LUMEN_C_AST_H

#include <stdint.h>

#include "val.h"

typedef enum {
    N_PROGRAM = 0,
    N_BIND, N_REASSIGN, N_PRINT, N_EXPRSTMT, N_FUNCDEF, N_RETURN,
    N_BREAK, N_CONTINUE, N_IF, N_WHILE, N_EACH, N_EMPTY,
    N_NUMBER, N_STR, N_BOOL, N_NIL, N_NAME, N_LIST, N_RECORD, N_LAMBDA,
    N_FIELD, N_INDEX, N_CALL, N_UNARY, N_LOGICAL, N_BINARY, N_HOSTCALL
} NKind;

typedef struct Node Node;

/* 语句列表 */
struct NodeList {
    Node **items;
    int len;
    int cap;
};

/* If 的一个分支 */
typedef struct {
    Node *cond;
    Node *body;      /* N_PROGRAM 容器（对应 Block 的 body） */
} Branch;

typedef struct {
    Branch *items;
    int len;
    int cap;
} BranchList;

/* 记录字面量的一项 */
typedef struct {
    char *key;
    Node *val;
} RecItem;

typedef struct {
    RecItem *items;
    int len;
    int cap;
} RecItemList;

struct Node {
    NKind kind;
    int line;

    /* 通用字段（按 kind 取用） */
    char *name;          /* Bind/Reassign/FuncDef/Name/Field/Unary op/Logical op/Binary op/HostCall name */
    Node *a;             /* 一元/二元左、If 的 else、While cond、Each iter、Field.obj、Index.obj、Call.callee、Lambda body */
    Node *b;             /* 二元右、Index.index */
    NodeList list;       /* Program/Bock.body、List.items、Call.args、FuncDef.body */
    BranchList branches; /* If */
    RecItemList entries; /* Record */
    char **params;       /* FuncDef / Lambda 的形参名 */
    int nparams;
    int nparams_cap;
    LVal *value;         /* Number/Str/Bool 的字面值；Number 用 value（int/float）；Str 用 strv */
    char *strv;          /* Str 的字面字符串（UTF-8） */
    char *form;          /* FuncDef: "arrow" / "prefix" */
};

Node *node_new(NKind k, int line);
void node_free(Node *n);
int nodelist_push(NodeList *l, Node *n);
int branchlist_push(BranchList *l, Branch b);
int recitem_push(RecItemList *l, const char *key, Node *val);
int node_add_param(Node *fn, const char *name);
const char *nkind_name(NKind k);

/* 把 AST dump 成 JSON（与 lumen.py ast 输出同形状），调用者 free */
char *node_to_json(Node *n);
void node_ast_json(SBuf *sb, Node *n);

#endif /* LUMEN_C_AST_H */
