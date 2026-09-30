# native 后端可执行性核实报告

**核实日期**：2026-09-30
**核实范围**：只读调查 + 一次独立构建验证。**未改动任何引擎源码**，未跑全量 72 例。
**构建目录**：`C:\poject\litematica-preview\ekolang\build\agent-nativeprobe\`（保留，未删）

---

## 结论速览

**结局 = (a) 一次编过。** native 这条路是通的，能稳定产出独立可执行文件。

| 验证项 | 结果 |
|---|---|
| 手工 g++ 编编译器 | ✅ exit=0，产出 1.22 MB `ekoc-probe.exe` |
| `--target=native` 编 `.eko` | ✅ exit=0，产出 94 KB `.native.exe` |
| 产物是独立 PE 可执行文件 | ✅ MZ + `PE\0\0`，Machine=0x8664 (x86-64) |
| 脱离 ekoc 直接运行 | ✅ 输出与 VM 后端逐字节一致 |
| 三个用例（函数/递归/import/map） | ✅ 全部与 VM 一致 |
| **CMake 官方构建** | ❌ **链接失败，缺 `-lws2_32`** ← 唯一真问题 |

---

## 1. native 构建链到底存不存在

### 结论：存在，但是**运行时 AOT** 形态，不是独立链接 target

这一点必须先说清楚，否则会误判成「没有构建目标」。

### 1.1 构建脚本里有没有 native 专属 target

`CMakeLists.txt` 一共只定义 3 个 target：

| target | 源码 | 说明 |
|---|---|---|
| `eko` | `interpreter/*.cpp`（GLOB，排除 `interpreter.cpp` / `test_struct.cpp`） | **eko 编译器本体** |
| `eko_test_runner` | `test/test_runner.cpp` | 测试运行器 |
| `eko_unit_test` | `test/unit_test_main.cpp` | C++ 单元测试 |

实测 `cmake --build <dir> --target help` 输出：

```
eko: phony
eko.exe: phony
eko_test_runner: phony
eko_test_runner.exe: phony
eko_unit_test: phony
eko_unit_test.exe: phony
all: phony
```

**没有 native 专属 target —— 但这是正确的，不是缺陷。**

原因：native 是 AOT，**编译器在运行时现场生成 C++ 再调 g++**。所以 native 后端不是一个要被链接的库/target，而是被编译进 `eko` 编译器里的代码。对「编译一个 `.eko`」这个动作来说，不存在「native target」，只有「用 `eko` 跑一次 `--target=native`」。

### 1.2 NativeBackend 是头文件内嵌还是有配套 .cpp

**纯头文件内嵌（header-only），没有配套 .cpp。**

`interpreter/backends/` 目录实测只有 2 个文件：

| 文件 | 大小 | 性质 |
|---|---|---|
| `NativeBackend.hpp` | 120,764 字节 | 后端实现，class 定义 + 全部方法内联在类体内 |
| `eko_runtime.h` | 67,240 字节 | 生成的 C++ 依赖的运行时（`EkoValue` / 算术 / socket / 线程 / defer 栈） |

**注意**：`eko_runtime.h` **不是**编译进 `eko` 的。它是被生成出来的 `.gen.cpp` `#include` 的（见下方 1.3）。它只有 `inline` 定义，自己不产生目标文件。

引用点：

- `interpreter/Interpreter.hpp:31` — `#include "backends/NativeBackend.hpp"`
- `interpreter/main.cpp:16` — `#include "backends/NativeBackend.hpp"`
- `interpreter/main.cpp:29` — `return backends::NativeBackend::generate(source, cppPath, errMsg, srcDir);`

### 1.3 实际的两段式构建链

**第一段：编出编译器 `eko`**

`build.ps1:11-16` 里的权威命令（与 CMake 等价）：

```bat
g++ -std=c++17 -Wall -Wextra -O2 -Iinterpreter ^
    -DEKO_VERSION_MAJOR=0 -DEKO_VERSION_MINOR=1 -DEKO_VERSION_PATCH=0 ^
    -o interpreter\ekoc.exe ^
    interpreter\main.cpp ^
    interpreter\console\console.cpp ^
    -lws2_32
```

> `-lws2_32` 不能省：`interpreter/runtime/` 的 NetPoller / Syscall / Hook 用了 winsock2（`WSAPoll` / `socket` / `bind` / `accept` / `connect`）。Linux 上不需要，MinGW 下必须显式链。`build.ps1:8-10` 已按平台条件处理。

**第二段：编出某个 `.eko` 的原生可执行文件**

`main.cpp:329-331` 里编译器**运行时**拼出并执行这条命令：

```bat
g++ -std=c++17 -O2 -Iinterpreter/backends -o "<out>/<stem>.native.exe" "<out>/<stem>.gen.cpp" -lws2_32
```

用户侧的完整命令行：

```bat
eko --target=native [--no-cache] [--artifacts <dir>] <file.eko>
```

- `--no-cache` — 跳过字节码缓存，回归测试必加
- `--artifacts <dir>` — 指定产物目录（`.gen.cpp` / `.native.exe` 都落这儿）。**强烈建议给**，否则默认落系统临时目录或源文件旁边，差分回归里会互相撞
- `--emit-cpp` — 只生成 C++ 不编译，定位 codegen 问题用

⚠️ **`-Iinterpreter/backends` 是相对路径**，所以 `eko` 必须**在 `ekolang/` 仓根目录下执行**，否则 g++ 找不到 `eko_runtime.h`。这是当前实现的一个隐性约束。

### 1.4 产物形态

以 `test/func_full.eko` 为例：

| 产物 | 规模 | 说明 |
|---|---|---|
| `func_full.gen.cpp` | 123 行 / 2,896 字节 | 生成的 C++，开头是 6 个标准 include + `#include "eko_runtime.h"` |
| `func_full.native.exe` | 94,032 字节 | 真正的 x86-64 PE 可执行文件 |

生成的 C++ 是**直接的 C++ 源码翻译**（不是字节码解释器的包装）——`func_full.eko` 的 `fib` / `fact` / `greet` 三个函数直接变成 `EkoValue fib(EkoValue n)` 这样的 C++ 函数，无解释器、无字节码数组、无 dispatch 循环。

---

## 2. 试编一次 —— 真实结果

### 2.1 编译器本体

```
$ g++ -std=c++17 -O2 -Iinterpreter -DEKO_VERSION_MAJOR=0 -DEKO_VERSION_MINOR=1 \
      -DEKO_VERSION_PATCH=0 -o build/agent-nativeprobe/ekoc-probe.exe \
      interpreter/main.cpp interpreter/console/console.cpp -lws2_32
exit=0
```

产物：`ekoc-probe.exe`，1,222,831 字节。

**没有 error。** 只有 warning，全部来自 VM 的 computed-goto 调度（`goto *dispatch_table[op]`），形如：

```
interpreter/vm/VMOptimized.hpp:706:5: warning: jump to label 'op_move'
  706 |     op_move: {
interpreter/vm/VMOptimized.hpp:584:28: note:   as a possible target of computed goto
interpreter/vm/VMOptimized.hpp:774:13: note:   does not destroy 'sb'
  771 |             std::string sb = valueToString(registers[b]);
```

这是 C++ 标准对「跳进另一个块而绕过非平凡对象构造/析构」的固有警告，线程化 dispatch 的正常产物，不影响正确性。**与 native 后端无关。**

### 2.2 native 路径 —— 三个用例

全部在 `build/agent-nativeprobe/artifacts/` 下产出，**输出与 VM 后端逐字节一致**。

**用例 1：`test/func_full.eko`**（函数 / 递归 / while 循环 / return）

```
$ ekoc-probe --target=native --no-cache --artifacts build/agent-nativeprobe/artifacts test/func_full.eko
exit=0
55
120
42
产物目录: build\agent-nativeprobe\artifacts
```

VM 对照输出：`55 / 120 / 42` ✅ 一致

**脱离 ekoc 独立运行产物**：

```
$ build/agent-nativeprobe/artifacts/func_full.native.exe
55
120
42
exit=0
```

**PE 头校验**（证明是真二进制，不是脚本/包装）：

```
前2字节 = MZ
PE 头偏移 = 0x80   签名 = PE\0\0
Machine = 0x8664   (x86-64)
```

**用例 2：`test/test_import.eko`**（走 `import "math"` 模块加载 / 模块前缀重命名路径）

```
$ ekoc-probe --target=native --no-cache --artifacts ... test/test_import.eko
exit=0
30
3
```
VM 对照：`30 / 3` ✅ 一致

**用例 3：`test/test_map_order.eko`**（map 字面量 / 哈希桶顺序 / map 遍历 / map 成员访问 / 18 键桶冲突）

```
$ ekoc-probe --target=native --no-cache --artifacts ... test/test_map_order.eko
exit=0
d2 {a: 1, b: 2}
d3 {x: 1, y: 2, z: 3}
...
b b0 10
b b1 11
b a0 0
```
VM 对照：40 行输出 ✅ **逐字节一致**（含 `words {beta: 2, gamma: 3, delta: 4, alpha: 1}` 这种非插入序的哈希桶顺序，native 侧复刻了 VM 的 16 桶 + `hash*31` + 头插法）

### 2.3 单例 g++ 耗时

`test/min2.eko`（最小用例），连跑 3 次：

```
第1次: 3.62s
第2次: 3.09s
第3次: 3.07s
```

与另一条线记录的「每例约 3.4s」吻合。72 例 × 3.4s ≈ **245 秒**（纯 g++ 时间，不含 VM 对照）。

---

## 3. 发现的唯一真问题：CMake 官方构建链接失败

### 第一处错误原文

```
$ cmake -S . -B build/agent-nativeprobe/cmake
$ cmake --build build/agent-nativeprobe/cmake --target eko -j 4
[1/6] Building CXX object CMakeFiles/eko.dir/interpreter/main.cpp.obj
...
C:/Environment/cpp/mingw64/.../ld.exe: CMakeFiles/eko.dir/interpreter/main.cpp.obj:main.cpp:(.text$_ZN3eko14setNonBlockingEy[_ZN3eko14setNonBlockingEy]+0x31): undefined reference to `__imp_ioctlsocket'
```

`ninja: build stopped: subcommand failed.`
`build exit=1`

### 性质判定：**不是缺 native 构建目标，是构建脚本缺一个链接库**

`NativeBackend` 本身、生成的 C++、native 运行时**全部正常**。问题纯粹在 `CMakeLists.txt`。

**根因**：`CMakeLists.txt` 全文**没有出现过** `ws2_32`、`winsock` 或 `target_link_libraries` 任何一个：

```
$ Select-String -Path CMakeLists.txt -Pattern 'ws2_32|winsock|target_link'
（无输出）
```

而 `build.ps1:10` 有，且带解释注释。所以「CMake 能编、手工 g++ 也能编、build.ps1 也能编」——**只有 CMake 这条路断了**。

**32 处 undefined reference，19 个不同符号**，全部是 winsock2：

```
__imp_accept  __imp_bind  __imp_closesocket  __imp_connect
__imp_freeaddrinfo  __imp_getaddrinfo  __imp_getsockname
__imp_htonl  __imp_htons  __imp_ioctlsocket  __imp_listen
__imp_ntohs  __imp_recv  __imp_send  __imp_setsockopt
__imp_socket  __imp_WSAGetLastError  __imp_WSAStartup
WSAPoll
```

来源全是 `interpreter/runtime/`（`eko::setNonBlocking` / `wouldBlockLast` / `NetPoller::loop` / `sockRead` / `sockWrite` / `netDial`）——**即 VM 侧的网络运行时，与 native 后端无关**。native 的 socket 走的是 `eko_runtime.h` 里另一套实现。

### 修复方案已验证（未提交，按约定只报告不改）

**关键坑：`-lws2_32` 必须排在 objects 之后**，否则链接失败。

我实测了三种配置：

| 配置 | 结果 |
|---|---|
| 默认（CMakeLists 原样） | ❌ 32 处 undefined reference |
| `-DCMAKE_EXE_LINKER_FLAGS=-lws2_32` | ❌ **仍然失败** |
| `-DCMAKE_CXX_STANDARD_LIBRARIES=-lws2_32` | ✅ **成功**，产出 5.73 MB `eko.exe` |

第二种失败的原因，从生成的 `build.ninja` 能直接看出来：

```
build bin/eko.exe: CXX_EXECUTABLE_LINKER__eko_ ... console.cpp.obj ... main.cpp.obj
  LINK_FLAGS = -lws2_32
  LINK_LIBRARIES = -lkernel32 -luser32 ... -ladvapi32
```

`LINK_FLAGS` 排在 `.obj` **之前**，配合 `--as-needed` 就把库丢掉了；`LINK_LIBRARIES` 才排在之后。

**所以建议的修法是在 `CMakeLists.txt` 加 `target_link_libraries`（而不是动 EXE_LINKER_FLAGS）**：

```cmake
if(WIN32)
    # interpreter/runtime/ 的 NetPoller / Syscall / Hook 用了 winsock2
    # （WSAPoll、socket、bind、listen、accept、connect）。
    # Linux 上不需要，MinGW/MSVC 下必须显式链。
    # 必须用 target_link_libraries 而不是 EXE_LINKER_FLAGS：后者排在
    # objects 之前，配合 --as-needed 会被丢弃（实测已验证）。
    target_link_libraries(${PROJECT_NAME} PRIVATE ws2_32)
endif()
```

三处 target 都要加（`eko` / `eko_test_runner` / `eko_unit_test`），因为三者都会链到 `Interpreter.hpp`。

### 端到端闭环验证

用加了 `-lws2_32` 的全新 CMake 产物（`cmake3/`，从零 configure + build，非增量）跑完整 native 链：

```
$ cmake3/bin/eko.exe --version
ekoc 0.1.0

$ cmake3/bin/eko.exe --target=native --no-cache --artifacts build/agent-nativeprobe/artifacts2 test/func_full.eko
exit=0
55
120
42

$ build/agent-nativeprobe/artifacts2/func_full.native.exe
55
120
42
exit=0
```

**从「CMake configure」到「独立 exe 运行」全链路打通。**

---

## 4. 结论与提醒

### 对「native 路通不通」的回答

**通。** 不是设计中的骨架，是能实际产出可执行文件的完整实现。三个覆盖不同代码路径的用例（普通函数/递归/循环、`import` 模块加载、map 字面量与遍历）全部一次编过、运行结果与 VM 后端逐字节一致。

**「native 至今一次没跑过全量」是测试覆盖问题，不是能力问题。** 单例 3.1–3.6s，全量 72 例约 245 秒，成本完全可承受。

### 唯一待修项

`CMakeLists.txt` 缺 `ws2_32` 链接，导致官方 CMake 入口在 Windows/MinGW 上**编不出 `eko` 编译器**。

**影响面**：不影响 native 后端本身（手工 g++ 和 `build.ps1` 都能编），但会让任何「按标准 CMake 流程构建」的人直接卡住，且报错信息（32 个 winsock undefined reference）与真实原因（少一个链接库）相距很远。

**已验证修法**，见 3. 节。**我没有动手** —— 按约定，改动交由持有 git 写权限的那条线。

### 使用 native 时的两个隐性约束

1. **必须在 `ekolang/` 仓根执行 `eko`**。运行时拼的 g++ 命令用了相对 include 路径 `-Iinterpreter/backends`（`main.cpp:329`）。
2. **务必显式传 `--artifacts <dir>`**。默认落系统临时目录 `eko-native-<pid>/` 或源文件旁边；差分回归里不隔离会互相撞 exe 锁——这正是历史上「37/84 全红但单跑全过」那批假失败的来源（`main.cpp:310-318` 有详细记录）。

---

## 附：本次核实留下的产物

`build/agent-nativeprobe/` 全部保留，未清理：

| 路径 | 说明 |
|---|---|
| `ekoc-probe.exe` | 手工 g++ 编出的编译器，1.22 MB |
| `artifacts/` | 手工编出的 3 个用例的 `.gen.cpp` + `.native.exe` |
| `artifacts2/` | CMake3 产物编出的 `func_full` 的 `.gen.cpp` + `.native.exe` |
| `cmake/` | CMake 默认配置（**链接失败**，留作错误证据） |
| `cmake2/` | `EXE_LINKER_FLAGS` 配置（**仍失败**，留作顺序问题的证据） |
| `cmake3/` | `STANDARD_LIBRARIES` 配置（**成功**），含可用的 `bin/eko.exe` |
| `*.log` | 全部真实编译器输出 |
