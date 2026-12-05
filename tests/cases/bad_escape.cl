/* bad_escape.cl —— 负例：cl$ 后不是 4 个上下文关键字拼写之一 → E004（位置报 cl$foo 起点）。 */
int cl$foo = 0;
