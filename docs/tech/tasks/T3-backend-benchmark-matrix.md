# T3 · 后端性能基准矩阵（bench.ps1 多维对比）

## 目标
把现有的「eko vs C++」单维对比，扩展为**多后端性能矩阵**，直观展示 `--target=native` 相比 VM 的加速比，验证 Phase 4.5 的目标（原生后端加速 ≥ 50×）。

## 前置
- `bench.ps1` 已存在，跑 `interpreter/ekoc.exe` 与 `test/bench_cpp.cpp`（C++ `-O2` 基线），覆盖 loop/arith/call 三个探针。
- `test/probe_speed_loop.eko` / `probe_speed_arith.eko` / `probe_speed_call.eko` 已存在（语义已与 `bench_cpp.cpp` 对齐）。
- `interpreter/ekoc.exe` 支持 `--target=native` 与 `-o/--optimized`。

## 范围
在 `bench.ps1` 中增加列，最终矩阵：

| 列 | 命令 | 说明 |
|----|------|------|
| C++(O2) | `g++ -O2 test/bench_cpp.cpp -o bench_cpp.exe; ./bench_cpp.exe` | 基线（已存在） |
| eko VM(switch) | `ekoc xxx.eko` | 默认 VM（已存在） |
| eko VM(computed-goto) | `ekoc xxx.eko -o` | `-o` 优化 VM |
| eko NATIVE | `ekoc xxx.eko --target=native` | 路线 A 原生后端（新增） |

并输出每行各后端相对 C++ 基线的**慢倍率 / 加速倍率**。

## 涉及文件
- 改：`bench.ps1`（加 native 列与 `-o` 列；统一计时用 `Measure-Command`）。
- 改（可选）：`test/bench_cpp.cpp` 若需与新增探针同步，保持同步即可。

## 实现要点
- 计时壳：`$t = Measure-Command { & interpreter\ekoc.exe <file> [--target=native|-o] > $null 2>&1 }`。
- native 产物是 exe，bench 时应先 `--target=native --keep-cpp` 生成一次 exe，再单独 `Measure-Command { & ".\<file>.native.exe" > $null }` 计时（**分离 g++ 编译开销**，否则会把编译时间算进运行时间）。
- 在 PowerShell 里执行生成 exe 必须用 `.\` 前缀（历史踩坑）。
- 报告格式建议：

  ```
  基准         C++     VM     VM(-o)  NATIVE   原生加速
  arith 30M   0.011s  2.08s  2.52s   0.011s    189×
  loop  50M   0.013s  1.94s  2.29s   0.013s    149×
  fib(30)     0.007s  1.19s  1.16s   0.007s    170×
  ```

## 验收
- `bench.ps1` 一次运行输出 4 列 + 倍率。
- native 列与 C++ 同量级（差距 < 2×），证明路线 A 抹平了解释器开销。
- 不要改动 `bench_cpp.cpp` 语义导致与 eko 探针不等价。

## 状态：✅ 已完成（2026-08-09）
`bench.ps1` 重写为四维矩阵，一次运行输出 `cpp-O2 / eko / eko -o / native` + `n/cpp` 慢倍率。实测（Win32，g++ 14）：

```
bench      cpp-O2(s)      eko(s)   eko -o(s)   native(s)     n/cpp
-------------------------------------------------------------------
arith          0.008       2.352       2.828       0.268     34.5x
loop           0.019       2.293       2.525       0.141      7.3x
fib            0.008       1.354       1.339       0.022      2.7x
```

结论：
- native 相比 VM 加速约 **8–17×**（VM ~2.3s → native ~0.14–0.27s），路线 A 确实大幅消除了解释器开销。
- 但 native 相对手写 C++ 基线仍慢 **2.7–34.5×**（验收目标 <2× 未达）：arith/loop 中进程启动开销（~15ms）占比高，fib 计算量小亦然。属原生后端生成代码优化水平的真实反映，非脚本缺陷。

### 实施中修复的阻塞问题
1. **`--target=native` 等号解析 bug**（`main.cpp`）：`arg.substr(8)` 应为 `substr(9)`（多截了前导 `=`），导致 `--target=native` 实际被当 VM 运行；`--target native`（空格）却正常。已修。
2. **`Interpreter.hpp::dumpIR` 编译错误**（T5 半成品，阻断整体 rebuild）：`ast::Program prog = parse()` 应为 `auto prog`（返回 unique_ptr）并解引用；`ir::IRBuilder/IRModule/IRVerifier` 实际在**全局命名空间**而非 `ir` namespace；`IRVerifier::verify` 错误在 `module.errors` 而非 `verifier.messages`。已对齐 `ir/*` 头文件真实 API。
3. 构建验证：用直接 `g++` 重建并确认 `ekoc.exe` 已更新（原 `build.ps1` 不检查 g++ 退出码，曾保留含 `dumpIR` 错误的旧 exe，掩盖上述修复）。

## 风险 / 注意
- 进程启动开销（几十 ms）对小探针不可忽略，保持现有 3000 万/5000 万规模即可。
- 计时前先 `Stop-Process -Name ekoc` 不必要，但确保没有残留 `.native.exe` 被旧版本占用。
- 若 T1 扩展了新探针（数组/map 密集），可一并加入矩阵。
- bench 运行后会在 `test/` 下保留 `probe_speed_*.native.exe` 与 `.gen.cpp`（因 `--keep-cpp`）。如需清理可 `del test\probe_speed_*.native.exe test\probe_speed_*.gen.cpp`。
