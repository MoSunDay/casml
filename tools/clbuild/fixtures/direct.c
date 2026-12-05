/*
 * clbuild audit fixture：tier 直通契约审计用的自由 C 文件（plans/02 §1.1）。
 * 无 #include、无外部依赖，任何 cc 都能直接 -c 编译；
 * 审计时同一文件以同名 direct.c 拷入 build/audit/{tier,manual}，保证 .o 的 STT_FILE 一致。
 */
static int sum_to(int n)
{
    int total = 0;
    for (int i = 1; i <= n; i++) {
        total += i;
    }
    return total;
}

int tier_direct_checksum(int n)
{
    return sum_to(n) ^ 0x5a;
}
