#ifndef OPCODE_HPP
#define OPCODE_HPP

#include <cstdint>

enum Opcode : uint8_t {
    OP_NOP = 0x00,

    OP_LOAD_CONST = 0x10,
    OP_LOAD_GLOBAL,
    OP_STORE_GLOBAL,
    OP_LOAD_LOCAL,
    OP_STORE_LOCAL,
    OP_MOVE,

    // 算术指令组。语义（0.2 起）：
    //     int  op int  -> int   （/ 为向零截断的整除）
    //     任一为 float  -> float
    // 编译器对 + - * / 和一元负号、复合赋值、x++/x-- 一律发射这一组，
    // int/float 的区分在 handler 里用 isFloat 分支就地提升。
    //
    // 历史注记：这里曾有无条件浮点版 `OP_ADD_FLOAT..OP_NEG_FLOAT`
    // （0x26-0x2A，强制提升、不做字符串重载），编译器从不发射，VM 侧
    // 是死代码，已于 2026-10 删除（05 号报告 #16）。删除依据：字节码
    // 格式已升到 VERSION 6（常量池下标扩为双字节，多条指令操作数宽度
    // 变了），旧缓存加载即被丢弃，不存在还能读到这些 opcode 的字节码；
    // 0x26-0x2A 由此成为空洞，与 0x06-0x0F 的既有空洞同等对待。
    OP_ADD_INT = 0x20,
    OP_SUB_INT,
    OP_MUL_INT,
    OP_DIV_INT,
    OP_MOD_INT,
    OP_NEG_INT,

    OP_EQ = 0x30,
    OP_NE,
    OP_LT,
    OP_LE,
    OP_GT,
    OP_GE,

    OP_AND,
    OP_OR,
    OP_NOT,

    OP_JUMP = 0x40,
    OP_JUMP_IF_TRUE,
    OP_JUMP_IF_FALSE,
    OP_LOOP,

    OP_CALL = 0x50,
    OP_RETURN,
    OP_PUSH,
    OP_POP,
    OP_CALL_VALUE,      // 5.4 方法调用：通过寄存器中的函数值调用

    OP_NEW_OBJECT = 0x60,
    OP_GET_FIELD,
    OP_SET_FIELD,
    OP_NEW_ARRAY,
    OP_GET_ELEM,
    OP_SET_ELEM,
    OP_LEN,

    OP_PRINT = 0x70,
    OP_INPUT,
    OP_HALT,
    // print 的非末位实参：打印一个值并补一个空格，但不换行。
    // print(a)        -> OP_PRINT a              => "a\n"
    // print(a, b, c)  -> OP_PRINT_ARG a / b / OP_PRINT c => "a b c\n"
    // 0x73 原本空着，追加在 HALT 之后不会改动任何既有 opcode 的数值，
    // 因此不影响已落盘的字节码（BytecodeFile）。
    OP_PRINT_ARG,

    OP_CONCAT = 0x80,
    OP_INDEX,

    OP_HAS = 0x90, // 7.4 容器区分：检测 map 是否含 key（与「值为 nil」区分）

    // delete(m, k)：摘掉 map 里的一个 key。
    //
    // 为什么不复用 OP_SET_FIELD 写 nil：那只是「把这个 key 的值改成 nil」，
    // entry 还挂在桶链上，len(m) 和 has(m, k) 都不变 —— 是假删除。
    // 真删除必须摘链，所以需要一条独立指令。
    OP_MAP_DELETE = 0x91,

    // ---- 方法（class 方法的运行期分派）----
    //
    // 语言里现在**有**方法了，但数据模型里没有「对象」：没有指针、没有
    // vtable、没有字段布局。所以一个实例就是一个普通 map，靠一个保留键
    // `__type` 记着自己的类名；方法表是「Type.method -> 函数下标」。
    //
    // OP_MAKE_TYPE dst typeNameIdx：造一个实例（等价于调用类构造器）。
    //   键 "__type" 存类名。`__` 开头的键**不参与** print / range / 遍历
    //   （见 Object.hpp），所以它不会污染输出。
    OP_MAKE_TYPE = 0x92,
    // OP_METHOD_CALL dst recvReg nameIdx argc：按接收者的运行期类型分派。
    //   栈上已 PUSH 了 recv + argc 个实参，函数把它们当 locals[0..argc]。
    OP_METHOD_CALL,

    // Go 风格特性
    OP_PANIC = 0xA0,        // panic(val)
    OP_RECOVER,             // recover() -> 恢复 panic 的值
    OP_DEFER_PUSH,          // 压入 defer 函数
    OP_DEFER_POP,           // 函数返回时执行 defer 栈
    OP_GO,                  // go func() 启动 goroutine
    OP_CHAN_MAKE,           // make(chan T, size) 创建 channel
    OP_CHAN_SEND,           // ch <- val 发送
    OP_CHAN_RECV,           // val := <-ch 接收
    OP_CHAN_CLOSE,          // close(ch)
    // 预留，未实现（原 OP_SELECT，2026-10-17 改名）：
    //   select { case <-ch: ... case ch <- v: ... }
    // 号位**不能删**——EscapeSummary.hpp 的 kExplicit[] 白名单硬编码了
    // 0xA0..0xB7 的字节值（含本号），Compiler.hpp 也有 `case 0x??` 直接写
    // 字节的表；删号会使之后的 opcode 全部前移、撞坏这些表。
    // Compiler 从不发射它（select 语句在编译期报「不支持」），分发表里已无
    // handler，跑到这里会落 op_bad_opcode 兜底并给出诊断。
    OP_RESERVED_SELECT,
    OP_MULTI_RETURN,        // 多返回值打包 (ret0, ret1, ...)
    OP_LOAD_MULTI_RETURN,   // 多返回值解包
    OP_STRUCT_NEW,          // struct{} 创建结构体实例
    OP_STRUCT_GET,          // obj.field 获取字段
    OP_STRUCT_SET,          // obj.field = val 设置字段
    OP_PTR_ADDR,            // &x 取地址
    OP_PTR_DEREF,           // *p 解引用
    OP_APPEND,              // append(slice, elem...) 追加元素
    OP_SLICE_MAKE,          // make([]T, len, cap) 创建 slice
    OP_SLICE_EXPR,          // slice[low:high] 切片
    OP_STRING_TO_INT,       // int(s) 字符串转整数
    OP_STRING_TO_FLOAT,     // float64(s) 字符串转浮点
    OP_INT_TO_STRING,       // string(int) 整数转字符串
    OP_FLOAT_TO_STRING,     // string(float) 浮点转字符串
    OP_INT_TO_FLOAT,        // float64(int)
    OP_FLOAT_TO_INT,        // int(float64)
    OP_RANGE_PREP,          // range(arr) 初始化迭代器：dst=iter_idx, src=collection
    OP_RANGE_NEXT,          // 迭代器推进（单变量形式）：dst=**键**reg, src=iter_idx, jump_offset=结束跳转
                            // 「键」= map 的键 / 序列的下标 / 字符串各码点起点的字节下标（与 Go 一致）
    OP_RANGE_NEXT_KV,       // 迭代器推进(key-value)：dst_key, dst_val, src=iter_idx, jump_offset
    OP_CLOSURE,             // 创建闭包：dst=reg, fn_idx=函数索引, uv_count=upvalue数量
    OP_LOAD_UPVALUE,        // 加载 upvalue：dst=reg, uv_idx=upvalue索引
    OP_STORE_UPVALUE,       // 存储 upvalue：uv_idx=upvalue索引, src=reg
    OP_CALL_CLOSURE,        // 调用闭包：dst=reg, closure_reg=寄存器, argc=参数个数

    // ── 运行时支撑（interpreter/runtime/）：可挂起的阻塞 I/O ──
    // 这些 opcode 可能在执行中把当前协程交给 Scheduler（挂起），
    // 因此实现里必须 `return` 退出解释循环，而不是 DISPATCH 回原地。
    OP_SOCK_LISTEN,       // dst, host_reg, port_reg   -> Socket
    OP_SOCK_DIAL,         // dst, host_reg, port_reg   -> Socket
    OP_SOCK_ACCEPT,       // dst, sock_reg             -> Socket（可挂起）
    OP_SOCK_READ,         // dst, sock_reg             -> String（可挂起）
    OP_SOCK_WRITE,        // dst, sock_reg, data_reg   -> int  （可挂起）
    OP_SOCK_CLOSE,        // sock_reg
    OP_SOCK_PORT,         // dst, sock_reg             -> int
    OP_TASK_SPAWN,        // dst, fn_idx, argc         -> Task
    OP_TASK_YIELD,        // 协作式让出
    OP_TASK_COUNT,        // dst <- 活跃协程数（调试用）
    OP_TASK_JOIN,         // dst, task_reg             -> 等待协程结束（可挂起）

    // ── libm 数学函数 ──
    // 用**两个**通用操作码覆盖全部 19 个数学内建，而不是一个一个加。
    // 函数名放进常量池当字符串常量，操作码本身不认识任何具体函数。
    // 之所以不合成一个带 arity 字段的 OP_NATIVE：VMOptimized 的取指是
    // `goto *dispatch_table[op]`，操作数个数必须**无条件**按固定宽度读，
    // 变长操作数等于让每个 handler 都要自己判断后面还剩几个字节 ——
    // 那正是 Compiler.hpp:888 那条注释记录的、曾把解释循环送进垃圾地址的
    // 那类 bug。1 参和 2 参各一条，操作数个数恒定。
    OP_NATIVE1,          // dst, arg0_reg, name_const_idx -> float
    OP_NATIVE2,          // dst, arg0_reg, arg1_reg, name_const_idx -> float

    // ── 超级指令（**预留编号，未实现**，05 号报告 #19）──
    //
    // 目标：消掉热点模式「LOAD_CONST + ADD/SUB」的两次取指分派，对标
    // Lua 5.4 的 ADDI（寄存器+立即数融合）与 JVM 的 iadd。这里只定编号
    // 和编码格式；编译器发射与 VM handler 留给后续实现。落地之前：
    // 编译器不发射它们，VMOptimized 分发表也不注册（执行到即落
    // op_bad_opcode 兜底，报「不是已注册 opcode」）。
    //
    // OP_LOADI dst imm8                      长度 3（op + a + b）
    //   a = dst 寄存器；b = 有符号立即数（-128..127，符号扩展到 int64）。
    //   语义：registers[dst] = imm8。小整数常量不再查常量池。
    //
    // OP_ADDK dst src kidx16                 长度 5（op + a + b + 双字节）
    //   a = dst；b = src；其后双字节 = 常量池下标（宽度与 VERSION 6 的
    //   常量下标一致，编码形状同 OP_NATIVE1 的 nameIdx）。要求池中该
    //   下标是数值常量，否则运行期报错。
    //   语义：registers[dst] = registers[src] + 池[kidx16]，int/float
    //   提升规则与 OP_ADD_INT 相同。
    OP_LOADI = 0xCE,     // 预留，未实现
    OP_ADDK,             // 预留，未实现

    // cap(x)：返回容器的**已分配容量**。
    //
    // 以前编译器把 cap 直接编成 OP_LEN（cap 是 len 的别名），于是扩容后的
    // 预留容量永远观察不到。而底层 ArrayObject 早就有独立的 capacity 字段
    // （Object.hpp：capacity = 已分配槽位数，>= length，下标写进余量时原地
    // 扩展 length、对象身份不变），缺的只是一条把它读出来的指令。
    //
    // 语义（与 native 侧 eko_cap 逐条对齐，eko_runtime.h）：
    //   ArrayObject -> capacity（槽位数。构造时 = slotsFor(初始长度) = n*2+4）
    //   StringObject -> length（字符串没有独立的容量概念，维持 len 的行为）
    //   其他（map / chan / 非容器 / nil）-> 0（与 len 的降级一致，不报错）
    //   注：chan 不在这条指令的范围里 —— len(ch) 目前也返回 0（见
    //   doc/audit-channel.md），cap 单独先解冻会跟 len 出现两套口径。
    //
    // 操作数与 OP_LEN 完全同构：dst, objReg —— 两个字节的固定宽度。
    // 编号选 0xD0（接在 LOADI/ADDK 之后），不改动任何既有 opcode 的数值，
    // 因此不影响已落盘的字节码。
    OP_CAP = 0xD0,

    // ── 协程局部存储与取消（06 号报告 L9 / L10）──
    //
    // 追加在 OP_CAP 之后、不改动既有 opcode 数值（同 OP_CAP 那段的理由：
    // 已落盘字节码的编码要一字不动）。全部操作数都是**寄存器**，
    // 不引用常量池，也不会成为 Interpreter.hpp 模块合并 walker 的负担。
    //
    //   OP_TASK_CTX_SET   keyReg, valReg     当前协程 context[key] = value
    //   OP_TASK_CTX_GET   dst, keyReg        dst = context[key]，缺键给 nil
    //   OP_TASK_CANCEL    taskReg            置位目标协程的取消标志
    //   OP_TASK_CANCELLED dst                dst = 当前协程的取消标志
    //
    // 「协作式」：取消只在目标 poll `is_cancelled()` 时生效；阻塞挂起的
    // 协程不会因为 cancel 而提前醒（理由见 Task.hpp cancel_requested 注释）。
    OP_TASK_CTX_SET = 0xD1,
    OP_TASK_CTX_GET,
    OP_TASK_CANCEL,
    OP_TASK_CANCELLED,

    // ── 标准库内建：正则 / JSON（06 号报告 L14 / L15）──
    //
    // 和 OP_NATIVE1 / OP_NATIVE2 同族、同一编码形状，只是固定 3 个实参：
    //   OP_NATIVE3 dst arg0_reg arg1_reg arg2_reg name_const_idx(2)  共 6 字节
    // 不让 OP_NATIVE2 变长的理由就是上面那段：取指必须按固定宽度无条件读完，
    // 变长操作数会让解释循环在错位后跳进垃圾地址。目前唯一的 3 参内建是
    // regex_replace(s, pat, rep)；将来再有 3 参内建直接复用这条指令。
    //
    // 编号取 0xE0（新开一个分组块）而不是紧挨着的 0xD5：0xD1..0xD9 留给
    // 后续 opcode，避免并行改动撞号；0xE0 之前的空洞按 0x06-0x0F 的既有
    // 空洞同等对待（分发表里是兜底标签，字节码里不会出现）。
    OP_NATIVE3 = 0xE0,

    // ── 0 参标准库内建（H 系列 M10：now）──
    //
    // 与上面 OP_NATIVE1/2/3 同族、同一编码形状，只是**没有实参**：
    //   OP_NATIVE0 dst name_const_idx(2)  共 4 字节
    // 函数名照旧进常量池：名字是唯一实参，stdlibCall 靠它分发，将来再加
    // 0 参内建（today() / uptime() 之类）直接复用这条指令，不再开新 opcode。
    // 现在唯一的 0 参内建是 now()（Unix 秒）。编译侧由
    // ekoIsZeroArgStdlib（core/Builtins.hpp）识别并发射本指令 —— ekoStdlibArity
    // 的「0 = 不是 stdlib」约定不被破坏，三类（1/2/3 参、0 参、非 stdlib）
    // 判据互斥，见 Builtins.hpp 那段说明。
    //
    // 编号接在 OP_NATIVE3 之后取 0xE1：不改动任何既有 opcode 的数值，
    // 因此不影响已落盘的字节码（BytecodeFile）。OP_COUNT 哨兵随之上移一格，
    // 属于它的正常变化（哨兵必须保持在最后）。
    OP_NATIVE0 = 0xE1,

    // ── 超级指令（性能）：全局变量就地自增 ──
    // x = x + <int literal> 融合成一条，省去 LOAD_GLOBAL / LOAD_CONST /
    // ADD_INT / STORE_GLOBAL 四次分发。
    //   OP_INC_GLOBAL name_const_idx(2) delta_const_idx(2)  共 5 字节
    OP_INC_GLOBAL = 0xE2,

    // ── 超级指令（性能）：全局量 vs 常量比较 + 条件跳转 ──
    // `while (i < N)` / `for (; i < N; ...)` 的条件原本是四条：
    //   LOAD_GLOBAL a,i；LOAD_CONST b,N；LT d,a,b；JUMP_IF_FALSE d,off
    // 融合成一条（省去三次分发，也不占寄存器）：
    //   OP_LT_GLOBAL_CONST_JF nameIdx(2) constIdx(2) off(2)  共 7 字节
    // 语义与 op_lt + op_jump_if_false 串联逐条一致：两侧都走 toFloat。
    OP_LT_GLOBAL_CONST_JF = 0xE3,

    // ── try/catch 的运行时支撑 ──
    //   OP_TRY_BEGIN catchOff(2) errSlot(1)   共 4 字节（catchOff 为绝对偏移）
    //   OP_TRY_END                            1 字节
    OP_TRY_BEGIN = 0xE4,
    OP_TRY_END   = 0xE5,

    // select 的非阻塞接收：dst = 值，ok = 是否就绪（bool）。
    //   OP_CHAN_TRY_RECV dst(1) chReg(1) okReg(1)  共 4 字节
    OP_CHAN_TRY_RECV = 0xE6,

    // 阻塞接收 + ok：`v, ok := <-ch`（closed 且取空时 ok=false、值 nil）
    //   OP_CHAN_RECV_OK chReg(1) valReg(1) okReg(1)  共 4 字节
    OP_CHAN_RECV_OK = 0xE7,

    // select 的非阻塞发送：ok = 是否发出去（无缓冲时要求有接收者在等）
    //   OP_CHAN_TRY_SEND chReg(1) valReg(1) okReg(1)  共 4 字节
    OP_CHAN_TRY_SEND = 0xE8,

    // select 多路等待：把这一组 channel 记为当前任务的等待集合，然后 park。
    //   OP_SELECT_WAIT count(1) chReg[count] epochReg(1)   （epoch 见 OP_SELECT_EPOCH）
    OP_SELECT_WAIT = 0xE9,

    // select 内 `case v, ok := <-ch`：ready = 是否就绪（含 closed），ok = 是否真的收到值
    //   OP_CHAN_TRY_RECV_OK chReg(1) valReg(1) okReg(1) readyReg(1)  共 5 字节
    OP_CHAN_TRY_RECV_OK = 0xEA,

    // 读 channel 全局 epoch 到 dst（主程序 select 的阻塞等待用）
    //   OP_SELECT_EPOCH dst(1)
    OP_SELECT_EPOCH = 0xEB,

    // 哨兵：VMOptimized 的 computed-goto 分发表大小（必须保持在最后）
    OP_COUNT,
};

struct Instruction {
    Opcode op;
    uint8_t a;
    uint8_t b;
    uint8_t c;

    Instruction() : op(OP_NOP), a(0), b(0), c(0) {}
    Instruction(Opcode o) : op(o), a(0), b(0), c(0) {}
    Instruction(Opcode o, uint8_t ra) : op(o), a(ra), b(0), c(0) {}
    Instruction(Opcode o, uint8_t ra, uint8_t rb) : op(o), a(ra), b(rb), c(0) {}
    Instruction(Opcode o, uint8_t ra, uint8_t rb, uint8_t rc)
        : op(o), a(ra), b(rb), c(rc) {}
};

#endif
