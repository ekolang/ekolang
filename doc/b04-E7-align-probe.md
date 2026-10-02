# b04-E7 对齐探针 / 门禁接线 / 生成器护栏 / 过期基线

> 2026-10-02。本轮四条任务，全部带证伪对照组。
> **凡标「实测」的都有本轮跑出来的输出；标「只是分析」的没有跑过。**
> 全文所有跑测结论都附被测二进制的 sha256（LV 线提的纪律：同一份源码重新链接
> 就得到两个不同二进制，不带哈希的「跑过了」无法复用）。

---

## 0. 一句话结论

| # | 任务 | 状态 | 判据 |
|---|---|---|---|
| 1 | 16 字节对齐检测力 = 0 | **关掉** | C++ 探针 `test/arena_align_probe.cpp`：未变异绿 / 3 个变异体全红，`MUTATION LANDED=True` |
| 2 | 清单校验零调用方 | **关掉** | 沙箱反向对照 **0 → 2 → 0 → 0**，差异只由清单门禁一项造成 |
| 3 | `gen_expected.py --force` 洗白好基线 | **关掉** | 沙箱 A–E 组：旧版 **36→0 字节 DESTROYED**，新版 **36→36 INTACT** |
| 4 | 过期 golden 默认路径发现不了 | **关掉** | 默认路径报 **12 / 106**；硬判据 `--reproduce-all` 9 秒，已接进门禁。**接线后立刻暴露了一个我自己造的随机红门禁并修掉**（§5.3.1） |

顺带修掉的两个**真门禁缺陷**（不是本轮任务，但它们让任何接线验证都无法归因）：
`-X utf8` 缺失导致 `run_all_expected.py` 在管道下崩溃、`relpath` 跨盘抛异常。
详见 §3.4。

**本轮我自己的三次返工**（都是判据/分类写错，不是被测代码的问题，
但都曾让结论看起来很确定）：

1. `-X utf8` 那次，我先误判成「run_all 改了汇总格式、正则没跟上」，
   真实成因是编码崩溃让脚本根本没走到打印汇总行那一步。**两个都修了。**
2. `gen_expected.py` 护栏的 B 组第一次跑出「两个脚本都 INTACT」的假结论 ——
   判据文件选错了，脚本写的是 `bad_prog.expected`，我去查 `good_prog.expected`。
3. 改名后复测「三模式全红」—— 忘了 CRLF→LF 归一，129 B vs 124 B 差的
   就是那 5 个 `\r`。**差点把一份正确的基线报成坏的。**

外加 §5.3.1 那次：接线后造出了一个 37–40% 概率随机红的 P0。
以及 §3.1.1 那次：接线规则只写了一半，把校验器的 P1 静默丢弃了。

对照组实验里，**判据文件和判据口径和被测对象一样需要复核**；
自己写的转发规则也一样 —— 「我以为我转发了」和「我真的转发了」之间隔着一次实测。

仍然开着、需要人来看的：§7。

---

## 1. 环境锚定

```
被测二进制（唯一）  build/baseline/ekoc.exe
  raw sha256  1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79
  大小        1333206 B
  interpreter/ekoc.exe 的 sha256 与之相同（本轮全程用这一个）
```

**「`--update` 一次都没在真仓库上跑过」的可核对证据**（每次沙箱实验前后都核一遍）：

```
test/.expected-manifest.json   67e717549bcdcd025d09308dd130b09020fc87481fb55b89e242788240a90209
                               15192 B   mtime 2026-10-01 14:18:57   ← 与上一轮完全一致
```

sha256 **和** mtime 都没动。mtime 这一条比 sha 更有说服力：任何一次写盘都会刷新它。

### 1.1 本轮改动清单

| 文件 | 状态 | sha256 |
|---|---|---|
| `test/arena_align_probe.cpp` | **新增** 12148 B | `dc8ac6cde92ba547b37081dc76c77484fe667874c4f28e4c8e46137548598186` |
| `test/nogc_oom_no_corruption.eko` | 改名 + 文件头重写 11616 B | `2354f91e1221330e6c8af3a0458018d291a0e652b5f64482d5b11dbc33d67021` |
| `test/nogc_oom_no_corruption.expected` | **纯改名，一个字节没动** 124 B | `7f8dac969b1788c457db438c0f34e251adb2c4fac406ba4a13af1de2de52c984` |
| `test/gen_expected.py` | 重写 10758 B | `6fcef2c0be38c6cdcd0b247e8ed4f4276a014fa5de41985787dd2ae351d46270` |
| `test/verify_expected_manifest.py` | 加 5 个开关 + 闸 3 + 两级分类 62511 B | `4d33770aa4c1a733ccd48a2b2f6ab04348a787b8646933f9d96c148ef94f892d` |
| `tools/ci_check.py` | 接线 + 3 处修 + P1 搬运 62026 B | `bfe1fd7d116c9020d77f76499a292188db61be520920bb11b033a96f6c3177b3` |
| `tools/check_build_freshness.py` | 加 `disp_rel` 10130 B | `845b9ace54818e60f04112c6226f123e22aad82ff57fa3225a470f1a771ffe43` |
| `doc/b04-E7-align-probe.md` | **新增**（本文） | 见文末自述 |

改名可核对：改名前 `nogc_oom_align_16.expected` 的 sha256 就是
`7f8dac969b1788c457db438c0f34e251adb2c4fac406ba4a13af1de2de52c984`，
改名后一字不差。**基线内容没被「顺手重新生成」过**，这是改名类操作最该盯的一件事。

`nogc_oom_align_16*` 的旧文件残留数实测 = **0**。

---

## 2. 任务 1：16 字节对齐检测力 = 0

### 2.1 先复现复核线的机制判断

复核线给的判断是：对齐是**整体偏移**变了、**相对间距不变**，所以 `.eko` 层结构性测不到。
我按它的口径自己复现，结论一致（**实测**）：

```
拿 align8 变异体当 EKO_BIN 喂给真门禁 → 106 passed / 0 failed
```

机制上说得通：`kAlign` 从 16 改成 8 之后，每次分配仍然从上一个对象末尾按新粒度取整，
「A 紧邻 B」这件事与未变异时完全一样；而 x86-64 对非对齐 `double` 访问不 fault，
于是**不踩坏任何东西**。`.eko` 唯一能看见的是「内容有没有被踩坏」，所以它看不见。

### 2.2 探针：`test/arena_align_probe.cpp`

形态照抄 `test/arena_selftest.cpp`（不依赖 VM、直接 include 产品头、手工编跑）。

**最关键的一行设计**（如果不这么写，整个探针会假绿）：

```cpp
static const uintptr_t REQUIRED_ALIGN = 16;   // 字面量，不是 alignof(std::max_align_t)
```

如果这里写成 `alignof(std::max_align_t)`，变异把 `kAlign` 改成 8 时期望值会**跟着
一起变成 8**，测试照样绿 —— 探针会跟着被测代码一起漂移。场景 D 里有一条
`check(REQUIRED_ALIGN == 16)` 专门把这个性质钉住：将来谁「好心」把它改成推导式，
这一条立刻红。

四个场景，每个都额外断言「确实跑了 N 次 / 确实开了 ≥2 块」，防止「因为根本没跑到而绿」：

| 场景 | 干什么 | 抓什么 |
|---|---|---|
| A 单块全尺寸 | 一块 64KB，size 1..512 全扫，故意不 free | 起点由前一笔 size 决定的链 |
| B 跨块边界 | 分配到开出第 3 块为止 | **块头偏移算错**（只有跨块看得到） |
| C 真实对象尺寸混合 | 16/24/32/…/60 混着分配 800 轮 | 对齐性质对尺寸不敏感 |
| D 阴性对照 | 探针自己的模运算 + 字面量断言 | 证明 `observe()` 不是恒真 |

输出串全用 ASCII：控制台代码页 936 会把中文吞成乱码，而这份自测的输出是要被人读的。

### 2.2.1 怎么跑（探针目前不在门禁里，见 §7.1）

```powershell
$env:PATH = "C:\Environment\cpp\mingw64\bin;$env:PATH"   # g++ 不在默认 PATH
cd D:\project\litematica-preview\ekolang
g++ -std=c++17 -Wall -Wextra -O1 -o build\arena_align_probe.exe `
    test\arena_align_probe.cpp -Iinterpreter -Iinterpreter\core
.\build\arena_align_probe.exe ; echo "exit=$LASTEXITCODE"
```

正常输出末两行是 `checks=9  failures=0` + `RESULT: ALIGN_PROBE_OK`，退出码 0；
任何一个场景查到违例就退 1 并打 `RESULT: ALIGN_PROBE_FAILED`。

本轮实测：从仓库源码树重新编一次，**rc=0 且无 warning**（`-Wall -Wextra`）。

### 2.3 证伪：4 个构建，3 个变异体全红

**实测**（每个变异体都先确认编译通过；`SETUP-ERROR` 一律不记 KILLED）：

```
=== ctrl           exit=0  violations=[0, 0, 0]      checks=9 failures=0
=== M1_kAlign8     exit=1  violations=[128, 0, 5995] checks=9 failures=2
=== M2_kAlign4     exit=1  violations=[256, 0, 8984] checks=9 failures=2
=== M3_dataoffset  exit=1  violations=[512, 33, 12000] checks=9 failures=3

变异体     探针 exit   判读
ctrl       0           SURVIVED（绿）
M1_kAlign8 1           KILLED
M2_kAlign4 1           KILLED
M3_dataoffset 1        KILLED

MUTATION LANDED = True
```

M3 复刻的是 `ArenaAllocator.hpp:288-297` 注释里记的**真踩过**的 bug：
`dataOffset()` 返回 32 而真实 data 在偏移 24，于是每次分配少 8 字节对齐。

**探针的检测力是分层的，这里摊开说，不含糊**：

- 场景 **A / C** 抓全部三个变异体。
- 场景 **B 抓不到 M1/M2**（违例数 0）。原因是可推导的：块基址来自
  `::operator new`（16 对齐），每块首笔落在偏移 0，所以「整体偏移」类变异
  在跨块处不留痕迹。B 只对 M3（块头偏移算错）敏感，33 次全中。
- 所以：**只跑 B 会漏掉 align8**。A/C 才是主力，B 是窄场景但值得留。

第一版探针在 ctrl 上就红过一次（场景 B 断言 `blockCount() >= 2` 但只开了 1 块
—— `MIN_BLOCK_SIZE` 是 64KB，我分配量不够）。这说明「只测 ctrl」也不够，
必须四组一起看。

### 2.4 `nogc_oom_align_16` 的命运：改名，不删

结论：**改名**，因为它测的东西是真的，只是名字在说谎。

`.eko` 的实体测的是「即使对齐不是 16，分配器也没有踩坏别人的数据」——
14400 个对象、canary + 数组标记 + 字符串三种请求尺寸，值 652 行。删掉它等于扔掉
一份真实的覆盖率。**文件名改成它真正测的东西**：`nogc_oom_no_corruption`。

改名同时改了两处让「名字」和「末行 token」一致：

- 文件名 `align_16` → `no_corruption`
- 末行 token 上一轮已从 `ALIGN_16_OK` 改成 `NO_CORRUPTION_OK`，本轮保留

文件头补上了指向 C++ 探针的说明，并更新了「为什么本语言验不了对齐」那一节
（原文写的是「要验证它必须加 C++ 探针……那是 C++ 单元测试的事」——现在这件事做了）。

改名后三模式复测（**实测**，exe `1992e8cc…`）：

```
(无 --gc，即默认 mark-sweep)  rc=0  stdout=129 B  归一后 124 B  与 .expected 逐字节相同=True
--gc=none                     rc=0  stdout=129 B  归一后 124 B  与 .expected 逐字节相同=True
--gc=mark-sweep               rc=0  stdout=129 B  归一后 124 B  与 .expected 逐字节相同=True
三模式全绿 = True
```

两点口径记在这里：

- `--gc=default` **不是合法值**（实测报「未知 GC 策略 'default'」），
  默认就是 mark-sweep。「三种模式」= 无 flag / `--gc=none` / `--gc=mark-sweep`。
- 比对必须做 **CRLF→LF 归一**：Windows 上 `ekoc` 打印 `\r\n`，`.expected` 存 `\n`，
  差的 5 字节就是那 5 个 `\r`。我的第一版复测脚本**忘了归一化**，
  于是 129 B vs 124 B 报成「三模式全红」，差点把一份正确的基线说成坏的。
  全项目同一口径在 `gen_expected.py` 与 `verify_expected_manifest.py`
  的 `sha256_normalized` 里都实现了。

---

## 3. 任务 2：清单校验零调用方

### 3.1 接在哪、为什么接在那

接进 `tools/ci_check.py`，位置在「用例发现」**之前**：后面所有数字都建立在
「基线没被洗过」这个前提上，前提不成立时那些数字没有意义。

```
哈希清单校验:          exit=2  不一致=4  未登记=17  僵尸条目=0  孤儿基线=0  清单条目不变量被破坏=0  复现 88 / 89 逐字节复现
```

接线时刻意**不重新实现**任何校验：哪些文件算、哈希怎么归一、能不能复现，
这些口径只在 `verify_expected_manifest.py` 里有一份。这里只做三件事 ——
跑它、把它的 `[P0]` 和 `[P1]` **按原等级**抄进 findings、它自己崩了/输出解析不了
就 P0（**查不了 ≠ 通过**）。

**「不降级 P0」这条规则第一版有漏洞，是本轮第二次返工**（见 §3.1.1）。

代价是明摆着的：**门禁从今天起因为清单不自洽而恒定 exit 2**（当前 23 条来自清单）。
这是**正确状态**，不是回归。那 17 条未登记基线是并发线新产出、尚未审的，
「还没人审」这个标记必须保持显眼。

### 3.1.1 第一次接线漏了 P1（实测抓到的自造缺陷）

第一版的抄录规则是「只把它的 `[P0]` 行抄进 findings」，理由写的是
「等级不变，避免本门禁偷偷降级别人定的级」。**这条规则只写了一半。**

完整规则应该是两条：**既不降级别人定的 P0，也不静默丢弃别人报的 P1。**
只写前半句的后果是：清单校验器的一半结论在门禁报告里**凭空消失**。

实测证据（不是推理）：

```
第一版权威门禁跑完：P0 26   P1 8
  清单门禁那行写着「复现 88 / 89」—— 有一份基线没复现
  但 findings 里 P1 的 8 条**全部**来自 .expected-audit.md 和 ci_check 自身
  清单校验器明明发了这条：
    [P1] 基线不稳定：test_goroutine.expected —— 行集合与基线**完全相同**、
         只是顺序不同（实际 95 字节 / 基线 95 字节）
  它只躺在 build/agent-ci/expected_manifest_report.txt 里。
```

看门禁报告的人不会去翻那个副产物文件，所以「有一个基线是不稳定的」
这件事等于**没报**。这是接线引入了缺陷，不是校验器的缺陷。

修完实测（scoped 跑，14 秒）：

```
哈希清单校验:  exit=2  …  复现 87 / 89 逐字节复现
               ⚠ 2 条 P1 —— 已一并搬进本门禁的框架层问题清单（等级不变）
detail.p0_count = 23   detail.p1_count = 2
门禁 findings 里的 P1 = 10   （8 条原有 + 2 条新搬进来的）
  · 清单校验: 基线不稳定：test_coroutine_args.expected —— 行集合与基线完全相同、只是顺序不同
  · 清单校验: 基线不稳定：test_goroutine.expected        —— 行集合与基线完全相同、只是顺序不同
```

**顺带白捡一个发现**：`test_coroutine_args` 也是顺序不稳定的基线
（8 字节 vs 8 字节，行集合相同、顺序不同）。它此前**没有任何工具报过** ——
清单哈希只能证明 `.expected` 没被改过，证明不了它还对得上现在的源码产出。
这正是把 `--reproduce-all` 接进默认路径换来的东西。

### 3.2 反向对照组：0 / 2 / 0 / 0

**为什么对照组必须在沙箱做**：真实仓库上做不出来。`ci_check` 的退出码逻辑是
`hard or no_golden → 2`，而本仓库 `no_golden = 39`、`.expected-audit.md` 自身还带
2 条 P0 —— **无论清单门禁开不开都是 2**。拿它做对照只能得到「两组都是 2」，
什么都没证明。

沙箱（`%TEMP%\opencode\e7b\sbx`）怎么造的：复制 `test/ tools/ interpreter/` +
`keywords.json`，删掉 39 个无基线的 `.eko`（`no_golden → 0`），把 `.expected-audit.md`
截断到 `## 6.` 之前（§6 是审计作者手写的历史 P0/P1，会把对照组也染红；§0..§5 全保留），
然后**在沙箱里**跑一次 `--update` 重建清单 → 起点 105 条全部一致、schema v2、
复现 106/106。

变量隔离：用 `--only test_multi_assign` 把被篡改的用例（`test_vm.expected`）
排除在 `run_all` 与 `diff_backends` 的视野之外，于是两组之间**唯一的差别就是清单门禁**。

**实测**：

```
1. 干净 + 门禁开         exit=0   复现 106/106
2. 篡改 test_vm.expected exit=2   不一致=1  复现 105/106
3. ★同一棵被篡改的树 + 门禁关★  exit=0
4. 复原 + 门禁开          exit=0   复现 106/106

VERDICT: 对照组成立 —— 0/2/0/0 全部符合预期，差异只由清单门禁一项造成
```

第 3 步是判据：如果拆掉这根线 exit 不是 0，第 2 步的 exit 2 就归因不清。
第 4 步证明不是一次性巧合。

`--no-manifest-gate` 这个开关存在的**唯一**目的就是做第 3 步，日常使用不要加。

### 3.3 顺带：洗白尝试被闸 1 拒绝（实测）

在沙箱里篡改 golden 后试图 `--update` 把篡改洗白：

```
exit=2   被拒绝=True
  拒绝写入 —— 以下已登记条目的哈希与清单不同:
    test_vm.expected  清单 8b8c0a46deec → 磁盘 0a39d434fa5b
  `--update` 只登记新文件,不改已登记条目(append-only)。
```

补充一点口径，避免把两件事混成一件：上面那次「拒绝写入」发生在**沙箱**里
（沙箱复制了真仓库的 goldens 和真清单）。但那 4 条不符是**真仓库的真实状态** ——
真仓库上跑校验器时它们也是 P0（`nogc_alias_arena_adjacent` /
`nogc_root_survives_churn` / `nogc_scope_loop_reuse` / `nogc_scope_shadow_redeclare`，
上一批变异改写留下的）。也就是说闸 1 拦的确实是当前仓库里真实存在的问题，
只不过我没有在真仓库上去执行 `--update` 试它会不会写。

### 3.4 三个**真门禁缺陷**（不是本轮任务，但没有它们接线无法验证）

**(a) `run_script` 缺 `-X utf8` → 门禁的数据源中途死掉。**

`run_all_expected.py` 没有 `sys.stdout.reconfigure`。子进程拿到的是管道 stdout，
Python 就用控制台 ANSI 代码页（本机 936），于是它在 `:549` 打印一个 `⇒` 时抛
`UnicodeEncodeError` **中途死掉**，汇总行根本没机会打出来。

双向对照（**实测**，`MUTATION LANDED = True`）：

```
带 -X utf8 → exit 0，stdout 1893 B，汇总行可见
不带        → exit 1，stdout  382 B，UnicodeEncodeError
```

后果非常严重且长期被忽略：`parse_run_all` 拿到 382 字节残缺输出 → 恒返回 `None`
→ 门禁恒报 P0「找不到汇总行」→ **门禁恒 exit 2，而 VM/native 数字全部无效**。
在这根线修好之前，本门禁的测试数字一个都不能引用。

我一开始误判成「run_all 改了汇总行格式，正则没跟上」。诊断过程值得留档：
`RE_BOTH_SUM` 确实需要兼容新格式（`==== N cases: X passed / Y failed (both/both) ====`
与旧的 `X both-ok / Y need attention` 并存），但那**不是**当时报错的成因；
真正成因是编码崩溃让脚本根本没走到那行。**两个都修了**，正则单测覆盖
旧格式 / 新格式 / 两种 gc 后缀 / 无摘要行 / 总数不一致 / 桶计数不符（6 例全对）。

**(b) `relpath` 跨盘抛异常 → 门禁带 traceback 死掉。**

`os.path.relpath` 遇到跨盘符会抛 `ValueError: path is on mount 'D:', start on mount 'C:'`。
这不是沙箱才有的场景：换被测二进制是常规操作，`$env:EKO_BIN` 指到另一个盘完全正常。

`ci_check.py` 里裸调 `relpath(ekoc, ROOT)` → **整个门禁带 traceback 死掉**，
退出码 1，报告文件根本没写出来。`check_build_freshness.py` 里同一个调用更隐蔽：
被 `except` 捕获成「新鲜度检查抛异常」，于是门禁报「**无法判定 ekoc 的新鲜度**」。
判据本身没错（查不了≠通过），但**归因错了**：真实原因只是「想显示个路径却崩了」，
报出去却变成「数据不可信」，会让人去查错的方向。

两处都加了 `disp_rel()` 兜底（与 `verify_expected_manifest.py` 里已有的同名函数同款），
8 个 `relpath` 调用点全部替换。单测：同盘返回相对路径，跨盘返回绝对路径、不抛。

**(c) `--json` 里没有清单门禁的数据。** 补了 `expected_manifest` 字段。

---

## 4. 任务 3：`gen_expected.py --force` 能洗白好基线

### 4.1 事故机制

旧版的顺序是：**无条件写文件 → 打印 exit → 非零才 exit 1**。

```
程序失败 + 该用例已有一份好基线
  → stdout 往往是空的（错误全在 stderr）
  → 好基线被覆盖成 0 字节
  → exit=1 是在写完之后才报的，数据已经没了
```

`--force` 是唯一闸门，而它**根本不查 rc**。

### 4.2 四道闸

| 闸 | 条件 | 动作 | 退出码 |
|---|---|---|---|
| 1 | 已存在且无 `--force` | 拒绝，**不跑 VM** | 2 |
| 2 | 程序退出码非零 | 拒绝写入，一个字节都不碰 | 2 |
| 3 | 归一后输出为空 | 拒绝写入 | 2 |
| 4 | 写盘方式 | 先写同目录临时文件 → `os.replace` 原子换名；覆盖前留 `.bak`，可 `--restore` 回滚 | 0 |

闸 2 的做法**不是发明**，是照抄同仓库 `mkexpected.py:57-62`
（`if v.returncode != 0: continue`，在写之前跳过）。

闸 3 的依据是扫描不是估计：本仓库 **106 份 `.expected` 没有一份是 0 字节**。
**刻意不给逃逸开关** —— 加一个 `--allow-empty` 等于把闸 2/3 重新变成
「要手敲才生效」，那正是本脚本要消灭的东西。

退出码 `2 = 拒绝且磁盘一个字节都没变` 是新增的可区分码，便于脚本判定「什么都没发生」。

### 4.3 沙箱对照组 A–E（实测）

对照组用的是**旧版脚本的原文**（照抄改坏之前那 45 行，标 `OLD`），所以这是真正的
双向对照，不是「新版自己说自己好」。被测 exe `1992e8cc…`。

```
A 闸 1  已有好基线 + 无 --force        新版 exit=2  基线 24 字节 未变=True  VM 未跑

B ★核心判据★ 已有好基线 + --force + 程序失败
  先确认前提：bad_prog rc=1  stdout=0 字节
  旧版  exit=1   bad_prog.expected  36→0  字节   DESTROYED
  新版  exit=2   bad_prog.expected  36→36 字节   INTACT
     拒绝写入：程序退出码 1（非零）。
     这个用例现在是**跑挂的**。旧版脚本在报错之前就已经把 stdout 写进
     基线了，于是错误输出（往往是空的）被固化成黄金，门禁从此全绿 ——

C  没有基线 + --force + 程序失败
  旧版  exit=1  生成了基线=True   大小=0
  新版  exit=2  生成了基线=False  大小=None

D  已有好基线 + --force + 程序正常
  exit=0  写成功 24 字节  备份存在=True  备份内容==旧内容=True
  --restore exit=0  回滚后 == 旧内容: True

E  程序 rc=0 但输出 0 字节
  新版 exit=2  基线 14 字节  未被清空=True
```

与复核线量到的「25 字节 → 0 字节 DESTROYED」形态一致（我这里是 36 → 0）。

**B 组第一次跑出了一个假结论**：两个脚本都报 INTACT。原因是判据文件选错了 ——
脚本按用例名决定写哪个文件，我喂的是 `bad_prog` 却去检查 `good_prog.expected`，
**一次都没碰到被写的那个文件**。覆盖型破坏测试最容易踩这个坑，记在
`%TEMP%` 的实验脚本注释里了。

这一轮还踩了第二个同类坑，值得单列（§2.4）：复测改名后的用例时，我用
「逐字节相同」当判据，忘了 CRLF→LF 归一，于是**把一份正确的基线报成三模式全红**。
两次都是「判据本身写错了，而结论看起来很确定」。对照组实验里，
判据文件和判据口径和被测对象一样需要复核。

### 4.4 同样的护栏套到 `--update`：闸 3 显式人工确认

`--update` 加了一道「需要显式人工确认」，位置在**复现闸之后、写盘之前**。

不是放在最前面：确认必须针对**最终名单**（真的通过复现的那些）。放最前面的话，
人确认的是一份还没验证的意向清单，中间还会被复现闸改掉，确认就名不副实。

```python
ap.add_argument("--yes", action="store_true", ...)
```

- 交互式终端：要求手输 `UPDATE`，其它任何输入都取消。
- **非交互式（CI / 流水线，stdin 不是 tty）：直接拒绝执行。**
  这是有意的 —— 流水线里批量登记基线这件事本身不该是顺手能做的。
  真要批量，先 `--dry-run` 人工看名单。

实测（沙箱，**两条路径都验了**）：

```
1. 造一份能复现的新基线 → `--update` 无 --yes（stdin=控制台）
   exit=2   清单 sha 变了=False     拒绝
2. 同一棵树 → `--update --yes`
   exit=0   清单 sha 变了=True      [OK] brand_new_case.expected 两后端均逐字节复现
3. `--update --dry-run`
   exit=0   清单 sha 变了=False     「以上均为将要发生的变更，**未写盘**」
4. `--update` 且 stdin=DEVNULL（真正的 CI 形态）
   exit=2   清单 sha 变了=False     走「不是交互式终端」分支
```

另外还观察到一件值得说的事：沙箱里 `--update` **拒绝登记 `test_goroutine.expected`**，
理由是「`--gc=none` 实际输出与 `.expected` 不一致（实际 95 字节 / 基线 95 字节）」。
那正是 §5 说的那个 flaky 用例 —— 钉住的基线 exe 早于 3 个 flaky 的修复。
**闸 2 在正确工作**：一份在基线 exe 下不能逐字节复现的基线，不该被登记。

---

## 5. 任务 4：过期 golden，默认校验路径发现不了

### 5.1 实测数字：12 / 106（不是 11）

```
配对（有 .expected 且有同名 .eko）   = 106
  .expected 比 .eko 旧（>1s 容差）    = 12
     test_class_map.expected          落后 3337.0 分钟  [已登记]
     nogc_oom_no_corruption.expected  落后  919.3 分钟  [未登记]
     nogc_mode_oracle.expected        落后  255.0 分钟  [已登记]
     nogc_eq_chan.expected            落后  248.6 分钟  [未登记]
     test_astar.expected              落后  193.7 分钟  [已登记]
     其余 7 条 0.1 ~ 6.8 分钟
```

复核线报的 11 个与工具一致；差 1 个是因为本轮把 `nogc_oom_align_16` 改名成了
`nogc_oom_no_corruption`，改名时我编辑了文件头，`.eko` 变新了 —— 它现在是**真的**过期。

我第一次自己扫的时候得出了一个 **67** 的数字，是**错的**：脚本里
`lag = mtime(expected) - mtime(eko) > 0` 判的是「expected 更新」，而正常情况恰恰如此。
工具里方向是 `lag = mtime(eko) - mtime(expected) > 容差`。这类符号错误会让报告里
每个数字都不可信，所以特意记在这里。

### 5.2 mtime 这个信号的权重必须说清楚

它是**工作副本局部**的，当 P0 会变成假警报源：

1. **git 不保存 mtime。** 全新 clone 里所有文件都接近 checkout 时刻，
   这一节会报「0 个过期」，而基线照样可能是不对的。
2. **批量拷贝 / 批量 touch 会让整片文件同时「变旧」**，造成成片假阳性。
   本仓库就有一个现成例子：`test_class_map.expected` 落后 3337 分钟，但它的 `.eko`
   mtime 是 09-29 10:43 —— 和一整批文件同一时刻，是批量操作的痕迹，
   不是「有人改了这个用例」。

所以默认路径里它**只报事实、不进 findings、不影响退出码**；要报进门禁用
`--stale-strict`（转成 P1，实测 12 条）。

### 5.3 硬判据：`--reproduce-all`

「基线还成不成立」只有实跑能回答。用基线 exe 把每份**已登记**基线跑一遍，
**两个 GC 模式都跑**，逐字节对比，**完全不依赖任何时间戳**。

**实测**：

```
全量复现闸：对 89 份已登记基线逐个实跑（--gc=none + --gc=mark-sweep）
  exe: build/baseline/ekoc.exe
  进度 89/89   通过 88   不通过 1

复现结果: 88 / 89 逐字节复现
  [不通过] test_goroutine.expected
     test_goroutine: --gc=none 实际输出与 .expected 不一致（实际 95 字节 / 基线 95 字节）
```

**用时 9 秒**（89 × 2 = 178 次 VM 调用）。

一条诚实的判读，**而且它是本轮最重要的一次返工**：第一次测出 88/89（`test_goroutine` 挂），
十几分钟后**同一 exe、同一 `.eko`**（mtime `09-29 20:21`、sha256 都没变）再跑给出 89/89。

**所以那 5 条差异不来自文件被改，只来自同一输入两次跑出不同字节。**
单独测率（30 轮 × 2 模式 = 60 次调用，3 秒）：

```
--gc=none        复现 19 / 30   不复现 11   (37%)
--gc=mark-sweep  复现 18 / 30   不复现 12   (40%)
```

差异内容是 **goroutine 完成顺序**：

```
实际: worker A done / worker C done / worker D done / worker E done / main: launched 5 workers / worker B done
基线: main: launched 5 workers / worker A done / worker B done / worker C done / worker D done / worker E done
```

基线把某一次交错录成了黄金。**我接线时的第一版把这种失配一律报成 P0，
那等于造了一个 37–40% 概率随机红的门禁。** 随机红的门禁比没有门禁更糟 ——
人没法把「这次红」和自己的改动对应起来，于是要么学会忽略它（连带忽略真的
坏基线），要么每次都去查错方向。

### 5.3.1 改成「顺序 / 内容」两级分类（判据是确定性的，不是抛硬币）

第一版想用「重试 N 次，通过就算不稳定」—— **这也是抛硬币**。按量到的率，
单个 case 一轮「两个模式都过」的概率约 0.38；只重试 1 次的话被误判成
「确定性失配」的概率还有 0.62² ≈ **39%**。所以没这么做。

改用**同一次比较就能定性**的判据：输出的**行集合**与基线完全相同、
只是顺序不同 → `order`；行集合就不同 → `content`。

| 归类 | 判据 | 严重级 | 处置 |
|---|---|---|---|
| `ok` | 两模式逐字节相同 | — | 通过 |
| `order` | `sorted(实际行) == sorted(基线行)` | **P1** | 让输出与顺序无关，**不是**重新登记基线 |
| `content` | 行集合不同，且重试 3 次仍失败 | **P0** | 先分清是「用例改了」还是「exe 过期」 |
| `runtime`/`orphan` | 程序失败 / 超时 / 无同名 `.eko` | **P0** | 查不了 ≠ 通过 |

**证伪（这一段的重点：证明我没把关掉检查）**：

```
A. 真实仓库重复跑全量复现 ×5 —— test_goroutine 每次都落在 [顺序/不稳定]
   第 1 次  rc=2  归类=order  复现 87/89
   第 2 次  rc=2  归类=order  复现 88/89
   第 3 次  rc=2  归类=order  复现 88/89
   第 4 次  rc=2  归类=order  复现 87/89
   第 5 次  rc=2  归类=order  复现 88/89
   → 5/5 归类为 order，落进 P0 的次数 = 0

B. 沙箱：把 golden 的**内容**改掉（删一行 + 换数字）
   → [P0] 基线复现失败（内容失配，重试 3 次仍失败）        ← 检查没被关掉
C. 沙箱：只把 golden 的行**倒序**（行集合完全一样）
   → [P1] 基线不稳定：行集合与基线**完全相同**、只是顺序不同
D. 沙箱：复原
   → rc=0  复现 106/106，未被列出
```

复现**分子**仍然每次不同（87/89、88/89）—— 这是**如实**：那个用例就是不确定的，
报告它每次都不一样才对。关键区别是它现在**不再伪装成一条 P0**，
而是稳定地、以 P1 的身份、被单独列出来等人修。

**一个我没验到的分支，明说**：`kind == "content"` 里「重试中某一次通过 →
判为不稳定」这半条，本轮**一次都没被真实走到**。走到的是它的反面
（B 组：内容被改 → 重试 3 次全失败 → P0）。所以这一半目前是
**代码写了、逻辑读起来通，但只有分析没有实测**。要实测它需要一个
「内容会变、但不是纯重排」的不确定用例；造这种用例要往 `test/` 里加文件
并登记，而本轮的纪律是不碰清单，所以没造。已知会稳定走到这半条的输入
长什么样：`test_goroutine` 那种行集合相同的会走 `order` 分支提前短路，
所以它永远到不了这里 —— 这条分支的触发条件目前是**未知**的，
不是「很难触发」，这一点我没法证明。

**9 秒的硬判据没有理由留在 opt-in 里** —— 一个便宜到这个程度的检查被留在
可选开关里，等于下一任接手的人不会开它。所以接进了门禁默认路径
（`--no-reproduce-all` 保留）。

现在门禁摘要那一行长这样：

```
哈希清单校验:   exit=2  不一致=4  未登记=17  僵尸条目=0  孤儿基线=0  清单条目不变量被破坏=0  复现 87~89 / 89 逐字节复现
```

（复现的**分子每次跑都不一样**，因为有两个顺序不稳定的基线在掷硬币。
稳的是它们的**归类** —— 永远 P1「顺序/不稳定」，永远不是 P0。详见 §5.3.1。）

---

## 6. 门禁的唯一权威命令 + 实跑输出

```powershell
# 从 ekolang 目录
$env:EKO_BIN = "D:\project\litematica-preview\ekolang\build\baseline\ekoc.exe"
python -X utf8 tools\ci_check.py --out build\agent-ci\ci_check_report.txt --json

# 被测二进制 sha256（必须一起看）
build\baseline\ekoc.exe = 1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79
```

**终版实跑输出**（`ci_check.py` sha256 `bfe1fd7d116c9020d77f76499a292188db61be520920bb11b033a96f6c3177b3`，
即含 P1 搬运的那一版）：

```
exe sha256   = 1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79
清单 sha256  = 67e717549bcdcd025d09308dd130b09020fc87481fb55b89e242788240a90209   ← 全程未变
ci_check sha = bfe1fd7d116c9020d77f76499a292188db61be520920bb11b033a96f6c3177b3
=== 权威门禁 exit=2  用时=325s ===

ekoc        : build\baseline\ekoc.exe
             sha256:1992e8ccbe3c   1333206 字节
源码新鲜度  : 新鲜（比所有 48 个源文件都新）
ekoc 指纹   : 全程未变（1992e8ccbe3c…）
哈希清单校验: exit=2  不一致=4  未登记=17  僵尸条目=0  孤儿基线=0  清单条目不变量被破坏=0  复现 88 / 89 逐字节复现
               ⚠ 23 条 P0 —— 清单不自洽，本门禁因此 exit 2
               ⚠ 1 条 P1 —— 已一并搬进本门禁的框架层问题清单（等级不变）
gated       : 106
no_golden   : 39
tally       : {'PASS': 72, 'NOT_CORROBORATED': 34}
tier_summary: {'L1': 38, 'L2': 13, 'L3': 22, 'L4': 0}
findings    : P0 25   P1 9
退出码 2 —— 框架层问题（静默跳过 / 数据源不自洽）
```

P0 / P1 的来源（从 `--json` 里逐条重新数出来的，不靠记忆）：

| 等级 | 来源 | 条数 | 说明 |
|---|---|---|---|
| P0 | 清单·未登记 | 17 | 用户已定「那 17 条不查了」→ **保持红是正确状态** |
| P0 | 清单·哈希不符 | 4 | `nogc_alias_arena_adjacent` / `nogc_root_survives_churn` / `nogc_scope_loop_reuse` / `nogc_scope_shadow_redeclare` |
| P0 | 清单·schema v1 | 2（报告里出现 2 次，是同一条的头部 + 明细） | 闸 1 因此未生效 |
| P0 | `.expected-audit.md` | 2 | P0-A / P0-B，审计文件自带的 |
| P1 | 清单·基线不稳定 | 1 | `test_goroutine`（顺序不稳，**没有**被当成 P0） |
| P1 | `.expected-audit.md` | 4 | |
| P1 | `ci_check` 自身 | 4 | |

`25 = 17 + 4 + 2 + 2`（schema 那条在报告里出现两次，头部一次、明细一次）。

**「复现 88 / 89」这一行每次跑都不一样，这是如实的，不是我没测准。**
那个分子会随 `test_goroutine` 这次复不复现而在 87–89 之间跳；变的只有**分类**——
它现在稳定地落在 P1「顺序/不稳定」桶里，不再伪装成一条 P0。
`test_coroutine_args` 同样是顺序不稳的基线，只是率更低，这一轮没撞上；
上一轮 scoped 跑时它以 P1 出现过（见 §3.1.1）。

还有一条本轮**没有**出现、但早一轮出现过的 P0，值得写在这里：
**「本轮运行期间 test/ 目录被改动」**（`ci_check.py` 自带的检查 —— 早一轮
325s 前的那次跑里，`test/` 的内容签名从 `66a99b90ecf9` 变成 `fd113e8e6f94`，
它就报 P0 并注明「新用例没被跑到」）。**这是门禁在正确工作**，也是本轮
所有数字必须被当作**某一瞬间的快照**来读的直接证据 —— 我自己在 `test/` 下的改动
（`gen_expected.py` 10:20、`verify_expected_manifest.py` 10:47、
`arena_align_probe.cpp` 09:53、`nogc_oom_no_corruption.eko` 09:55）
全部早于开跑时刻，所以那个签名变化来自并发线加用例，不是我的改动。
它这轮没出现，**只说明这轮跑的过程中没人动 `test/`**，不代表那个检查失效。

这个 2 是**正确状态**，不是回归。想让它变绿，正确做法是逐条走
`--amend` / `--update --yes` 留痕，不是绕过检查。

---

## 7. 还剩什么

| 项 | 谁需要看 | 说明 |
|---|---|---|
| 17 条未登记基线 | **人**（用户已明确「不查了」） | 保持红着是**正确状态**。「还没人审」这个标记必须显眼 |
| 4 条哈希不符 | **人** | `nogc_alias_arena_adjacent` / `nogc_root_survives_churn` / `nogc_scope_loop_reuse` / `nogc_scope_shadow_redeclare`，是上一轮变异改写留下的，需要 `--amend` 逐条写理由 |
| schema 仍是 v1 | 人 | 闸 1 因此**未生效**（`--update` 仍能覆盖历史哈希）。升到 v2 需要走一次迁移，属于要人决定的改动 |
| `test_goroutine` 基线不稳定 | **人**（P1） | 不复现率实测 `--gc=none` 11/30、`--gc=mark-sweep` 12/30；差异是 5 个 goroutine 的**完成顺序**。基线把某一次交错录成了黄金。处置：让输出与顺序无关（例如按 worker id 排序后再打印），**不是**重新登记基线 |
| `test_coroutine_args` 基线不稳定 | **人**（P1） | 接线后**新发现**的第二个顺序不稳定基线（8 字节 vs 8 字节，行集合相同）。此前无任何工具报过。处置同上 |
| `no_golden = 39` | 人 | 39 个 `.eko` 没有 `.expected`，从不被任何 runner 跑到。`nogc_lifetime_escape` 是唯一一个 `nogc_*` |
| 12 条过期嫌疑 | 人（分诊） | mtime 只是提示；真判据是 `--reproduce-all`，已进默认路径 |
| `gen_unit_tests.py` | 上一轮已报 | 防御 1 后门：`:133-142` 无条件覆盖 10 份已登记 golden。不在我可动范围内 |
| 场景 B 的窄敏感性 | 否 | 已记录：只抓块头偏移算错，抓不到 align8 |

### 7.1 「做不完」的部分

没有。全部四条都关掉了，且每条都有独立对照组。

但要说清一个**没做**的东西：探针（`arena_align_probe.cpp`）**目前是手工编跑的**，
和 `arena_selftest.cpp` 一样，形态上和本轮 4 组对照都不冲突。
`ci_check.py` 没有编它，**要人拍板**。

不擅自加的三条理由（不是"来不及"）：

1. 门禁会因此**依赖 g++ 在 PATH 里**。这台机器上 g++ 不在默认 PATH
   （`C:\Environment\cpp\mingw64\bin` 要手动加），而 `ci_check.py` 现在
   连 `run_all_expected.py` 的 native 编译都是靠它 —— 再加一条路径依赖，
   失败面变宽。
2. 它会引入一个**全新的失败模式**："探针编不过" 和 "对齐错了" 在退出码上
   区分不开。native 用例失败至少还能看出是哪个用例，探针只有一个 exit code。
3. 探针带的是**变异体专属的断言**（场景 D 钉住 `REQUIRED_ALIGN == 16`），
   它验证的是"探针自己没被改坏"，而变异体本身不在仓库里。日常跑它，
   变异体那一半的证明力是拿不到的 —— 只能证明"今天没退化"。

代价是：`.eko` 层的用例仍然看不见 16 字节对齐（§2.1 已证），所以对齐这条线
在门禁里目前是**空的**。要么接受这个空缺，要么接受上面三条代价。

---

## 8. 纪律声明

- **`--update` 在真仓库上一次都没跑。** 证据是 `.expected-manifest.json` 的
  sha256（`67e71754…`）**与 mtime（2026-10-01 14:18:57）都没变**，每次沙箱实验前后各核一遍。
  唯一一次 `--update` 在 `%TEMP%` 的沙箱里。
- **17 条未登记基线保持未登记。** 用户已明确「那 17 条不查了」，所以保持红着。
- **所有跑测结论都附 exe sha256**（`1992e8cc…`）。
- **变异体先自证生效再引用结论**：align 探针 4 组 `MUTATION LANDED = True`；
  `-X utf8` 双向对照 `MUTATION LANDED = True`。
- **`SETUP-ERROR` 一律不记 KILLED**：M3 第一版编译不过（我把 `dataOffset` 改名了
  导致 `dataOf` 引用不到），改对锚点重跑才是真 KILLED。
- **只动了 ekolang。** `tools/aigit`、`Litematic-Viewer` 未触碰。
- **没 push。**
- **临时目录已删除并复核。** 本轮所有沙箱、脚本、抓取输出都在
  `C:\Users\Public\tmp\opencode\e7b\`（删除前 529 个文件 / 11,147,981 字节 /
  51 个子目录）。收尾时 `Remove-Item -Recurse -Force` 删掉，复核 `Test-Path`
  返回不存在。同根目录下其它条目属于别的线，未触碰。
- 仓库内也复核过没有沙箱残留：`*.bak` 0 个、`*.tmp` 0 个。
  `__pycache__` 收尾时是 3 个（`doc/` `test/` `tools/`，共 4 个 `.pyc`），
  已删，复核后仓库内 `__pycache__` 目录数 = 0。
  但要说清这**不是一条持久不变量**：任何一次 `python ...py` 都会重新生成它
  （我跑 `py_compile` 时它们就又冒出来了，是删完再核的过程中被我自己重建的）。
  写这一条是记「收尾那一刻是干净的」，不是承诺它一直干净。