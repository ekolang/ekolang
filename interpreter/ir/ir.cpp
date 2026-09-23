// IR 模块编译单元。
// 本文件仅用于把 interpreter/ir/ir.hpp（目前为 header-only 的接口声明与少量
// 联函数）纳入构建/编译图，使 IDE 的 clangd 能为该头文件解析正确的标准库与
// 项目 include 路径，消除孤儿头文件导致的 '<string>'/'std' 等连锁 lint 误报。
// 后续 Phase 4 可在此处落地 IRBuilder 等具体实现。
#include "ir/ir.hpp"
