#ifndef CASML_SCHED_FIBER_ASAN_H
#define CASML_SCHED_FIBER_ASAN_H

/*
 * ASan fiber 注解（R3-2/T3 定案：方案 A——r3-2 §7）。
 *
 * 为什么：ASan 以线程为单位记录栈区间（stack_begin_/end_），swapcontext 切到 G 栈后 ASan 仍以
 * 切出线程的栈为"当前栈"，栈溢出报告 / __asan_handle_no_return 的解染范围会算错，fake stack
 * （detect_stack_use_after_return）也会跨 fiber 串用。官方接口是成对的 fiber 注解：
 *   切出方：start_switch_fiber(&save, 新栈底, 新栈长) → swapcontext → 回到此处后 finish_switch_fiber(save)
 *   切入方（新 fiber 首次进入）：finish_switch_fiber(NULL, &旧栈底, &旧栈长)——补完切出方开启的那次切换，
 *            并取得切出方栈区间，供本 fiber 退出时 start_switch_fiber(NULL, 旧栈底, 旧栈长) 回切。
 * 这样新建上下文（makecontext）与首次切换都被 ASan 正确覆盖，不必退化为"切换类测试只开 LSan"（方案 B）。
 *
 * weak 声明：非 ASan 构建（含 TSan——TSan 另有 __tsan_* fiber API，本头不接）下符号为 NULL，运行期判空跳过。
 * 契约：凡切入 G 栈的代码（T5 switchto / 测试泵）必须经本头注解，否则 trampoline 内的 finish 会触发
 *       ASan "finishing a fiber switch that has not started" 而终止。
 */

#include <stddef.h>

void __sanitizer_start_switch_fiber(void **fakestacksave, const void *bottom, const void *size)
    __attribute__((weak));
void __sanitizer_finish_switch_fiber(void *fakestacksave, const void **bottom_old, const void **size_old)
    __attribute__((weak));

/* 切出当前 fiber：save 为 NULL 表示本 fiber 将亡（不保存 fake stack）；bottom/size 为切入方栈区间。 */
static inline void fiber_asan_switch_away(void **save, const void *bottom, size_t size)
{
    if (__sanitizer_start_switch_fiber != NULL) {
        __sanitizer_start_switch_fiber(save, bottom, (const void *)size);
    }
}

/* 切入（切回）当前 fiber：save = 切出时保存值；新 fiber 首次进入传 NULL，并从 bottom_old/size_old 取切出方栈区间。 */
static inline void fiber_asan_switch_in(void *save, const void **bottom_old, size_t *size_old)
{
    if (__sanitizer_finish_switch_fiber != NULL) {
        const void *b = NULL;
        const void *s = NULL;
        __sanitizer_finish_switch_fiber(save, &b, &s);
        if (bottom_old != NULL) {
            *bottom_old = b;
        }
        if (size_old != NULL) {
            *size_old = (size_t)s;
        }
    }
}

#endif /* CASML_SCHED_FIBER_ASAN_H */
