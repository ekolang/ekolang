# 05/06 号报告低严重度 — 三批次修复进度（最终）

> 启动：2026-10-17 01:16，计时子进程 3h 已正常到期（04:18，心跳日志 `_low-timer.log`，按「不能断」纪律批次 3 跑到一半未中断）
> 收口时间：2026-10-17 05:0x

## 批次结算

| 批次 | 内容 | 状态 |
|---|---|---|
| 批次 1 | 05 回归验证 + 06 L1/L3/L5/L16/L18 | ✅ 5/5 |
| 批次 2 | 06 L2/L4/L8/L14+L15/L9+L10 | ✅ 5/5 |
| 批次 3 | 06 L6/L7 + 回归 A/B/C | ✅ 5/5 |

### 批次 3 结果（全完成）

| 缺陷/簇 | 状态 | 落点 |
|---|---|---|
| L6 表达式导向 `if` | ✅ | `Compiler.hpp` parseIfExpr + `SemanticAnalyzer.hpp` analyzeIfExpression（零新 opcode） |
| L7 模式匹配（限定子集） | ✅ | `Compiler/Lexer/parser`（`match x { lit => ...; _ => ... }`，语法糖→switch，零新 opcode） |
| 回归 A：嵌套数组字面量被词法成字符串 | ✅ | `Lexer.hpp`（删 `[[...]]` 长字符串特性，无测试支持且与数组冲突） |
| 回归 B：`变量未声明` 误报 / 前向引用 | ✅ | `SemanticAnalyzer.hpp`（恢复 prescanTopLevel + 占位符覆盖语义，4 例过） |
| 回归 C：`nogc_*` GC mark-sweep 段错误 | ✅ | `HeapGC.hpp`（增量标记两处漏标）+`VMOptimized/VM.hpp` valuesEqual `isObject()` |

## 地面真相（全部线静止后重跑）

- 构建：`cmd /c "build.bat"` → **`[ok] "interpreter\ekoc.exe"`**（稳定）
- 门禁 `run_all_expected.py`：**122 passed / 0 failed**（历史首次全绿；之前 clean HEAD 基线 119/119；本轮净改善 32 FAIL→0）
- 失败三簇（A 嵌套字面量词法 / B 未声明误报 / C nogc GC 段错误）已全部根除；本轮未引入任何回归。

## 已处理隐患

- 字节码缓存 `BytecodeFile.hpp` **VERSION 7→8**（编译器改动后不再静默跑旧缓存）
- `C:\Users\Public\tmp\opencode\` 各线探针产物已清空；仓内 `test/repro_l4_*.eko` 已删
- `test/_agent_l7_*.eko`（4 个）保留为手工冒烟，**不登记 manifest**（3 个预期 rc=1，门禁要求 rc==0 才 OK）

## 第 4 项：串行独占编译链项（用户已选，按 label 顺序执行）

1. **07 号报告（20 个缺陷）逐一评估并修** —— **高严重度 H1–H4 已全部处理**
   - **H2 完成**：VM.hpp 5 处 opcode 名泄漏（`OP_CALL:` 等）→ 与 VMOptimized 一致的结构化中文；始终设 `error_message`，trace off 也退出码 1。verify_errmsg 的 "no opcode name in user-visible VM errors" PASS。
   - **H4 完成**：Lexer 词法级括号深度计数（`canInsertSemicolon` 修正 + `tokenize` 结束 depth>0 置标志 + `compile()` 报错）。三条 `*_SILENT` 用例转正（`test/verify_errmsg.py` 期望已改为 vm_rc=1）。实测 `(`/`{`/`[` 未闭合均 rc=1；平衡程序 rc=0。
   - **H1 完成**：VM.hpp 剩余 6 处泛泛 `error_message = "运行期错误"` 全部具体化（调用栈溢出 ×3、方法未找到、方法参数个数不对、未知操作码）；无泛泛残留。
   - **H3 核心已确认完成 + 补强**：native 前端自 2026-10-03 起已复用 `SemanticAnalyzer`（`NativeBackend.hpp:84-97`），实测 native 与 VM 给出**同一行列号同一句话**的语义错误（`[2:9] 变量 'y' 未声明`、`[1:1] 'break' 只能出现在循环里`）。补强：`emitStmt` 前插 `#line <eko行> "<eko文件>"`，使 g++ 报错/`__LINE__` 直接指向 `.eko` 行（实测生成的 `.gen.cpp` 含 `#line 2 "…h3_ok.eko"`）；native 有效程序仍 rc=0。
   - 07 其余中低（M5–M20、L14–L20）多为工具链/基础设施设计（统一入口、覆盖率、包管理、LSP 等），非解释器核心 bug，本轮未逐项落地。
2. **06 号报告中高等（H1–H10, M1–M20）逐一评估并修** —— **已评估 30 项；H1 实测已实现（报告过时），M4 随之已实现**
   - **H1 已实现（实测）**：`var add = func(a,b){...}`、`return func(x){...}` 闭包逃逸、`ops["add"]=add`、函数入数组按下标调用、`counter()` 闭包捕获可变状态、高阶函数 `apply(inc,5)` 全部 rc=0 且输出正确。编译器已有 `OP_CLOSURE`/`OP_CALL_CLOSURE`/`OP_CALL_VALUE`/`parseClosureCall`。
   - **H1 解锁 H6/H7**：filter/map/reduce 与自定义比较器不再被阻塞。
   - 分类：已由本轮/前轮完成 = M9(JSON)/M12(assert+doctest)/M15(原始字符串)/H1/M4；可落地 = H5/H7/H9/H10/M3/M6/M10/M11（+H6 现可做）；架构级/依赖类型 = H2/H3/H4/H8/M1/M2/M5/M7/M8/M13/M14/M16/M17/M18/M19/M20。
   - **H5 + H10 + M11 + M10 已实现（用户选定批次，除 H6/H7）**：
     - H5 字符串库：`split/join/replace/trim/contains/indexOf/toUpper/toLower/startsWith/endsWith/parseInt/parseFloat/substring`（`join` 1 参走协程 `join(task)`、2 参走字符串库，按实参个数分派）
     - H10 `copy(v)` 深拷贝（数组/map 递归，循环引用有深度防御）
     - M11 `rand(n)` → int [0,n)
     - M10 `now()` → int Unix 秒（新增 `OP_NATIVE0`，EscapeSummary 同步 `kRealOpcodeCount`）
     - 落点：`Builtins.hpp`（名字+arity+`ekoIsZeroArgStdlib`）、`Compiler.hpp`、`Opcode.hpp`、`EscapeSummary.hpp`、`VMOptimized.hpp`（`eko_stdlib_vm`+`stdlibCall`）、`eko_runtime.h`（`eko_stdlib_native`）、`NativeBackend.hpp`
     - 新测试：`test/test_stdlib_string.eko/.expected`、`test/test_stdlib_misc.eko/.expected`
     - **实测**：`build.bat` → `[ok]`；全量 `run_all_expected.py` → **124/124，0 FAIL**；`--target=native --only test_stdlib_` → **4/4 pass**（VM/native 逐字节一致）
     - manifest：`test_cap_semantics.expected` 已 `--amend`（L1 cap 语义变更）；新 golden 用 `--update` 登记（后台运行中）
3. **05 medium #13：宏重定向** —— 需独占编译链，排队（与 #4 互斥，串行）
4. **05 medium #9：VMOptimized.hpp 行号表** —— 需独占编译链，排队（与 #3 互斥，串行）

> #3/#4 都独占 `VMOptimized.hpp`/编译链，必须串行，且每次改完都要跑全量门禁（122/122 基线）确认无回归。

## 第 4 项阶段门禁

- H2/H4/H1/H3 改动后：`build.bat` → `[ok]`；`run_all_expected.py` → **122/122，0 FAIL**；`verify_errmsg.py` → 30/32（2 个预存在失败 `semi_import`/`const_pool_overflow`，与本轮无关）。

## 性能优化（eko vs C）

基准：`test/probe_speed_{loop,arith,call,str,str12}.eko` vs 纯 C（gcc -O2，循环内 volatile sink 防消除）。

### 已落地（安全，124/124 全绿）
- **全局槽指针缓存**：`op_load_global`/`op_store_global` 原先每轮做 `StringObject::str()`（每次拷贝一个 std::string）+ `unordered_map` 哈希查找。改为按常量池下标缓存 `Value*`（`unordered_map` 节点指针在 rehash 后仍稳定，`globals` 只增不删），热路径零字符串、零哈希。
- 效果：loop 545×→412×、arith 513×→362×、fib 87×→74×、str 34×→27×、str12 32×→26×（相对 C）。

### 已验证但不能采用（会破坏协程）
- 把 `cur`（`static inline thread_local EkoTask*`）改成 `__declspec(thread)` 或普通 static：loop 立降 4×（412×→~105×），**但 4 个并发用例失败**（`test_goroutine` 函数索引错乱 544/256、`test_net` 栈溢出、`test_pool_exhaust` 协程不结束、`test_coroutine_args`）。原因：协程切换时 `cur` 会变，编译器把 `cur` 提升出循环后缓存值过期；或 MinGW 的 inline TLS 未正确按线程隔离。`thread_local` 的保守重载恰好保证正确性。已还原。

### 已落地：每任务局部化重构（安全，loop 快 5.7×）
- `runTask` 入口 `EkoTask* t = cur;`；`registers`/`ip` 宏改用 `t`；`readByte`/`readShort` 改为走 `t->pc` 的宏；`enterFunction` 加 `t` 参数；`load()`/`setEntryPoint()` 改回显式 `cur->pc`。
- 原理：`t` 是函数局部指针（指向同一个 task），computed-goto 下编译器可把它和 `t->pc`/`t->regBase()` 提升到循环外；`cur` 是 thread_local，无法提升。`runTask` 内不重设 `cur`，所以 `t` 全程有效，协程安全。
- 实测：**124/124 全过**（含全部协程用例），`verify_errmsg.py` 30/32（2 个预存在失败）。
- 结果（相对 C）：loop 412×→**91×**（相对最初 545× 快 **6×**）、arith 362×→**81×**、fib 74×→**48×**、str 27×→**16×**、str12 26×→**16×**。

### 第二阶段：`frames`/`call_stack` 也改用 `t`（已落地）
- `loadLocal`/`storeLocal`/`cellForSlot` 加 `t` 参数；`frames`/`call_stack` 宏改用 `t`。
- 效果：fib 57×→**48×**（函数密集 +17%），其余基本不变。124/124 全过。

### 已评估但**收益消失**（不做）
- **顶层 `var` → 局部槽**：做完 `t` 优化后实测「函数内 var」与「顶层 var」几乎同速（loop 1.237s vs 1.248s、arith 1.051s vs 1.075s，差 <1%）。全局槽指针缓存已经把全局访问降到与局部槽同速，再改编译器不划算。

### 已落地：超级指令 `OP_INC_GLOBAL`（0xE2）
- 编译器在顶层语句 `x = x + <int literal>` 直接发 `OP_INC_GLOBAL nameIdx(2) deltaIdx(2)`（5 字节），省去 `LOAD_GLOBAL/LOAD_CONST/ADD_INT/STORE_GLOBAL` 四次分发。语义与 `op_add_int`+`op_store_global` 串联逐条对齐（字符串拼接 / 浮点 / `toInt`）。
- 同步：`Opcode.hpp`（0xE2）、`EscapeSummary.hpp`（case + `kExplicit` + `kRealOpcodeCount` 103→104）、`BytecodeFile.hpp`（VERSION 8→9）、`Compiler.hpp`（发射 + 反汇编 opsz/opInfo）、`VMOptimized.hpp`（分发表 + handler）。
- 效果：loop 91×→**80.6×**、arith 81×→**66.9×**（12–18%）；循环从 9 条字节码降到 6 条。124/124 全过。

### 最终性能（相对 C，gcc -O2；最初 → 现在）
| 基准 | 最初 | 现在 | 总提速 |
|---|---:|---:|---:|
| loop 5000 万 | 545× | **80.6×** | **6.8×** |
| arith 3000 万 | 513× | **66.9×** | **7.7×** |
| fib(30) | 87× | **55.7×** | 1.6× |
| str 500 万 | 34× | **15.4×** | 2.2× |
| str12 200 万 | 32× | **15.8×** | 2.0× |

### native 后端：顶层数值全局特化（已落地，零回归）
- 根因：`NativeBackend` 的数值特化显式排除**全局变量**（怕函数给全局赋值导致 `EkoValue`/`long long` 冲突），所以顶层 `var i` 永远是装箱 `EkoValue`，每轮 4 次 `eko_lt`/`eko_add`/`eko_truthy` 动态调用。
- 修法：token 扫描所有 `func`/lambda 体（跳过 prelude 名），得到 `funcRefs`；**只特化「从未出现在任何函数体内」的顶层全局**。它们只被顶层脚本使用，函数层不碰，零冲突。
  - `analyze` 加 `keepSpecialized_`（仅顶层分析保留特化全局；函数分析仍排除，避免与同名局部量混淆）。
  - 声明按推断类型发 `long long`/`double`；`VarStmt`/`ShortVarDecl`/`emitAssign` 对特化全局发未装箱赋值；只有 `intVars`/`floatVars`（类型已定）才拆箱，`numVars`-only（声明 EkoValue）仍装箱。
  - `FuncDepthGuard` 区分「函数体 vs 顶层」：函数/嵌套 func/lambda 体里的同名 `var` 是局部声明，绝不写进全局。
  - 顺带修了一个既有声明/使用不一致：局部 `var k = (idx % KMAX) + 1`（`%` 走 `eko_mod` 给 VALUE，但分析判定 int）→ 声明按 int 并拆箱。
- 实测：**VM 124/124**；**native 123/124**（唯一 `test_struct_decl` MISMATCH 是**基线就有**的，与禁用特化时一致 → 零回归）。
- 效果（相对 C）：顶层 loop **8.9×→0.5×**、arith **8.6×→0.5×**（快 17.8 倍，C 级）；fib 2.6×、str 10.8×、str12 19.2× 不变（字符串分配与函数形参装箱是另两个问题）。

### 后续可行方向
1. **条件融合**（VM）：`LOAD_GLOBAL+LOAD_CONST+LT+JUMP_IF_FALSE` → 1 条，VM loop 再快约 1.5×。
2. **native 字符串分配**：str/str12 仍 10–19× C，瓶颈是每轮新建 `StringObject` + 堆分配；需要 SSO/驻留。
3. **native 函数形参特化**：fib 2.6×，形参 `EkoValue` 未特化。
4. **JIT**：VM 到 ~10× 量级的唯一路径。

### 纯 native 方向前置（已落地）
- **编译后端**：`main.cpp` 里 native 调 g++ 由 `-O2` 改为**默认 `-O3 -march=native`**（+`-DNDEBUG`），可用 `EKO_NATIVE_CXXFLAGS` 覆盖（如 `EKO_NATIVE_CXXFLAGS="-O2"` 出可移植产物）。
- **可复现测速**：新增 `test/bench_c.c`（纯 C 基线，覆盖 loop/arith/fib/str/str12；用 volatile sink + 运行时迭代上限防 `-O2` 折叠）与 `bench_native.ps1`（每次**重新编译** native 产物、C 全 5 项、5 次取最小）。实测：loop 0.50×、arith 0.50×、fib 2.64×、str 10.69×、str12 19.54×。
- **验证**：VM **124/124**；native **124/124**（struct bug 修复后全绿）。
- **已落地：运行期行号 + 列号（VM + native）**。`.ekoc` 新增 `(pc, line, column)` 行号表（VERSION 11→12→13）；`Compiler` 在 `emit` 时按**语句起始位置**记 run；`VMBase::runForPc` + `VMOptimized::errorPc`；`Interpreter::captureVMError` 写 `Result.error_line/error_column`。native 侧 `eko_cur_line()`/`eko_cur_col()` + 可抛语句前写入（只对含调用的语句，不拖慢热循环）；`eko_fatal` / main catch 打 `错误 [行:列]:`。清掉 JSON/regex 消息里手写的 `错误 [0:0]: ` 前缀，统一由打印层补。`test/verify_errline.py` 3/3（行+列）；双端 **126/126**；基准不变（fib 1.03×/0.84×）。
- **已落地：类型标注检查（第一刀：字面量初始值）**——已被下面的「类型标注检查扩展」覆盖，保留作历史记录。`SemanticAnalyzer::analyzeVarDecl` 对 `var x <类型> = <字面量>` 检查标注与字面量类型；非字面量初始值一律不猜（零误报）。
- **已落地：`select` v1（接收分支 + default）**。AST `SelectStmt`/`SelectCase`、parser `selectStatement`、语义 `analyzeSelect`、VM `OP_CHAN_TRY_RECV`（0xE6，非阻塞；已关闭且取空按 Go 语义视为就绪、值 nil）、VERSION 13→14、EscapeSummary 108。VM 编译器是直发字节码的，`parseSelect` 用**两趟 token 扫描**：先定位 case 边界，再把通道各求值一次进寄存器，然后进轮询。无 default 时忙等 + `OP_TASK_YIELD`。同时修了两个被它暴露的既有缺陷：(1) `op_task_yield` 在主程序（`tls_current == null`）上仍 `return 0`，会静默丢弃主程序后续语句；(2) `close(ch)` 在 VM 走 `OP_SOCK_CLOSE` 只认 socket，channel 关闭是空操作。发送分支 `case ch <- v:` 明确报错（`trySend` 对无缓冲通道语义未定）。`test/test_select.eko`；双端 **128/128**。
- **已落地：类型标注检查扩展（零误报口径）**。(1) 修好标注语法：`var x int = 1` / `var x int8 = 1` 之前被 VM 编译器当成「`var x` 后面的 `= 1` 是新语句」，报「这一行不该出现 =」；(2) 函数签名支持 `func f(a int, b string) int`（语义 / VM 编译器 / native parser 三处同步跳过标注，之前 `func f(a int)` 会被读成两个形参、整条函数声明被静默丢弃）；(3) 检查 `var` 初始值（字面量、或**已知返回类型的调用**）、`return <字面量>` 对返回类型、调用点**孤立字面量**实参对形参类型。变量实参 / 任意表达式一律不猜。`test/verify_type_ann.py` 20/20；新增 `test/test_type_ann_syntax.eko`；双端 **128/128**。
- **已落地：`select` 补齐（发送分支 + `v, ok` + 非忙等）**。新增 `OP_CHAN_TRY_SEND`（0xE8）、`OP_SELECT_WAIT`（0xE9）、`OP_CHAN_RECV_OK`（0xE7），VERSION 14→16，opcode 数 108→111。接收/发送/default 都支持；通道与发送值在进入 select 时各求值一次；无 default 时 goroutine 把这一组 channel 记进 `EkoTask::wait_chans` 后 park，任一 channel 的 send / close / 新接收者就位都会唤醒（非忙等）。native 侧用全局 epoch + 条件变量等待（`eko_select_epoch/wait`）。`v, ok := <-ch` 两端都实现（closed 且取空 → `nil, false`）。`test/test_select.eko` 覆盖 11 节。
- **已落地：并发语义的三处两端分歧**。(1) native 的无缓冲 `ch <- v` 原谓词是 `capacity > 0 && …`，容量 0 恒假 → **永远挂住**；改为容量 0 也直接放行（与 VM 对齐）。(2) VM 的 `close(ch)` 走 `OP_SOCK_CLOSE` 只认 socket，channel 关闭是空操作 → 现在按值类型分派。(3) VM 主程序（不在调度器任务里）调用 `park()` 后没人唤醒，`go feed(c); v := <-c` 会让主程序**静默消失**；`op_chan_recv` / `op_chan_recv_ok` / `op_chan_send` 现在对主程序退化为阻塞/重试。
- **已落地：类型检查扩展（赋值 / 字段 / 容器）**。`x = <字面量>` 对**显式标注过的变量**；`p.x = <字面量>` 对已知 struct 实例的字段；`append(<标量字面量>, …)`（`len/has/cap/delete` 对非容器的降级是钉死的语义，**不**报错）。`test/verify_type_ann.py` 34/34。
- **已落地：局部变量 >255 的静默算错**。局部槽号与 `nlocals` 都是单字节，第 255 个之后绕回：实测函数里 400 个局部变量时 `v0 + v399` 打出 7186945（正确值 5159681），全程无报错。现在 VM 编译期拒绝；native 无此结构（同一文件照常运行，属真实后端差异）。
- **已修复：三个过期/失效的 verifier**。`verify_errmsg`（const_pool 256 已随双字节下标作废；`import "gc"` 缺分号其实是 ASI 允许的）→ 32/32；`verify_typecheck`（原按从未实现的 `var x: T` / EKO-TY001/002 / EKO_TYPE_STATS 写）→ 迁到现行口径 8/8；`verify_escape_summary`（`cover_check.cpp` 引用了已删除的 opcode，`probe_dump.cpp` 只打 3 个数而解析器要 4 个，出帧锚点被 try/catch 新增站点打乱）→ 由脚本自己生成两个探针源码 + 锚点加上下文标记，**全套 PASS**（argOut=2）。
- **已落地：`select` 收尾**。(1) `case v, ok := <-ch`（新增 `OP_CHAN_TRY_RECV_OK` 0xEA，ready 与 ok 分开：closed 且取空是「就绪但 ok=false」）。(2) 主程序的 no-default select 改成等 channel 全局 epoch（`OP_SELECT_EPOCH` 0xEB + `eko_chan_epoch_snapshot/wait`），不再 yield 忙轮询。(3) 向已关闭 channel 的发送分支报运行期错误（Go 的 panic 语义，可被 try/catch 接住）。VERSION 17→18，opcode 111→113。
- **已落地：容器类型标注 `[]T` / `[N]T` / `map[K]V`**。三处解析同步（语义 `parseAnnType`、VM `skipAnnTypeAt`、native `typeExprEndAt`），函数形参/返回类型也支持。检查 `var a []int = [1,"s"]`、`var m map[string]int = {"a": "x"}`、`{2: 1}`、以及标注变量的赋值；逐元素只查孤立字面量。`verify_type_ann` 43/43。
- **已落地：无缓冲 channel 的真 rendezvous**。goroutine 之间 `ch <- v` 必须等到接收者就位（VM：`hasWaitingReceiver` + park；native：`waitingRecv` 计数 + cv）。主线程例外（同线程先发后收会自锁）：VM 主程序走「强制缓冲」，native 用 `eko_mark_main_thread()` 标记后同样直接缓冲。`test_unbuffered_rendezvous.eko`（无序差分）。
- **已落地：类型检查扩到「变量到变量」与「字段读」**。新增 `prescanStableTypes`：一个名字在**整个文件**里的所有赋值都是同一类型字面量（或同一 struct 实例）时才算「稳定」；任何非字面量赋值立即标成不稳定。`var b int = a` / `b = a` / `var b int = p.x` / `b = p.x` 用这个判据检查，嵌套容器/形参一律不猜。「所有赋值一致」与执行顺序无关，所以分支/循环不会造成误报。`verify_type_ann` 43→52 例。
- **已落地：无缓冲 rendezvous 去掉主线程例外**。VM 主程序的发送改为等 channel 全局 epoch（接收者就位会 notify）；native 删掉 `eko_mark_main_thread` 特判。同线程先发后收现在会阻塞（与 Go 一致），`test_select` 第 11 节改成用协程发。同时修了 select 接收在无缓冲 channel 上**不算「有接收者在等」**导致的死锁（VM 给 `waiting_recv` 计数、native 用 `eko_chan_sel_begin/end` 包住等待）。
- **已落地：select 的 case 体可选括号 + 丢唤醒兜底**。不带 `{ }` 时按 Go 的语句列表解析（到下一个 case/default/`}`），三处（parser / VM 编译器 / 语义分析）同步。多路等待新增 epoch 自检：`park()` 后若 epoch 变了就自己取消 park 立即重试，关掉「尝试失败 → park」之间的丢唤醒窗口。新增 `test_select_wait.eko`（500 次无缓冲 rendezvous + 阻塞 select，输出确定）。
- **已落地：发布门禁归零（`tools/ci_check.py` exit 0）**。按“探针移走 + 真测试补基线”处置：27 个探针/演示/负向/工具/网络用例移到 `test/manual/`（`run_all` 与 `ci_check` 都只扫 `test/` 根目录）；`test_closure` / `test_colon_assign` / `test_short_decl` / `test_simple_add` / `test_var` 补 `.expected` 留在门禁。`test/.no-baseline-exemptions.json` 的 26 条豁免随文件移动/补基线清空；`test/.expected-manifest.json` 用 `--update` 登记 12 份新基线。`diff_backends.py` 的差分范围从「只认 `test_` 前缀」改成「所有带 `.expected` 的用例」（原口径让 36 个 `nogc_*`/`func_full`/`min2` 拿不到第二根轴，ci_check 判 `NOT_CORROBORATED`）。`test/.expected-audit.md` 里 2026-09-30 的 P0-A/P0-B（当时 73 用例、1 失败、32 静默跳过）已注明解决、标题降级为历史，不再作为当前 P0。结果：**137/137 双端、差分 137/137 一致、0 静默跳过、manifest 0 未登记/0 僵尸、`ci_check` 退出码 0（全绿）**。另补 `LICENSE`（MIT）、`README.md`、`KNOWN-ISSUES.md`、`docs/上架清单.md`。
- **已落地：浮点 P1 修正（`%` / `fmod` / 打印格式）**。`%` 现在「任一侧是 float → `std::fmod`」，两侧都是整数才向零截断取余：`7.5 % 2` 由 `1` 改为 `1.5`、`-7.5 % 2` 由 `-1` 改为 `-1.5`，`7 % 2` 仍是 `1`。`fmod(x, 0)` 由 `0` 改为 `NaN`（打印 `nan`，`nan == nan` 为 `false`）；`% 0`（任何类型）仍 panic。VM（`op_mod_int`）与 native（`eko_mod` / `eko_fmod`）逐字节一致。新增 `test/test_float_mod.eko`（浮点 / 整数 / 混合 / 结果类型 / NaN 五组断言），`test_mathlib` / `test_valrep` 基线走 `--amend`（附理由），`test_astar` 注释更正。浮点打印格式（等价 `%.6g`）从「实现细节」升级为**规格**，写进 `KNOWN-ISSUES.md` / `README.md` / `docs/完成度评估*.md`；`.expected-audit.md` 的 P1-C/D/E/F 已注明解决并降级为历史。
- **已修：`ci_check.py` 把「成功重跑」误判成 P0**。复用旧差分报告失败时（报告早于 ekoc 且无指纹），`diff_err` 被记下；随后重跑差分成功、`diff` 已填好，但 `diff_err` 没清空，于是框架层仍报「差分数据缺失」，退出码 2 —— 而报告里逐例是 137/137 一致。现在重跑成功即清 `diff_err`。
- **已落地：`%` / `fmod` 之外的类型规则不变**：`1 % "abc"` 仍走整数兜底给 0（不引入 NaN），避免与本次修改无关的行为漂移。
- **已落地：native 任意目录可运行 + 单文件分发（上架 P0）**。(1) `main.cpp` 原来写死 `-Iinterpreter/backends`（相对 cwd），`cd examples && ekoc x.eko --target=native` 报 `#include "eko_runtime.h"` 找不到；现在按 `_pgmptr` / `argv[0]` 解析 `<exe目录>/backends`，保留 cwd 兜底，并对路径加引号。(2) `build.bat` / `build.ps1` 默认加 `-static`：之前 `ekoc.exe` 依赖 `libgcc_s_seh-1.dll` / `libstdc++-6.dll` / `libwinpthread-1.dll`，单拷 exe 到干净机器会启动失败；静态后只剩系统 DLL（体积 2.0MB→5.28MB，`EKO_NO_STATIC=1` 可关）。发布包布局 `ekoc.exe + backends/eko_runtime.h` 已实测可从任意 cwd 跑通 VM/native。新增 `README.md`、`KNOWN-ISSUES.md`、`docs/上架清单.md`。双端 **131/131**。
- **已落地：`for` 的四种形状**。`for cond { }` / `for (cond) { }` / `for { }` 之前全解析失败（parseFor 无条件把第一段当 init 语句，没有 `;` 就错位）。现在三处（VM 编译器、语义分析、native parser）共用「到循环体 `{` 之前有没有 `;`」的判据，`for cond` 等价 `while`、`for { }` 是恒真。`test_for_cond.eko` 覆盖四种 + `continue/break` + 条件里调函数。
- **已落地：select 的调度器级原子多路登记**。`Scheduler` 新增 `wait_map_`（channel → 等待任务）与 `parkOnChannels/cancelChannelWait/wakeChannelWaiters/hasChannelWaiter`，与 `mu_` 同一把锁；epoch 票据在锁内复核，覆盖「尝试分支失败 → 登记」之间的变化。唤醒从「扫描全部任务」变成按 channel 查表。`hasWaitingReceiver` 也查这张表（无缓冲 rendezvous 不再依赖扫描）。顺带修了主程序等待的 epoch 票据口径（30 位掩码，之前拿 64 位 epoch 比 30 位票据，等待会立刻返回、退化成忙轮询）。
- **已落地：运行期列号**（在第一刀行号基础上）。`(pc, line, column)` 表（VERSION 13），位置口径统一为**语句起始位置**（VM 与 native 报同一处）；native `eko_cur_col()`；`verify_errline.py` 改成行+列断言 3/3（`[2:5]` / `[1:1]` / `[2:5]`）。
- **已落地：标准库补 `sort` + 文件 I/O**。`sort(arr)`（新数组、升序；全数值按数值，否则按字符串）、`readFile` / `writeFile` / `appendFile` / `exists`（失败给 nil / false）。两端逐条对齐（VM `stdlibCall`、native `eko_runtime.h`），`Builtins.hpp` 登记名字/arity。新增 `test/test_stdlib_sort.eko` 与 `test/verify_io.py`（临时目录，跑完即删）。双端 **126/126**。
- **已落地：清死代码 + 修旧文档**。删除 6 个未编译/无 include 的文件（`core/Generic.hpp`、`core/Types.hpp`、`core/data/*`、`interpreter/test_struct.cpp`）；`docs/语言开发路线图.md` 的「已知缺口」加 2026-11-04 更正表；`docs/tech/13` 与 `docs/t16-completion-report.md` 加顶部警示；新增 `docs/完成度评估.md` 与 `docs/完成度评估-细版.md`。
- **已落地：`try/catch` 语言特性**。语法 `try { ... } catch e { ... }` / `catch { ... }`，`e` 绑定为**错误消息字符串**（两端逐字节一致；panic 为 `"panic: ..."`）。捕获**运行期错误**和 **panic**；OOM 不在范围内。可跨函数：VM 用每任务 handler 栈 + 按帧展开到注册帧，native 用 C++ `try/catch`（`std::exception` 分支接住 `EkoPanic`，`bad_alloc` 重新抛出）。新增 `OP_TRY_BEGIN/OP_TRY_END`（0xE4/0xE5）；`Compiler::parseTry` 用**寄存器**存错误值（顶层没有函数帧，局部槽不可用）；catch 变量可读写（`tryVars_` → `OP_MOVE`）；`break/continue/return` 出 try 时发 `OP_TRY_END`，`op_return` 兜底清理。`EkoPanic` 改为存**原始**消息，main 兜底打印时补 `错误 [0:0]: ` 前缀（与 VM 的 stderr 对齐）。VERSION 10→11。`test/test_try.eko` 覆盖跨函数/正常路径/无绑定/嵌套/panic/赋值。双端 **125/125**。
- **`try/catch` 限制**：panic 被 catch 时，被跳过帧的 `defer` **不执行**（VM 的展开链是「先弹帧再跑 defer」，要「先跑 defer 再 catch」需另做设计）；`return` 表达式求值中出错不再被本函数 try 捕获。
- **已落地：native 启动税消除（让短程序追平/超过 C）**。三个来源各 ~1.4ms：`<iostream>`/`std::string` 调用拉进 `libstdc++-6.dll`、`try/catch` 拉进 `libgcc_s_seh-1.dll`、`std::recursive_mutex`/`EkoScheduler` 拉进 `libwinpthread-1.dll`。处理：
  - 前置数学库按**用户源码引用**注入（全是叶子函数，未引用即死代码）——fib/loop/arith 不再发射任何 `EkoValue` 函数；
  - `try/catch` 语言不支持 ⇒ `EKO_NO_EXCEPTIONS`：致命错误直接 stderr + exit(1)（rc/stderr 与 catch 路径逐字节一致）；
  - 无 `go` ⇒ `EKO_NO_THREADS`：print 不加锁、不建调度器；
  - 数值实参的 `print` 走 `eko_println_int/num` 纯 C 快路径（不构造 `std::string`）。
  收益：fib **6.4ms**（无 libstdc++/libgcc 导入）、loop **5.2ms**。对 **C++ 基线三项全部超过**：loop **0.43×**、arith **0.82×**、fib **0.86×**；对 C 四项超过、fib 1.05×（基本持平）。VM/native 双双 **124/124**。
- **已落地：VM 条件融合超指令 `OP_LT_GLOBAL_CONST_JF`（0xE3）**。`while (i < N)` / `for (; i < N; ...)` 的 `LOAD_GLOBAL/LOAD_CONST/LT/JUMP_IF_FALSE` 四条融成一条（7 字节，不占寄存器）。实测 loop **1.056s→0.252s（≈4.2×）**、arith **1.125s→0.424s（≈2.65×）**。语义与 `op_lt`+`op_jump_if_false` 逐条一致（两侧 toFloat）。同步：`Opcode.hpp`、`EscapeSummary.hpp`（case + `kExplicit` + 104→105）、`BytecodeFile.hpp`（VERSION 9→10）、`Compiler.hpp`（`tryFuseCondJump` + 反汇编 opsz/opInfo）、`VMOptimized.hpp`（分发表 + handler）。A/B 开关 `EKO_NO_FUSE=1`。
- **已落地：native 长字符串字面量驻留**。native runtime 是**字符串引用计数**（不是追踪式 GC），且 ≤7 字节已有 SSO。长字面量原来每轮 `new EkoStr`+`std::string::assign`（16 字节超 libstdc++ SSO，等于两次堆分配），改成函数级 `static const EkoValue` 单例后只剩 magic-static 的 guard 检查。收益：str12 **4.61×→0.93×**（比 C 还快）。
- **已落地：签名特化扩到 import/模块**。分析键从「源码名」改成「C++ 名」（模块函数 = `math__add`），模块体内裸名走模块 alias 解析；前向声明/定义/调用点三处同步。`test_import` 的 `math.add` 现在发成 `long long math__add(long long, long long)`。
- **已落地：native 函数签名特化（形参/返回去装箱）**。发射前跑一次过程间 kind 推断：所有调用点都传数值、形参从未被赋非数值、能被证明必然返回的函数，发成 `long long`/`double` 形参与返回；调用点按签名拆箱，递归调用完全裸算。收益：fib **2.40×→1.29×**。保守边界：有 import / 被当值用 / 含闭包 / 被 `go`|`defer` 调用 / 无调用点 / 前置数学库同名函数 一律不特化。VM/native 双双 **124/124**。修过的两个回归：`main` 体未扫描导致字符串形参被乐观判成 int（`test_factory`）、`go` 实参走 EkoValue 临时量与特化签名冲突（`test_escape_summary`）。
- **已落地：native 字符串字面量常量折叠**（`"ab" + "cd"` → `"abcd"`，递归折叠）。原每轮 3 次分配（两个字面量 + 一次 `eko_add`），折叠后 1 次。收益：str **10.69×→0.24×**（比 C 还快）、str12 **19.54×→5.22×**。VM/native 双双 **124/124**。
- **已修阻塞**：`test_struct_decl` 的 `struct Person { str name, int age }` 被 native 解析成字段 `str`。根因是 VM 的 `Compiler::isTypeKeyword` 与 native 的 `parser::isTypeWord` 各有一份类型别名表且**漂移**（VM 有 `str/num/number/map/list/slice/chan`，`ekoIsTypeName` 没有）。修法：`core/Builtins.hpp` 新增单一源 `ekoIsStructFieldTypeName`（`ekoIsTypeName` ∪ 历史别名），两处都改调它。顺带让 VM 也认 `int8..uint64/rune/float32/error` 作为字段类型，两端字段表彻底一致。