// C++ 基准：与 test/probe_speed_*.eko 语义等价，用于跨语言速度对比
// 编译: g++ -std=c++17 -O2 -o test/bench_cpp.exe test/bench_cpp.cpp
// 用法: bench_cpp.exe <loop|arith|fib>
#include <iostream>
#include <string>

int fib(int n) {
    if (n < 2) return n;
    return fib(n - 1) + fib(n - 2);
}

int main(int argc, char** argv) {
    if (argc < 2) { std::cerr << "usage: bench_cpp loop|arith|fib\n"; return 1; }
    std::string which = argv[1];

    if (which == "loop") {
        // 用 volatile 防止编译器把空循环优化掉，保持与 eko 等价的实际执行量
        volatile long long sink = 0;
        long long i = 0;
        while (i < 50000000LL) { i = i + 1; sink = i; }
        std::cout << i << "\n";
    } else if (which == "arith") {
        long long i = 0, s = 0;
        while (i < 30000000LL) { s = s + i; i = i + 1; }
        std::cout << s << "\n";
    } else if (which == "fib") {
        std::cout << fib(30) << "\n";
    } else {
        std::cerr << "unknown bench: " << which << "\n";
        return 1;
    }
    return 0;
}
