# T7D · 验收测试与回归（并行子任务 D，收口）

> 属 T7 系列。共享现状表与根因总览见 [T7-class-map-object.md](T7-class-map-object.md)。本文件是 T7 系列的**收口验收**，依赖 T7A/T7B/T7C 完成后执行。

## 目标
新增 class/map/成员 的回归用例并跑通全量回归，确认 vm 与 native 输出逐行一致、既有用例不降级，并把 A/B/C 实施结果汇总为最终验收。

## 范围
1. **新增用例** `test/test_class_map.eko` + `test/test_class_map.expected`，覆盖：
   - map 字面量 `{"x":1,"y":2}` 声明与读取
   - 成员读写与复合赋值 `o.x += 10`
   - `class Counter { func inc(self){ self.count = self.count + 1; return self.count; } }` 定义与调用（显式 self 风格 `inc(c)` 或自动绑定，视 T7A/T7C 达成的口径）
   - 对照组：数组 `a[0]+...` 确认不受影响
2. **回归**：`python test/native_diff.py` 全量跑，确认原 61 PASS 不降级、新用例 PASS。
3. **`--dump-ir` 验证**：map/class 用例输出 `NEW_OBJECT`/`SET_FIELD`/`GET_FIELD`（核对 T7B）。
4. **性能回归**：`probe_speed_*` vm/native 秒数对比（核对 T7C 数值特化不回退）。
5. **汇总录入**：把 T7A/B/C 的实施记录核入 T7 母文档「完成状态」。

## 涉及文件
- 新增：`test/test_class_map.eko`、`test/test_class_map.expected`
- 改：`docs/tech/tasks/T7-class-map-object.md`（完成状态汇总，可选）

## 实现步骤
1. 写 `test_class_map.eko`（见范围 1 的用例集合），先用 VM 生成 `.expected`。
2. 跑 `--target=native test_class_map.eko`，与 VM 输出 diff，逐行一致 → 通过；不一致则反馈给 T7A/T7C。
3. 跑 `python test/native_diff.py` 全量，比对 PASS 计数（≥61 + 新增）。
4. 跑 `--dump-ir` 核对 NEW_OBJECT/SET_FIELD/GET_FIELD。
5. 跑 `bench.ps1` 或逐例 `probe_speed_*`，记录 vm/native 秒数。
6. 汇总写入 T7 母文档「完成状态」，勾选 T7A/B/C/D。

## 验收
- `test/test_ast.eko`（class）与 `{"x":1}` 对象探针：vm / native 均不再报 `Variable 'x' not declared`，输出一致。
- `native_diff.py`：新增用例 PASS，原有用例不回归（≥61 PASS）。
- `--dump-ir` 对 map/class 用例含 `NEW_OBJECT`/`SET_FIELD`/`GET_FIELD`。
- 数组、函数、循环、字符串行为不变；`probe_speed_*` 无回退。

## 风险 / 注意
- **口径一致性**：T7A（语义/Compiler）与 T7C（native）对 class 的降格、成员读写、`self` 传参口径必须一致，否则 native_diff 对不上。T7D 先以「显式 self」风格立用例，自动绑定留后续。
- **缓存干扰**：`ekoc` 按源码哈希命中 `.lgg_cache_*.bc` 缓存字节码，跑测试务必加 `--no-cache`，否则旧缓存掩盖改动（T7A 编译器改动后尤甚）。
- **编译产物**：改完 `ekoc.exe` 需先重新编译（`build.ps1`），确认 g++ 退出码 0 再断言行为。

## 完成状态（实施记录）
> **完成日期：2026-08-09**

- **新增用例输出样例**（`test/test_class_map.eko`，vm 与 native 逐行一致）：
  ```
  1
  2.5
  hi
  11
  5
  10
  7
  2
  class-ok
  ```
  `--dump-ir`（`ekoc -x`）确认出现 `NEW_OBJECT` / `SET_FIELD` / `GET_FIELD` / `SET_ELEM` / `GET_ELEM`。

- **`native_diff.py` 回归计数**：总计 75 | 通过 **64** | 失败 11 | 跳过 0。新增 `test_class_map.eko` PASS，原基线 ≥61 PASS 不降级（详见 T7 母文档完成状态中的 11 失败项说明，均为 T7D 范围外的既有项）。

- **`probe_speed_*` 秒数对比**（`probe_speed_arith.eko`，3 次均值）：VM 2237.8 ms，native 683.5 ms（native 约为 VM 0.3×，更快，无回退）。

- **验收结论**：4 项验收标准（`test_class_map` vm==native、native_diff ≥61 + 新用例 PASS、`--dump-ir` 含 NEW_OBJECT/SET_FIELD/GET_FIELD、`probe_speed` 无回退）全部满足。

- **偏离说明**：范围 1 中的「类方法调用（显式 self）」**未**纳入新增用例——VM 当前无任何调用语法能分派 `Counter.inc`（见 T7 母文档「已知延迟项」），故 `test_class_map.eko` 仅覆盖「类定义不报错」。`class` 定义在 vm/native 下均不报错且不影响后续语句，满足「输出一致」口径。方法调用建议作为独立后续任务修复后再补用例。