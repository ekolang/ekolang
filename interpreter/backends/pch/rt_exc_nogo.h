// 预编译头变体：**有**异常 / 无线程（程序里有 try）。见 rt_noexc_nogo.h 的说明。
#pragma once
#define EKO_NO_THREADS 1
#include <string>
#include <vector>
#include <map>
#include <memory>

#include "eko_runtime.h"
