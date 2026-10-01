# 修复:字节码缓存把 int64 常量截断成 u32(B0.1)

执行人:独立会话(未参与此前 `doc/verify-value-markbit-preconditions.md` 的调研,本次先自行复现再动手)
基线:`ai/20260930-204257-struct-chan-audit` = `be191d0`
改动范围:**只有 `interpreter/bytecode/BytecodeFile.hpp`**(69 增 / 15 删)+ 新增 `test/test_bytecode_cache.py`
日期:2026-10-01

---

## 0. 结论速览

| 项 | 结果 |
|---|---|
| 报告里的 bug 是否真实存在 | **是,第一次跑就复现** |
| 修了几处截断 | **不止整数一处**:整数、字符串长度、三个计数,共 6 个字段 |
| 版本 | `VERSION` 4 → **5**,旧缓存作废 |
| 74/74 | 连跑 **3 次,3 次都是 74 passed / 0 failed** |
| 新增回归测试 | `test/test_bytecode_cache.py`,6/6 通过;**在修复前的二进制上会 FAIL**(已验证) |
| `check-encoding.ps1` | **exit 0** |

**但本报告最重要的一条发现不是这个 bug,而是:**

> **`test/run_all_expected.py:98` 硬编码了 `--no-cache`。**
> 整套 golden 测试**从结构上就绕开了字节码缓存**,一次都不创建 `.bc` 文件,
> 也就一次都走不到被修的代码路径。
>
> 所以「74/74 通过」从来就不是这个 bug 的证据 ——
> 修之前跑 1 次是 74/74,跑 3 次也是 74/74,**跑 74 次也是 74/74**。
> 任务书里「它们可能只是运气好」的说法需要更正:**不是运气好,是根本没测到。**

---

## 1. 我自己的最小复现

### 1.1 探针

`build/agent-b01/repro_big.eko`(我自己写的,不依赖任何黄金文件):

```eko
big := 5000000000
print(big)
```

### 1.2 实测输出(修复前,`ekoc_base.exe`)

```
run 1 (--no-cache): 5000000000
run 2            : 5000000000
run 3            : 705032704
run 4            : 705032704
```

`705032704 = 5000000000 mod 2^32`。**报告里的结论成立,我不需要修正它。**

### 1.3 用解释器自己的日志确认缓存确实命中了

不是「我猜它读了缓存」,而是让 `ekoc --debug` 自己说:

```
run 1: [5:7] INT 5000000000
       5000000000                      <- 无 "cache hit" 行
run 2: === Bytecode cache hit (format v4) ===
       705032704
```

**最刺眼的一条对照实验:** 把缓存文件全部字节改成 `0xFF`(彻底损坏),再跑:

```
缓存被填成 0xFF -> 输出 5000000000   (正确,因为文件坏了 -> 重编译)
缓存保持合法     -> 输出 705032704   (错误,因为文件"好" -> 被采纳)
```

**缓存让程序比没有缓存更糟。** 这比「第二次跑结果不同」更能说明问题的性质:
不是缓存偶尔失灵,是**一个内容错误但结构合法的缓存,会稳定地、稳定地把正确答案换成错的**。

### 1.4 字节级证据:损坏发生在**写**侧

`build/agent-b01/dump_bc.py` 按格式解剖缓存文件(`5000000000` 那个):

```
  MAGIC            = 'LKGB'
  VERSION          = 4
  CONST_COUNT(1B)  = 6
      const[4] INT   u32=705032704      <-- 写进去的时候就已经是 705032704
```

即:**不是读的时候解错,是写的时候就只存了低 32 位。** 这决定了修复必须
「拓宽位宽 **且** 作废旧缓存」,而不能只在读侧做兼容。

---

## 2. 常量池 / 文件各字段的截断情况表(逐个查,附实测)

下表每一行都有实测支撑,不是读代码推测。判定方法统一为:
**同一份源码,`--no-cache` 的输出 与 命中缓存的输出 必须逐字节相同。**

| 字段 | 原写法 | 是否截断 | 实测证据 | 处置 |
|---|---|---|---|---|
| 常量 `INT` 值 | `writeU32` / `readU32` | **是,int64→u32** | `4294967296→0`、`5000000000→705032704`、`INT64_MAX→4294967295`、`-4294967296→0`、`-5000000000→-705032704` | 改 `writeU64`/`readU64` |
| 常量 `STRING` 长度 | `uint8_t len`(`length` 是 `uint32_t`) | **是,32→8** | 283→**27**、261→**5**、320→**64**,恰好 `mod 256`;`s[299]` 由 `'C'` 变 **`nil`** | 改 `writeU32`/`readU32` |
| `functions.size()` | `static_cast<uint8_t>` | **是** | 260 个函数的程序,文件里 `FUNCS` 写成 **26**;独立解析器读出 `consumed=1127 / filesize=9977 *** MISMATCH ***` | 改 `writeU32`/`readU32` |
| `constants.size()` | `static_cast<uint8_t>` | 是,**但不可达** | 编译器 `Compiler.hpp:212/346/366` 用 `idx >= 256` 挡住;我扫了 252/253/254/255,全部被 `constant pool overflow` 拒绝 | 一并改(防御,零成本) |
| `f.name.size()` | `static_cast<uint8_t>` | 是,理论不可达 | 未构造出 ≥256 字符的函数名 | 一并改 |
| 常量 `FLOAT` | 拆两个 `u32` | **否** | `1.7976931348623157e308`、`5e-324`、`-1.79769...` 往返**全部一致** | **不动**(确认无需改) |
| 常量 `NIL` | 不写 | 否 | — | 不动 |
| 常量 `BOOL` | 1 字节 | 否 | — | 不动 |
| `nlocals` | `uint8_t` | 是,但不可达 | 254 个局部变量可过,255 起报 `register overflow: too many live values (max 255)` | 不动(寄存器分配器已封顶) |
| `arity` | `uint8_t` | 理论不可达 | 未构造出 ≥256 参数的函数 | 不动 |
| `FunctionInfo::entry` | `writeU16` | 理论不可达 | 需 >64KB 字节码才到边界 | 不动 |
| `hash` 长度 | `writeU16` | 否(恒为 16) | — | 不动 |
| `bytecode.size()` | `writeU32` | 否(需 >4GB) | — | 不动 |

### 2.1 两个值得单独说的发现

**(a) 负数为什么「看起来」没事。**
`-70000`、`-2147483648` 往返正确,但 `-4294967296 → 0`、`-5000000000 → -705032704`。
原因是编译器把负数字面量拆成「正数常量 + 取负指令」,所以负数本身是好的,
**坏的是它的幅值**:`-5000000000` 存的是 `5000000000`,读回变 `705032704`,再取负得 `-705032704`。
只看小负数会误判成「负数没问题」。

**(b) `functions.size()` 这条:文件确实坏了,但目前没造成错误输出。**
260 个函数的程序,修复前往返输出**一致**。原因是 FUNCS 被截成 26 之后,
整个流错位,`parse()` 读出来的字节数对不上文件长度 → 返回 false → 重编译 → 输出正确。
**这是运气,不是设计**:如果错位后恰好凑出能读完的字节数,就会静默执行错误字节码。
我把它一并修掉,理由是「已经证明会产生自相矛盾的文件」,而不是「已经证明会输出错值」。

---

## 3. 格式变更与版本 bump

### 3.1 为什么必须 bump,不能就地兼容

`parse()` 的版本闸门在 `MAGIC` 之后立刻:

```cpp
if (ifs.get() != VERSION) return false;
```

旧缓存里那些常量**存的时候就已经只剩低 32 位**,位宽补不回来。
读旧文件只能得到错的值,所以整批作废。沿用文件头 VERSION 2/3/4 的既有做法。

`VERSION = 4` → `VERSION = 5`,并在文件头补了与既有风格一致的说明段落。

### 3.2 实际改动(69 增 / 15 删,读写两侧同步)

| 位置 | 改动 |
|---|---|
| 新增 `writeU64` / `readU64` | 与既有 `writeU32`/`readU32` 同风格(大端逐字节) |
| `INT` 写 | `writeU32(uint32_t)` → `writeU64(uint64_t)` |
| `INT` 读 | `readU32` → `readU64` |
| `STRING` 长度 写/读 | `uint8_t` → `writeU32`/`readU32` |
| `functions.size()` 写/读 | `uint8_t` → `writeU32`/`readU32` |
| `constants.size()` 写/读 | `uint8_t` → `writeU32`/`readU32` |
| `f.name.size()` 写/读 | `uint8_t` → `writeU32`/`readU32` |
| `VERSION` | 4 → 5 |

### 3.3 一处我**自己引入**又**自己堵上**的风险

把字符串长度从 1 字节放宽到 4 字节,等于让 `read()` 能拿到一个 4G 的长度,
而下一行就是 `std::string s(len, '\0')` —— **分配发生在读之前**。
以前 `len` 最大 255,最多分配 255 字节;放宽后一个损坏文件就能让进程 `bad_alloc` 崩掉。
这是我造成的,不能留着。已加:

```cpp
if (len > MAX_STRING_LEN) return false;   // 64MB 上限
if (ifs.gcount() != static_cast<std::streamsize>(len)) return false;
```

顺带记录一个**既有**暴露面(不在本次范围,未改):`bcLen = readU32(ifs)` 之后直接
`bytecode.resize(bcLen)`,同样是先分配后读。它本来就是 `u32`,不是我这次放宽的。

---

## 4. 验证(六条判据逐条实测)

| # | 判据 | 结果 | 实测输出 |
|---|---|---|---|
| 1 | 最小复现连跑两次输出一致 | **通过** | run1--no-cache / run2 / run3 / run4 = `5000000000` `5000000000` `5000000000` `5000000000`(修复前是 `5000000000 5000000000 705032704 705032704`) |
| 2 | 74 passed / 0 failed | **通过** | `==== 74 cases: 74 passed / 0 failed (vm) ====` |
| 3 | **连跑 3 次都是 74/74** | **通过** | `run 1: 74 passed / 0 failed` / `run 2: 74 passed / 0 failed` / `run 3: 74 passed / 0 failed`,三次 `exit=0` |
| 4 | 旧缓存不会被新代码误读 | **通过** | 把合法缓存的 VERSION 字节改成 4 后:`出现 cache hit? False(已拒绝)`,输出 `5000000000`;再跑一次 `cache hit? True`,新缓存 `VERSION=5` |
| 5 | `check-encoding.ps1` exit 0 | **通过** | `OK  no fatal encoding issues (advisory: 174)`,exit 0 |
| 6 | 新增回归测试自身可靠 | **通过** | 修好的二进制 `6/6 通过 exit=0`;**修复前的 `ekoc_base.exe` 上 FAIL**,报出 `5000000000→705032704` 等 5 处差异 |

### 4.1 判据 3 的诚实限定

三次 74/74 是实测通过的,但**它证明不了这个修复** —— 因为套件带 `--no-cache`,
三次跑的都是绕过缓存的路径(见 §0 与 §5.1)。真正覆盖缓存的是:

- `test/test_bytecode_cache.py` → 6/6 通过
- 修复前二进制上同一测试 FAIL

### 4.2 判据 4 的做法说明

我没有「修改前的二进制」可用(我到的时候构建产物已经是最新的),
所以做法是:用新二进制生成一份合法 v5 缓存,**把 VERSION 字节改回 4** 当作旧缓存。
这等价于「旧缓存」,因为版本闸门就在 `MAGIC` 之后第一行,差异全在版本号之后。
我没有伪造一个「真·v4 内容」的文件,那样反而会掩盖「闸门是否真的起作用」。

---

## 5. 需要上游知道的两件事(我没改,不在我的所有权内)

### 5.1 golden 测试对字节码缓存是盲的

`test/run_all_expected.py:98`:

```python
args += ["--no-cache", path]
```

三连实测:跑完 3 轮之后 `test/` 下 `.bc` 缓存数量 = **0**;单独跑
`ekoc --debug test/cmp.eko` 也**没有** `Bytecode cache hit`。

**影响**:任何字节码缓存 / `.lgg` 文件格式的回归,现有套件都抓不到。
要覆盖,只能像我这样另写一个显式跑「带缓存 + 不带缓存」对比的测试。
（另外,`--no-cache` 本身对测试可重复性是**好事**,建议保留;
需要的是**额外**加一个缓存专项测试,而不是去掉 `--no-cache`。）

### 5.2 缓存文件写在**当前工作目录**,不是源文件旁边

实测:源文件放在 `build/agent-b01/tmpsrc/x.eko`,缓存却出现在**仓库根目录**。
我自己的回归测试最初因此往仓库根扔了 14 个 `.lgg_cache_*.bc`(已全部清理,
`git status` 根目录已干净),现在测试内部用 `cwd=临时目录` 隔离。

**影响**:任何不带 `--no-cache` 跑测试/示例的脚本,都会在仓库根留下缓存文件,
污染所有人的 `git status`。这大概率是 `.gitignore` 没覆盖它的原因。

### 5.3 一个我查了但无法下结论的点(如实记录)

`probe_fn260.eko`(260 个函数)修复前写出的缓存里 `FUNCS` 只有 **26**,
而我读到的第 26 条记录(`fn[25]`)名字已经是 `f259`。
这说明**元数据表本身可能不是完整的 260 项**,而不只是「写 1 字节时被截断」。
我没有继续深挖函数表是如何填充的(`out.functions` 的来源在 `Interpreter.hpp` 里,
而那个文件我无权改动)。
**结论层面不受影响**:`FUNCS` 用 1 字节已经实测产生自相矛盾的文件,改成 4 字节是正确的;
但「260 个函数时元数据表到底有几项」这个问题我没有答案,不编。

---

## 6. 我自己的失误(记录在案)

1. **第一次重建根本没生效。** 我用 `Select-Object -First 8` 截断了 g++ 的输出管道,
   PowerShell 提前终止流水线,**g++ 在链接完成前就被杀掉了**,exe 从未重新链接。
   于是我对着一个旧 exe 测了 4 次,全错,差点得出「改了没用」的结论。
   识别方式是:exe 的**字节数完全没变**,而源码里 `VERSION` 已经是 5、缓存里还是 4。
   **教训:验证构建产物前先看时间戳/大小,别默认编译命令跑过就等于产物是新的。**

2. **我第一版回归测试的断言写错了。** 我以为 `s[199]`(多字节 UTF-8 字符串)
   应该返回字符,实测它返回 `nil` —— 因为 `len()` 返回**字节数**,
   下标落在字符中间的字节上就是 `nil`。**是我的断言错了,不是代码错了。**
   先测语义再写断言,顺序不能反。

3. **我一开始把「跑不通」当成了「往返一致」。** 4 个大探针因为撞上
   `constant pool overflow` 而 exit 1、输出为空,我的运行器比较两个空串,
   报了 `YES`。**空 == 空 是空洞的通过。** 后来加了退出码与输出非空检查才发现。

4. `Out-File -Encoding utf8` 写出 BOM,ekolang 的 Lexer 直接报 `非法字符`。
   凡是含非 ASCII 的探针,我都改用 Python 显式 `encoding='utf-8', newline='\n'` 生成。

---

## 7. 复现方式

```powershell
cd C:\poject\litematica-preview\ekolang

# 自建带修复的二进制（不碰 interpreter/ekoc.exe）
New-Item -ItemType Directory -Force -Path build\agent-b01 | Out-Null
g++ -std=c++17 -Wall -Wextra -O2 -Iinterpreter -o build\agent-b01\ekoc.exe `
    interpreter\main.cpp interpreter\console\console.cpp -lws2_32

$env:EKO_BIN = "$PWD\build\agent-b01\ekoc.exe"

# 1) 最小复现：同一个文件连跑 4 次
python build\agent-b01\run_cache_roundtrip.py build\agent-b01\ekoc.exe build\agent-b01\repro_big.eko

# 2) 完整探针组（int64 边界 / 浮点极值 / 长字符串 / 260 函数）
python build\agent-b01\gen_bounds.py
python build\agent-b01\gen_fn260.py
python build\agent-b01\run_cache_roundtrip.py build\agent-b01\ekoc.exe `
    build\agent-b01\probe_int.eko build\agent-b01\probe_float.eko `
    build\agent-b01\probe_string.eko build\agent-b01\probe_fn260.eko

# 3) 旧格式缓存被拒绝
python build\agent-b01\verify_old_cache_rejected.py

# 4) 正式回归测试（提交进仓库的那一个）
python test\test_bytecode_cache.py

# 5) 证明测试有效：指向修复前的二进制，应当 FAIL
$env:EKO_BIN = "$PWD\interpreter\ekoc_base.exe"
python test\test_bytecode_cache.py     # 预期 exit 1

# 6) 完整套件连跑 3 次
Remove-Item Env:\EKO_BIN
python test\run_all_expected.py
python test\run_all_expected.py
python test\run_all_expected.py
```

---

## 8. 交付物

| 文件 | 说明 |
|---|---|
| `interpreter/bytecode/BytecodeFile.hpp` | 唯一改动的源码。6 个字段位宽修正 + `VERSION` 4→5 + 读侧损坏文件闸门 |
| `test/test_bytecode_cache.py` | 新增回归测试。6 个用例,带缓存 / 不带缓存输出必须一致 |
| `build/agent-b01/`(gitignored) | 探针、运行器、缓存解剖器、构建日志 |

**未改动**:`interpreter/vm/VMOptimized.hpp`、`interpreter/vm/VM.hpp`、
`interpreter/Interpreter.hpp`、`interpreter/core/` 全部、任何 `test/*.expected`、
`test/run_all_expected.py`。工作区里这些文件的改动全部来自并行的另一条线。