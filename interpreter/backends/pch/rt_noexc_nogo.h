// 预编译头变体：无异常 / 无线程（最常见的组合：程序里没有 try 也没有 go）。
//
// 为什么不按老办法在生成代码里 `#define EKO_NO_EXCEPTIONS 1` 再
// `#include "eko_runtime.h"`：g++ 的预编译头**只在宏状态与生成时完全一致**时
// 才生效，否则静默退回「解析整个 2900 行头文件」（实测 2.66s vs 0.86s，差 3×）。
// 宏写进变体头本身，源码里就只剩一个 #include，PCH 才真正命中。
//
// 这个文件由 tools/build_native_pch.py 预编译成 rt_noexc_nogo.h.gch；
// 没有 .gch 时行为完全不受影响（只是慢）。
#pragma once
#define EKO_NO_EXCEPTIONS 1
#define EKO_NO_THREADS 1
#include <string>
#include <vector>
#include <map>
#include <memory>

#include "eko_runtime.h"
