# T7B · IR 层 map 发射 + class 注册（并行子任务 B）

> 属 T7 系列。共享现状表与根因总览见 [T7-class-map-object.md](T7-class-map-object.md)。本文件只写 T7B 这一个代码路径的实施细节。

## 目标
让 `--dump-ir` 对 map 字面量、class 语句产出正确的 IR 指令（`NEW_OBJECT`/`SET_FIELD`/`GET_FIELD`），并让 `ClassStmt` 从「仅顺序 emit body」提升为「登记类名 + 方法函数注册」。使 IR 层与语义层（T7A）、VM 端（`OP_NEW_OBJECT`/`GET_FIELD`/`SET_FIELD` 已就绪）对齐。

## 背景（T7B 专属证据）
- `ir/ir_builder.hpp` 的 `emitExpr` 分发（95 行附近）有 `MemberExpr`/`IndexExpr`/`ListExpr`，**没有 `MapExpr`**（搜 `emitMap`/`NEW_OBJECT` **零命中**）。即便语义放行，`{"x":1}` 在 IR 阶段也会静默丢弃。
- IR 指令 `NEW_OBJECT`/`GET_FIELD`/`SET_FIELD` 已存在于指令表（`ir/ir.hpp`）。VM 端 `OP_NEW_OBJECT`（VM.hpp:647 创建 MapObject）+ `OP_GET_FIELD`/`SET_FIELD`（VM.hpp:652/672）已实现。
- `ClassStmt`（`ir_builder.hpp:329`）当前仅顺序 emit body，无类名登记、无方法函数注册。

## 范围
1. **`ir_builder.hpp` `emitExpr`**：增加 `MapExpr` 分支 →
   - `NEW_OBJECT`（创建空 map 寄存器）
   - 对每个 `key(string) : value` 对：先 emit value 到临时寄存器，再 `SET_FIELD dst, objReg, keyConst`。
   - 键为字符串字面量（`MapExpr` 键已限定为字符串，见 parser 663 行）。
2. **`ClassStmt` 处理**：
   - `addGlobal(类名)` 登记类名符号。
   - 顺序 emit 类内方法函数体（沿用现有扁平化函数约定），保证类内方法可被调用。
   - 不实现实例化/继承（见 T7 索引「不建议本次做」）。

## 涉及文件
- 改：`interpreter/ir/ir_builder.hpp`（emitExpr 加 MapExpr；ClassStmt 类注册）

## 实现步骤
1. 读 `ir_builder.hpp` 的 `emitExpr` 分发与 `emitMember`/`emitIndex`/`emitList` 现有实现，参照 `ListExpr` 的写法写 `MapExpr`。
2. 确认 `ir.hpp` 中 `NEW_OBJECT`/`SET_FIELD`/`GET_FIELD` 的操作数形式（目标寄存器、源寄存器、字段常量索引），照此发射。
3. 给 `ClassStmt` 的 visit 加 `addGlobal` 与方法函数体 emit。
4. `--dump-ir` 输出样例核对：`{"x":1,"y":2}` 应为 `NEW_OBJECT` + 2×`SET_FIELD`；`o.x` 读应为 `GET_FIELD`。

## 验收（T7B 局部）
- `--dump-ir` 对 `var o={"x":1,"y":2}; print(o.x);` 输出 `NEW_OBJECT` + `SET_FIELD`{2} + `GET_FIELD`，无静默丢失。
- `--dump-ir` 对 `class Counter{...}` 输出类名登记 + 方法体函数。
- 不影响既有 IR（变量/算术/控制流/数组）输出。

## 风险 / 注意
- **静默丢失**：若漏改 `ir_builder`，语义层放行后运行时拿错值，难定位。修完务必用 `--dump-ir` 亲眼确认 `NEW_OBJECT` 出现。
- 与 T5 的 IR 约定一致：值类型沿用动态类型，不要引入静态强类型。
- 与 T7A 独立：T7B 只改 IR 层，不依赖语义层；但 `--dump-ir` 路径不经过 `SemanticAnalyzer`，可独立验证。

## 完成状态（实施记录）
> - 改动的文件与行号：
> - `--dump-ir` 样例（map/class）：
> - 局部验收结果：