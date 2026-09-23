@echo off
echo === 编译 semantic (C) ===
gcc -std=c99 -Wall -Wextra -O2 -o semantic\semantic.exe semantic\semantic.c semantic\semantic_main.c

echo === 编译 interpreter (C++) ===
rem Interpreter.hpp 为 header-only，无需 interpreter.cpp；仅编译 main + console
g++ -std=c++17 -Wall -Wextra -O2 -Iinterpreter -o interpreter\interp.exe interpreter\main.cpp interpreter\console\console.cpp

echo === 完成 ===
