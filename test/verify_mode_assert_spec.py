#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""【已实现，已被取代】B04 模式断言的**解析契约**参考实现（历史记录，勿照抄判据）。

═══════════════════════════════════════════════════════════════════════
落位变更（收口清单 E33，2026-10-01）：doc/ → test/
═══════════════════════════════════════════════════════════════════════
原来叫 `doc/b42-mode-assert-spec.py`。E33 说的是「落位错误 + 名字里的
`b42` 与本轮无关」两件事。实测两件事的答案不一样，所以分开处置：

1. **「b42 与本轮无关」是错的。** `b42` = 批次 B4.2，**就是 B04 的子批次**：
   `doc/b04-test-rebuild-plan.md:442` 列的排期里有 `B4.2 阶段A 无GC套件(26例)`。
   本文件逐条对应方案 §4.1（4 格矩阵真值表）/ §4.2（模式断言怎么落地），
   而 §4.2 原文「解析 stderr」是错的，本文件契约 1 把它改成了 stdout。
   ⇒ 「来源不明」不成立，它是有出处的 B04 交付物。

2. **「Python 躺在 doc/」成立，而且是全目录唯一的例外。** 实测
   `Get-ChildItem ekolang\doc -Recurse -Filter *.py` 命中数 = 1，就是本文件；
   仓库根 `doc/` 下 .py 数 = 0。`test/` 下已有 7 个 `verify_*.py`，
   `ci_check.py` 只接 `run_all_expected.py` 与 `diff_backends.py` 两个
   （实测 grep：无任何脚本遍历执行 `test/*.py`）⇒ 移进 `test/` 对门禁是惰性的。
   ⇒ 改名 `verify_mode_assert_spec.py`，与 test/ 已有的 `verify_mode_oracle.py`
   并排放，让「取代关系」看得见，而不是把一份过期规格藏在文档堆里。

═══════════════════════════════════════════════════════════════════════
⚠ 本文件**不是门禁**，也**不在任何门禁里**。它的自检（`__main__` → self_test，
7 个用例）实测通过，但它只证明 `split_stats` / `assert_backend` 这两个函数
自洽，**不证明任何 .eko 的行为**。
═══════════════════════════════════════════════════════════════════════

── 哪些结论仍然有效，哪些已被推翻（2026-10-01 实测）────────────────────

| 本文件的说法 | 现状 | 依据 |
|---|---|---|
| 契约 1：`--gc-stats` 打在 **stdout**，方案 §4.2 写 stderr 是错的 | **仍有效** | `Interpreter.hpp:956` / `:960` 都是 `std::cout`（本轮 grep 复核） |
| 契约 2：模式断言永远不要写进 `.expected` | **仍有效，且已是共识** | `run_all_expected.py:160-175` 的 `STATS_BLOCK_RE` 从尾部摘块 |
| 契约 3：分配量不够时判据退化成恒真 | **仍有效**，已被 E6 量化 | `verify_mode_oracle.py:88` `PRECONDITION_MIN_CHURN = 2570`（实测悬崖） |
| 契约 4：跑两次，一次取正文一次取 stats | **被取代**：两种做法都活着 | `run_all_expected.py` 每次运行都带 `--gc-stats` 再摘掉（一次进程两用）；`verify_mode_oracle.py` 才是真的跑两次 |
| `assert_backend()` 的 `expect_gc=True` 分支要求 `bytes_freed>0` | **⚠ 这是一条恒假判据** | 分配量小 ⇒ `collections=0` ⇒ 先被上一条判掉。它自己文件里的契约 3 就承认了这件事，但函数仍按它写 |
| `ORACLE_ARENA_ALIVE_MIN = 1000` | **死常量**：全仓无人 import | 实测 grep 无命中 |
| `SELF_CHECK` 7 条 | **只测函数自洽**，不测产品 | 这就是它当初的定位（"这不是门禁本身"） |

── 活的实现在哪（要改判据就改这两处，别改这里）──────────────────────
  * `test/run_all_expected.py:186`  `split_stats()`  —— 尾部锚定正则，
    额外区分「不可用」形态与「形状不匹配」，返回 None 而不是 0。
  * `test/run_all_expected.py:376`  `mode_verdict()` —— 用**两后端差分**下结论，
    拿不到差分时诚实输出 `inconclusive`（「无法证明」≠「证明通过」）。
    本文件的 `assert_backend()` 单看一遍 stats 就下结论，做不到这件事。
  * `test/verify_mode_oracle.py:113/119` `strip_stats()` / `parse_stats()`，
    缺键返回 None，配 `--self-test` 做变异验证。

用法（自检；文件名已随本次落位变更更正 —— 原文件头写的是下划线
`b42_mode_assert_spec.py`，与实际的连字符名不符，照抄会 FileNotFound）：
    python test\\verify_mode_assert_spec.py
"""

# ── 契约 1：--gc-stats 的输出走 **stdout**，不是 stderr ────────────────────
#
# 实测依据：interpreter/Interpreter.hpp:956 / :960-964 用的是 std::cout。
#   $ ekoc --no-cache --gc=none --gc-stats probe.eko 2>/dev/null
#     === GC Stats ===          ← 这行出现在 stdout
#   $ ... 1>/dev/null
#     (stderr 为空串)
#
# 方案 §4.2 原文写的是「解析 stderr」，**实测是错的**。按实测改。
# ⚠ 2026-10-01：这条已被 run_all_expected.py 独立复核并落地（见 :160-175）。
#
# 后果：--gc-stats 一开，stdout 尾部就多出 5 行，与 .expected 必然不匹配。
#       ⇒ 运行器必须先切掉 stats 块，再拿剩下的部分去比 .expected。
#       ⇒ 或者：带 --gc-stats 的那次运行**只用来取 stats，不比对 stdout**。

STATS_MARK = '=== GC Stats ==='

# 实测输出格式（Interpreter.hpp:961-964），两个空格缩进 + 冒号 + 空格 + 数字：
#   bytes_allocated: 12240120
#   bytes_freed: 0
#   objects_alive: 30004
#   collections: 0
# 注意「不可用」分支（Interpreter.hpp:956）会打另一种文本，必须区别对待：
#   === GC Stats: 不可用（VM 未暴露 GC） ===
# 那种情况下没有可解析的字段，判据应判为「探针失效」而不是「collections=0」。

FIELDS = ('bytes_allocated', 'bytes_freed', 'objects_alive', 'collections')


def split_stats(stdout):
    """把 stdout 切成 (正文, stats_dict)。

    stats_dict 在「没开 --gc-stats」或「不可用分支」时为 {}。
    找不到就是 {}，不抛异常 —— 调用方靠 stats 是否有键来区分，
    不用靠猜。
    """
    if STATS_MARK not in stdout:
        return stdout, {}
    body, tail = stdout.split(STATS_MARK, 1)
    st = {}
    for line in tail.splitlines():
        line = line.strip()
        if ':' not in line:
            continue
        k, _, v = line.partition(':')
        k, v = k.strip(), v.strip()
        if k in FIELDS:
            try:
                st[k] = int(v)
            except ValueError:
                pass
    return body, st


def assert_backend(st, expect_gc):
    """⚠ 历史判据，**不要照抄**。见文件头表格：它单看一遍 stats 就下结论，
    而 `expect_gc=True` 分支对分配量小的用例恒假（自己文件里的契约 3
    已承认这点）。活的判据是 run_all_expected.py:376 的 `mode_verdict()`
    —— 两后端差分 + 诚实的 `inconclusive`。

    按方案 §4.1 的真值表判定「这个用例真的跑在指定后端上」。

    expect_gc=True  -> 必须是 GC 后端
    expect_gc=False -> 必须是 arena 后端

    返回 (ok: bool, why: str)。ok=False 时 why 说明为什么不能采信这个结论。
    """
    if not st:
        return False, 'stats 未取到（漏了 --gc-stats，或走了「不可用」分支）—— 探针失效'
    if 'collections' not in st:
        return False, 'stats 里没有 collections —— 探针失效'

    col = st['collections']
    freed = st.get('bytes_freed', 0)
    alive = st.get('objects_alive', 0)

    if expect_gc:
        if col <= 0:
            return False, ('期望 GC 后端但 collections=%d —— 程序没触发回收，'
                           '说明分配量不够，探针对这一格无区分度' % col)
        # arena 的定义性特征：bytes_freed 恒为 0。真跑在 GC 上时它必然 >0，
        # 除非一次都没回收 —— 但那种情况上面已经被 collections<=0 拦下了。
        if freed <= 0:
            return False, 'collections>0 但 bytes_freed=%d —— 统计自相矛盾' % freed
        return True, 'collections=%d bytes_freed=%d objects_alive=%d' % (col, freed, alive)

    # arena 格：两条都要查。
    if col != 0:
        return False, ('期望 arena 后端但 collections=%d —— 命令行被覆盖了'
                       '（B 格：程序 import "gc" 赢过 --gc=none）' % col)
    if freed != 0:
        return False, ('arena 下 bytes_freed=%d ≠ 0 —— arena 偷偷回收了，'
                       '比不回收更糟' % freed)
    return True, 'collections=0 bytes_freed=0 objects_alive=%d' % alive


# ── 契约 2：模式断言**不能**写成 .expected ────────────────────────────────
#
# stdout 里没有「collections 应等于多少」这种可供比对的东西 ——
# 数字只在 stats 块里，而 stats 块只有加 --gc-stats 才会出现，
# 而 run_all_expected.py 默认不加。所以：
#
#   .expected 只钉**与分配量无关的程序正文**（nogc_mode_oracle 实测恒为 2 行，
#   两种后端逐字节相同）—— 这一半由 run_all_expected.py 负责，与本文件无关。
#   模式断言这一半（collections / objects_alive）由运行器解析后判定。
#
# 把两者混在一起会立刻坏掉：一旦 run_all_expected.py 哪天加上 --gc-stats，
# 6 个用例的 .expected 会同时失效。所以**永远不要**把 stats 写进 .expected。
#
# ⚠ 2026-10-01 更新：run_all_expected.py 确实加了 --gc-stats（默认双后端），
# 用的是「尾部锚定整块正则 + 摘掉再比」（:170-175）而不是「切掉之后再比」，
# 理由是程序自己打印过 `=== GC Stats ===` 时后者会静默截断真输出。

# ── 契约 3：分配量必须够大，否则探针退化成「恒真判据」 ────────────────────
#
# 实测（小程序，gc_churn 那种规模以下）：两种策略下 --gc-stats 逐字节相同，
#   collections: 0 / objects_alive: 4，两种模式都一样。
# 此时 assert_backend(st, expect_gc=True) 永远返回 False，
# 而 assert_backend(st, expect_gc=False) 永远返回 True —— 门禁那一格是死的。
#
# nogc_mode_oracle 实测（3 万次数组分配，固定基线 exe）：
#   --gc=mark-sweep  collections=11  bytes_freed=11525184  objects_alive=1756
#   --gc=none        collections=0   bytes_freed=0         objects_alive=30004
#
# 下界：churn 的 n 调到 30000 时 mark-sweep 稳定触发 11 次回收。
# 调小到几百就会掉到 collections=0，判据失效。**改这个数要重测。**
# ⚠ 2026-10-01：E6 已把这个下界实测到个位（2570），见 verify_mode_oracle.py:88。

ORACLE_MIN_COLLECTIONS = 1     # mark-sweep 至少要有这么多次回收
ORACLE_ARENA_ALIVE_MIN = 1000  # arena 下至少要攒这么多存活对象（死常量，无人 import）

# ── 契约 4：跑两次，一次取正文一次取 stats，别混 ───────────────────────────
#
# ⚠ 已被取代。推荐形状（对每个门禁格子）：
#   1. 不带 --gc-stats 跑一次 → stdout 比 .expected        （沿用现有比对逻辑）
#   2. 带 --gc-stats 跑一次    → 只解析 stats，判后端        （stdout 丢弃）
#
# 为什么不合并成一次：--gc-stats 会往 stdout 追加 5 行（契约 1），
# 合并就得在比对前切掉 stats 块，多一处易错点，且 stats 一旦缺失
# 会静默污染 stdout 比对。分两次跑，失败时归因也清楚。
#
# 代价：每个格子多一次进程启动（实测基线 exe 跑 nogc_mode_oracle 约 0.03s，可忽略）。
#
# ⚠ 2026-10-01：run_all_expected.py 选了**相反**的路（每次运行都带 --gc-stats，
# 从尾部摘块后再比，:334-337 + :170-175），理由是「省掉它就得为后端判据再跑一遍，
# 进程数直接翻倍」。两种做法各有取舍；**别再把这段当推荐**。

# ── 契约 5：固定 exe + 跑前跑后校验 sha256 ────────────────────────────────
#
# 这是方案 §3.3 实测踩过的三条硬约束之一。固定副本的 sha256：
#   1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79
# 不一致 ⇒ 本轮所有模式断言结论作废。
#
# ⚠ 2026-10-01：这条**已被门禁自己执行**了（run_all_expected.py:429 / :621-626，
# run_gc_matrix.py:446-451），不一致直接 exit 2，不用再靠人记得。


# ── 自检：不依赖仓库，直接跑一遍上面这些契约 ──────────────────────────────

SELF_CHECK = [
    # (stdout 片段, expect_gc, 期望 ok)
    ('=== GC Stats ===\n  bytes_allocated: 12240120\n  bytes_freed: 0\n'
     '  objects_alive: 30004\n  collections: 0\n', False, True),
    ('=== GC Stats ===\n  bytes_allocated: 714936\n  bytes_freed: 11525184\n'
     '  objects_alive: 1756\n  collections: 11\n', True, True),
    # B 格的关键信号：命令行被程序 import 覆盖
    ('=== GC Stats ===\n  bytes_allocated: 714936\n  bytes_freed: 11525184\n'
     '  objects_alive: 1756\n  collections: 11\n', False, False),
    # 分配量不足：期望 GC 但没触发回收 —— 必须判失败，不能放过
    ('=== GC Stats ===\n  bytes_allocated: 100\n  bytes_freed: 0\n'
     '  objects_alive: 4\n  collections: 0\n', True, False),
    # arena 却有 bytes_freed —— 比不回收更糟
    ('=== GC Stats ===\n  bytes_allocated: 100\n  bytes_freed: 50\n'
     '  objects_alive: 4\n  collections: 0\n', False, False),
    # 探针失效：没开 --gc-stats
    ('ORACLE_OK\n', True, False),
    # 探针失效：走了「不可用」分支
    ('=== GC Stats: 不可用（VM 未暴露 GC） ===\n', True, False),
]


def self_test():
    print('=== split_stats ===')
    body, st = split_stats('ORACLE_OK\n' + SELF_CHECK[0][0])
    assert body == 'ORACLE_OK\n', repr(body)
    assert st['collections'] == 0 and st['objects_alive'] == 30004, st
    print('  body=%r stats=%s' % (body, st))

    print('=== assert_backend（历史判据的自洽性，不等于判据正确）===')
    bad = 0
    for text, expect_gc, want_ok in SELF_CHECK:
        _, st = split_stats(text)
        ok, why = assert_backend(st, expect_gc)
        flag = 'ok ' if ok == want_ok else 'BAD'
        if ok != want_ok:
            bad += 1
        print('  [%s] expect_gc=%-5s -> ok=%-5s  %s' % (flag, expect_gc, ok, why))

    print('=== 无 stats 时的 split（必须原样返回）===')
    b, s = split_stats('plain output\n')
    assert b == 'plain output\n' and s == {}, (b, s)
    print('  ok')

    print('=== 复核：本文件已被取代，活的判据在那里 ===')
    for rel, why in (
            ('test/run_all_expected.py:376', 'mode_verdict() 两后端差分 + 诚实 inconclusive'),
            ('test/verify_mode_oracle.py:113', 'strip_stats()/parse_stats() 配 --self-test 变异验证'),
    ):
        print('  -> %s  (%s)' % (rel, why))

    if bad:
        print('SELF-TEST FAILED: %d' % bad)
        return 1
    print('SELF-TEST PASSED (%d cases)  —— 只证明本文件的两个函数自洽，'
          '不证明任何 .eko 的行为' % len(SELF_CHECK))
    return 0


if __name__ == '__main__':
    raise SystemExit(self_test())
