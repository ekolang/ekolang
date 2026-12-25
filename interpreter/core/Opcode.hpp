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

    OP_CONCAT = 0x80,
    OP_INDEX,

    OP_HAS = 0x90, // 7.4 容器区分：检测 map 是否含 key（与「值为 nil」区分）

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
    OP_INVOKE_VIRTUAL,      // 虚调用：dst=reg, receiver=寄存器, method_name=常量索引, argc=参数个数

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
