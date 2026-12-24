$ErrorActionPreference = "Continue";

# semantic\ no longer exists in this repo (verified 2026-10-01). This call was
# unconditional, so cc1.exe printed "No such file or directory" every time, and
# the exit 1 below aborted the whole build BEFORE ekoc was ever attempted --
# i.e. this script could not build anything at all. Guarded instead.
if (Test-Path "semantic\semantic.c") {
    Write-Host "=== semantic (C) ==="
    gcc -std=c99 -Wall -Wextra -O2 -o semantic\semantic.exe semantic\semantic.c semantic\semantic_main.c
    if ($LASTEXITCODE -ne 0) { Write-Error "semantic failed (exit=$LASTEXITCODE)"; exit 1 }
} else {
    Write-Host "=== skip semantic: semantic\ not present, see docs\tech\03-semantic-type.md ==="
}

Write-Host "=== 编译 ekoc (C++ 单一可执行文件) ==="
# -lws2_32: interpreter/runtime/ 里的 NetPoller / Syscall / Hook 用了 winsock2
# (WSAPoll、socket、bind、listen、accept、connect)。Linux 上不需要，MinGW 下必须显式链。
$netLink = if ($IsWindows -or $env:OS -eq "Windows_NT") { "-lws2_32" } else { "" }
# -static: 单文件发布用（否则依赖 libgcc_s_seh-1 / libstdc++-6 / libwinpthread-1）。
# 工具链不支持时设 $env:EKO_NO_STATIC=1。
$static = if ($env:EKO_NO_STATIC) { "" } else { "-static" }
g++ -std=c++17 -Wall -Wextra -O2 -Iinterpreter $static `
    -DEKO_VERSION_MAJOR=0 -DEKO_VERSION_MINOR=1 -DEKO_VERSION_PATCH=0 `
    -o interpreter\ekoc.exe `
    interpreter\main.cpp `
    interpreter\console\console.cpp `
    $netLink
if ($LASTEXITCODE -ne 0) { Write-Error "编译失败: ekoc (exit=$LASTEXITCODE)"; exit 1 }

Write-Host "=== 编译 test_runner (C++ 测试运行器, 10.1) ==="
g++ -std=c++17 -Wall -Wextra -O2 -Iinterpreter `
    -o test\test_runner.exe `
    test\test_runner.cpp
if ($LASTEXITCODE -ne 0) { Write-Error "编译失败: test_runner (exit=$LASTEXITCODE)"; exit 1 }

Write-Host "=== 完成 (产物: interpreter\ekoc.exe, test\test_runner.exe) ==="
Write-Host "  验证新鲜度: python tools\check_build_freshness.py"
Write-Host "  跑测试:     python tools\verify_with_freshness.py"
Write-Host "  (先 verify 一下再单独跑 run_all_expected.py 也可以，但中间别人改源码就白跑了)"
