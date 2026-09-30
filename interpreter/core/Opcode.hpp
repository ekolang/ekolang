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

    // 算术指令分两组。语义（0.2 起）：
    //     int  op int  -> int   （/ 为向零截断的整除）
    //     任一为 float  -> float
    // `_INT` 组就是做这个分派的，是编译器对 + - * / 和一元负号、复合赋值、
    // x++/x-- 实际发射的指令。
    //
    // `_FLOAT` 组是无条件浮点版本，现在**编译器不再发射**，仅为兼容既有
    // 字节码缓存保留（缓存格式已升到 VERSION 3，旧缓存会被丢弃）。
    // 名字具有误导性：`_INT` 不代表「只做整型」，`_FLOAT` 也不代表「只做浮点」。
    // 真正的区别是前者分派、后者强制提升。改名要动字节码格式，暂不做。
    OP_ADD_INT = 0x20,
    OP_SUB_INT,
    OP_MUL_INT,
    OP_DIV_INT,
    OP_MOD_INT,
    OP_NEG_INT,

    OP_ADD_FLOAT,
    OP_SUB_FLOAT,
    OP_MUL_FLOAT,
    OP_DIV_FLOAT,
    OP_NEG_FLOAT,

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
    OP_SELECT,              // select { case <-ch: ... case ch <- v: ... }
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
    OP_RANGE_NEXT,          // 迭代器推进：dst=value_reg, src=iter_idx, jump_offset=结束跳转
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
