# 07 · 对象模型与值系统（Value & Object Model）

> 实施对照文档（7/10）。主文档：[语言开发路线图](../语言开发路线图.md)。
> 模块位置：`interpreter/core/Value.hpp` `Object.hpp`、`interpreter/core/Dictionary.hpp`

## 1. 定位
值系统定义运行时数据的形状。EKO 采用**带标签联合（tagged union）+ 显式对象类型**——类型在运行时可见、可查询，避免隐式转换。这是 AI 友好的关键：模型无需记忆「某运算在什么条件下悄悄改变类型」。

## 2. 命名与位置规范

| 项 | 规范 |
|----|------|
| 文件夹 | `interpreter/core/` |
| 文件 | `interpreter/core/Value.hpp`、`interpreter/core/Object.hpp`、`interpreter/core/Dictionary.hpp` |
| 类名 | `Value`、`Object`、`StringObject`、`ArrayObject`、`MapObject`、`FunctionObject`、`ClosureObject`、`Dictionary` |
| 枚举 | `ValueType`（NIL/INT/FLOAT/OBJECT/BOOL）、`ObjectType`（STRING/ARRAY/MAP/FUNCTION/CLOSURE）、`KeyType`（INT/STR/PTR） |
| 命名约定 | 值/对象类 PascalCase；类型枚举 PascalCase；`Value` 访问器 `as_int/as_float/as_object/as_bool` |

## 3. 现状（对照代码）
- `Value.hpp`：`ValueType { NIL, INT, FLOAT, OBJECT, BOOL }`；`Value` 为 tagged union（`as_int/as_float/as_object/as_bool`）；提供 `fromX`/`isX`/`getX` 与 `isTrue()`（真值表：nil→false、bool→值、int→非0、float→非0、object→非空）、`operator==`。**7.1 已落地**：`Value` 新增 `ObjectType objectType() const`（对象时返回其 `Object::type`，否则返回哨兵 `0xFF`）与 `const char* typeName() const`（`"nil"/"int"/"float"/"bool"/"string"/"array"/"map"/"function"/"closure"`，供 `print`/调试与 `typeof` 语义消费）。实现置于 `Object.hpp` 末尾（避免与 `Object.hpp` 循环包含）。
- `Object.hpp`：`ObjectType { STRING, ARRAY, MAP, FUNCTION, CLOSURE }`；`Object` 基类含 `type/marked/size/next`（GC 链表）；`StringObject`/`ArrayObject`/`MapObject`（含 `has(key)` 检测接口）/`FunctionObject`/`ClosureObject`。**7.2 接口已就位**：`ClosureObject::create(fn, captured, count)` 工厂重载，拷贝编译期 upvalue 列表填充 `upvalues`，待 05/06 调用机制接入。
- `Opcode.hpp`：**7.4 已落地**：新增 `OP_HAS = 0x90`，用于在 VM 层区分「map 含 key」与「值为 nil」。
- `Compiler.hpp`：**7.1 已落地**：`parseFactor` 区分 `TokenKind::INT`（`Value::fromInt`）与 `TokenKind::FLOAT`（`Value::fromFloat`），修复整数常量被漂移为浮点。
- `SemanticAnalyzer.hpp`：**7.3 已落地**：`Symbol` 增加 `returnType` 字段；新增 `combineType`/`collectReturnType` 推断函数返回类型并回填函数符号；`analyzePrimaryExpr` 区分 INT/FLOAT 推断，并新增数组字面量 `LBRACKET` 分支推断为 `ARRAY`（数组元素类型推断基础）。
- `Dictionary.hpp`：通用 `KeyType{INT,STR,PTR}` 字典（宿主侧用，如语义分析符号表候选）。

## 4. 缺口（已实施情况）
1. ~~运行时类型标签足够，但**语义期类型**未在 `Value` 闭环。~~ → **7.1 已闭环**：`objectType()`/`typeName()` 使运行时对象类型与 `typeof` 可读。
2. `ClosureObject` 的 `upvalues` 未填充（闭包捕获未实现）→ **7.2 接口已就位**，实际填充依赖 05/06 的函数调用（`OP_CALL`/`OP_CLOSURE`）落地。
3. ~~`MapObject::get` 找不到返回 nil，无区分「存在 nil」与「不存在」。~~ → **7.4 已落地**：`OP_HAS` + `MapObject::has` 提供区分能力。

## 5. 实施步骤（小阶段）
- **7.1 类型闭环**：✅ `Value` 携带对象类型标签（`objectType()`/`typeName()`）；`typeof` 可读；`parseFactor` 区分 INT/FLOAT。
- **7.2 闭包捕获**：🔶 接口已就位（`ClosureObject::create` 带 upvalue 重载），`upvalues` 的实际填充等待 05/06 调用机制。
- **7.3 类型推导增强**：✅ 函数返回值（`collectReturnType`/`Symbol.returnType`）、数组元素类型（数组字面量推断为 ARRAY）已推断。
- **7.4 容器区分**：✅ 新增 `OP_HAS` 指令 + `MapObject::has`，在 `Value` 层区分「key 不存在」与「值为 nil」。

## 6. AI 友好性
- ✅ 标签联合使类型**显式且可查询** → 模型生成类型相关代码时无需猜。
- ✅ `isTrue()` 真值表固定且文档化 → 模型预测 `if` 分支行为稳定。
- ⚠️ 隐式 `int↔float` 混合运算仍可能产生类型漂移，需在 03 阶段显式化。
- 反例：C++ 的隐式数值转换与 `std::string`/C-string 混用常让模型出错；EKO 用**统一 `Value` 表示一切**消除该类歧义。
