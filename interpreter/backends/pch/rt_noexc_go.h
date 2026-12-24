// 预编译头变体：无异常 / **有**线程（程序里有 go）。见 rt_noexc_nogo.h 的说明。
#pragma once
#define EKO_NO_EXCEPTIONS 1
#include <string>
#include <vector>
#include <map>
#include <memory>

#include "eko_runtime.h"
