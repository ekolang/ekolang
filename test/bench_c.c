// bench_c.c —— 纯 C 基准，与 test/probe_speed_*.eko 语义等价。
// 编译: gcc -O2 -o bench_c.exe bench_c.c
// 用法: bench_c.exe loop|arith|fib|str|str12
//
// 方法学要点（很重要，否则对比没有意义）：
//   · 迭代上限从 volatile 读入（rt_count）——阻止 -O2 把循环做封闭式求解
//     （loop 归约成 i=N、arith 用高斯公式直算）。
//   · 循环体里写 volatile sink ——阻止整段循环被死代码消除。
// 这两条缺一不可；否则 C 侧会被优化成 O(1)，得到几百倍的虚高倍率。
#include <stdio.h>
#include <string.h>

static volatile long long sink = 0;

static long long fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }

static long long rt_count(long long v) {
    volatile long long vv = v;
    return vv;
}

int main(int argc, char** argv) {
    if (argc < 2) { fprintf(stderr, "usage: bench_c loop|arith|fib|str|str12\n"); return 1; }
    const char* w = argv[1];
    if (strcmp(w, "loop") == 0) {
        long long N = rt_count(50000000LL);
        long long i = 0;
        while (i < N) { i = i + 1; sink = i; }
        printf("%lld\n", i);
    } else if (strcmp(w, "arith") == 0) {
        long long N = rt_count(30000000LL);
        long long i = 0, s = 0;
        while (i < N) { s = s + i; i = i + 1; sink = s; }
        printf("%lld\n", s);
    } else if (strcmp(w, "fib") == 0) {
        long long r = fib(30);
        sink = r;
        printf("%lld\n", r);
    } else if (strcmp(w, "str") == 0) {
        static volatile char va[4] = "ab";
        static volatile char vb[4] = "cd";
        char a[4], b[4], t[16];
        a[0]=va[0]; a[1]=va[1]; a[2]=0;
        b[0]=vb[0]; b[1]=vb[1]; b[2]=0;
        long long N = rt_count(5000000LL);
        long long i = 0, n = 0;
        while (i < N) {
            strcpy(t, a); strcat(t, b);
            n = (long long)strlen(t);
            sink = n;
            i = i + 1;
        }
        printf("%lld\n", n);
    } else if (strcmp(w, "str12") == 0) {
        static volatile char va[16] = "abcdefghijkl";
        static volatile char vb[8] = "mnop";
        char a[16], b[8], t[32];
        for (int k = 0; k < 12; ++k) a[k] = va[k];
        a[12] = 0;
        b[0]=vb[0]; b[1]=vb[1]; b[2]=vb[2]; b[3]=vb[3]; b[4]=0;
        long long N = rt_count(2000000LL);
        long long i = 0, n = 0;
        while (i < N) {
            strcpy(t, a); strcat(t, b);
            n = (long long)strlen(t);
            sink = n;
            i = i + 1;
        }
        printf("%lld\n", n);
    } else { fprintf(stderr, "unknown: %s\n", w); return 1; }
    return 0;
}
