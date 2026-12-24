#ifndef EKO_BYTECODE_LINE_RUN_HPP
#define EKO_BYTECODE_LINE_RUN_HPP

#include <cstdint>

// 运行期行号表的一项：从 pc 起，源位置是 (line, column)。
// 只记录「位置发生变化」的点；表按 pc 升序。
struct LineRun {
    uint32_t pc;
    uint32_t line;
    uint32_t column;
};

#endif  // EKO_BYTECODE_LINE_RUN_HPP
