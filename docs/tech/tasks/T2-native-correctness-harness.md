# T2 · 后端正确性回归测试（VM vs Native 差异测试）

## 目标
建立一个自动化「差异测试」平台：对同一份 `.eko` 源码，分别用 VM（`--target=vm`）与原生后端（`--target=native`）执行，比对 stdout 是否逐字节一致，快速发现原生转译器的语义偏离。

## 前置
- `interpreter/ekoc.exe` 已支持 `--target=native` 与 `--target=vm`（默认）。
- `test/` 下已有 `test_feature_*.eko`、`test_*.eko` 等用例，部分带 `.expected` 文件。
- PowerShell 环境下注意：执行生成物时用 `.\test\xxx.native.exe`（带 `.\` 前缀），否则 PowerShell 会把 `test\...` 误判为模块名。

## 范围
1. 扫描 `test/` 下所有 `*.eko`（建议先聚焦命名含 `feature`/`speed` 且不含需要交互 input 的文件）。
2. 对每个文件：
   - `ekoc <f> --no-cache` 抓 vm 输出
   - `ekoc <f> --target=native --no-cache` 抓 native 输出（会生成 `<f>.gen.cpp` 与 `<f>.native.exe`；用 `--keep-cpp` 之外，跑完清理中间文件）
   - 归一化后 diff（去除末尾空白/统一换行）
3. 输出报告：PASS / FAIL（含首个差异行），并列出哪些用例因「含交互 input / 超时」被跳过。

## 涉及文件
- 新增：`test/native_diff.py`（或 `test/native_diff.ps1`）——差异测试驱动。
- 新增：`test/native_diff_report.txt` 由脚本写出（gitignore 友好，可加 `*.native.exe`、`*.gen.cpp` 到 `.gitignore`）。

## 实现要点
- 用 `subprocess` 调用 `interpreter/ekoc.exe`，`cwd` 设为项目根 `f:\Project\newlgg`，避免相对路径坑。
- native 产物的 exe 路径为 `<源文件去扩展名>.native.exe`（见 `main.cpp` 的 `base` 推导逻辑）。
- 跳过含 `input(` 源码中作为语句读取、或明确交互的用例（用关键字探测：`input` 出现在 ConsoleStmt）。
- 报告统计：总计 / 通过 / 失败 / 跳过。

## 验收
- 脚本可一键跑完，`test_feature_for_var.eko`、`test_feature_func.eko`、`test_feature_string.eko`、`probe_speed_*.eko` 全部 PASS。
- 任一失败用例能明确给出 vm 输出 vs native 输出差异。

## 风险 / 注意
- 浮点打印差异：VM 与 `eko_runtime.h` 的 `eko_print_impl` 必须用同一套「整数去尾零」规则（已在 runtime 实现，保持一致即可）。
- 不要把 `.native.exe`/`.gen.cpp` 提交进仓库——加 `.gitignore` 规则。
- 该脚本与 T1 强相关：T1 每补一个特性，应新增对应 `test_native_*.eko` 并纳入本回归。
