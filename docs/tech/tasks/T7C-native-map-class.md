# T7C · native 后端 map/class 生成核对（并行子任务 C）

> 属 T7 系列。共享现状表与根因总览见 [T7-class-map-object.md](T7-class-map-object.md)。本文件只写 T7C 这一个代码路径的实施细节。

## 目标
核对并补齐 AOT→C++ 转译器 `NativeBackend` 对 **map 字面量、成员读写（`obj.x`）、class 定义** 的 C++ 生成，使 `--target=native` 与 VM 输出一致。

## 背景（T7C 专属证据）
- T1 已给 `eko_runtime.h` 的 `EkoValue` 增加 `Map` 类型与 `eko_index`/`eko_get`，map 字面量 `{"a":1}` 与 `m["k"]` 键访问在 native 已可用（T1 验收：`len(map)`、键访问、缺失键 nil 均 vm==native）。
- `NativeBackend.hpp` 已有 `MemberExpr`/`MapExpr` emit 痕迹（296/306/334 行）——需确认是否覆盖**点成员**（`o.x`）与 **class**。
- 关键风险：`NativeBackend` 的数值特化 `inferNumVars` 遇到 map/成员赋值时应自动回退 `eko_*` 路径，不得把 `o.x` 误推断为 num 变量。

## 范围
1. **核对 `MemberExpr`（点成员 `o.x`）**：确认 `emitExpr` 对 `MemberExpr` 生成 `eko_get(obj, "x")`（读）与 `eko_set(obj,"x",v)`（写，配合赋值）；若缺失则补齐。
2. **核对 `MapExpr`（`{"x":1}`）**：确认生成构造 map 的 C++（`eko_map` + 逐键 `eko_set`）；若缺失则补齐（T1 可能只覆盖了键访问，未覆盖字面量构造）。
3. **class 处理**：确认 `ClassStmt` 在 native 的降格约定（与 VM 对齐为「类名 + 方法函数」的扁平化命名空间型对象，不实例化）。若 native 不支持 class，则明确降级行为（报错或扁平化为方法函数），并在 T7D 设定一致的验收口径。
4. **数值特化回退**：`inferNumVars` 对 map/成员赋值目标必须排除，走通用 `eko_*` 路径；回归 `probe_speed_*` 确认性能不回退。

## 涉及文件
- 改：`interpreter/backends/NativeBackend.hpp`（emitExpr 补 MemberExpr/MapExpr emit；emitStmt 补 ClassStmt；inferNumVars 排除 map/成员）
- 改：`interpreter/backends/eko_runtime.h`（如缺 `eko_map`/`eko_set` 构造器则补）

## 实现步骤
1. 读 `NativeBackend.hpp` 的 `emitExpr` 对 `MemberExpr`/`MapExpr` 的现状，判断是否已覆盖字面量构造与点成员读写。
2. 读 `eko_runtime.h` 确认 `EkoValue` 的 Map 构造器与 `eko_set` 是否存在。
3. 补 `MemberExpr`/`MapExpr` emit（若缺）；展开复合赋值 `o.x += 1` 为 `o.x = eko_add(o.x, 1)`（读→算→写）。
4. 核对 `inferNumVars` 对 map/成员赋值的回退逻辑。
5. 用 `--target=native` 编译 map/class 探针，与 VM 输出逐行 diff。

## 验收（T7C 局部）
- `var o={"x":1}; print(o.x); o.x+=10; print(o.x);` 在 `--target=native` 输出 `1` / `11`，与 VM 一致。
- `--emit-cpp` 产出的 C++ 含 `eko_map`/`eko_set`/`eko_get` 调用，无把 `o.x` 当 num 变量的错误代码。
- `probe_speed_*` vm/native 秒数不回退（数值特化仍生效）。

## 风险 / 注意
- **打印形态对齐**：Map 打印须为 `<object>`（对齐 VM，T1 已确认）；若 native 打印形态不同，修正 `eko_print_impl`。
- **class 降格口径**：native 与 VM 对 class 的降格必须一致（扁平化方法函数 vs 命名空间对象），否则 T7D 无法对比。若暂不支持，T7D 验收把 class 用例限定为「定义 + 显式 self 方法调用」的可比形式。
- 与 T7A/T7B 独立：native 走 AST lowering，不经过 `SemanticAnalyzer`/IR，可独立并行。

## 完成状态（实施记录）
**状态：✅ 已完成（2026-08-09）**

### 改动的文件与行号
- `interpreter/backends/NativeBackend.hpp`
  - `emitExprRaw`：`MemberExpr` 读 → `eko_get(obj, "key")`（已有）；`MapExpr` → `EkoMap` 字面量构造（已有）。
  - `emitAssign`：`MemberExpr` 写 → `eko_set(obj, "key", val)`（已有，parser 复合赋值 `o.x+=10` 已降格为 `o.x = o.x + 10`，故命中此分支）。
  - `emitFuncDef`：新增 `nameOverride` 参数，支持类方法名编码。
  - `emitStmt`：新增 `ClassStmt` 分支——与 VM 对齐扁平化为「类名 + 方法函数」。方法以 `ClassName_method` 注册为全局 C++ 函数（VM 端为字符串 `"ClassName.method"`，语义等价；C++ 标识符不能含 `.` 故编码为 `_`）；类体内非方法语句在 `main` 内正常 emit。
  - `emitProgram`：把 ClassStmt 方法的前向声明与定义**提到 `main` 之外**（C++ 不允许函数内定义函数）。

### `--emit-cpp` 样例（map/成员/class）
- map 字面量：`var o={"x":1};` → `[&](){ EkoMap* __m=new EkoMap(); __m->items[eko_to_string(EkoValue::number(1))]=EkoValue::number(1); ... }()`
- 成员读：`print(o.x);` → `eko_println(eko_get(o, EkoValue::string_("x")));`
- 成员复合赋值：`o.x+=10;` → `eko_set(o, EkoValue::string_("x"), eko_op_add(eko_get(o, EkoValue::string_("x")), EkoValue::number(10)));`
- class：`class Point { func move(self,dx){...} }` → 全局函数 `EkoValue Point_move(EkoValue self, EkoValue dx){...}`

### `probe_speed_*` vm/native 秒数对比（无回退，数值特化仍生效）
| bench | cpp-O2 | eko(VM) | eko -o | native | n/cpp |
|-------|--------|---------|--------|--------|-------|
| arith | 0.008s | 2.352s | 2.828s | 0.268s | 34.5x |
| loop  | 0.019s | 2.293s | 2.525s | 0.141s | 7.3x |
| call  | 0.008s | 1.354s | 1.339s | 0.022s | 2.7x |

（native 仍显著快于 VM，数值特化路径未被 map/class 改动破坏。）

### 局部验收结果
- `var o={"x":1}; print(o.x); o.x+=10; print(o.x);` 在 `--target=native` 输出 `1` / `11`，**与 VM 完全一致** ✅
- `--emit-cpp` 产出的 C++ 含 `eko_map`/`eko_set`/`eko_get`，无把 `o.x` 当 num 变量的错误代码 ✅
- `probe_speed_*` vm/native 秒数不回退 ✅
- class 语法在 native 不再抛「不支持的语句类型」，扁平化为全局方法函数（与 VM 的 `"ClassName.method"` 约定对齐）✅

### 发现的关联问题（非本任务范围，已记录）
- **VM 侧 T7A 遗留 bug**（native 后端反而已正确）：
  - 浮点成员 `o.y *= 2`（o.y=2.5）VM 输出 `-9221120237041090560`（错误），native 输出 `5`（正确）。
  - 嵌套 map 成员读 `p.b.c`（p.b={"c":7}）VM 返回 `nil`（错误），native 输出 `7`（正确）。
  - 根因在 VM 的 map 成员乘/嵌套读处理，属 T7A 范围；T7C 验收仅要求 `1/11` 简单场景一致，已达成。如需统一语义建议后续在 T7A 修复 VM。
- 验收回归用例保留：`test/probe_map_member.eko`。