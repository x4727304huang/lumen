/*
 * lumen_c/json.h — JSON 解析 / 序列化（C99，只用标准库）
 *
 * 序列化已经由 val.c 的 lval_json() 提供（与 Python 的
 * json.dumps(..., ensure_ascii=False) 逐字节一致）。
 * 这里补上**解析**：把 JSON 文本读成 LVal，供
 *   * CLI 的 run <file> <request-json>
 *   * 应用宿主的数据文件 shuju/kangfu.json
 *   * ku.beifen / ku.huifu 的快照往返
 * 使用。
 *
 * 语义对齐 Python 的 json.loads：
 *   * 对象 → 记录（保持键出现顺序）
 *   * 数组 → 列表
 *   * 整数形式的数字 → int，带小数点/指数的 → float（整值会归一化）
 *   * true/false → 布尔，null → void
 *   * 字符串支持 \" \\ \/ \b \f \n \r \t \uXXXX（含代理对）
 */
#ifndef LUMEN_C_JSON_H
#define LUMEN_C_JSON_H

#include <stdint.h>

#include "val.h"

/* 解析 JSON 文本。成功返回新值（引用计数 +1），失败返回 NULL 并写 errmsg。 */
LVal *json_parse(const char *text, const char **errmsg);

/* 便捷：带默认错误输出 */
LVal *json_parse_or_null(const char *text);

/* 读取一个 JSON 文件（自动剥 BOM）。失败返回 NULL。 */
LVal *json_read_file(const char *path);

/* 原子写一个 JSON 文件（先写 .tmp 再替换）。成功返回 1。 */
int json_write_file(const char *path, LVal *value);

#endif /* LUMEN_C_JSON_H */
