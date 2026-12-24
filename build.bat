@echo off
rem ==========================================================================
rem  build.bat -- build the ekoc compiler binary
rem
rem  Usage:
rem      build.bat                            -> interpreter\ekoc.exe
rem      build.bat build\agent-x\ekoc.exe
rem      set EKO_OUT=build\agent-x\ekoc.exe   &  build.bat
rem
rem  ---- NO `else` IN THIS FILE, ON PURPOSE
rem  cmd.exe's IF/ELSE with nested multi-line blocks is a trap. Measured
rem  2026-10-01 with a nested `if errorlevel 1` inside `if exist (...)`:
rem  BOTH branches ran -- gcc was invoked against a file that does not
rem  exist AND the "skip" message printed, and the build ended exit 1
rem  having successfully produced a working binary. Two-way branching here
rem  is done with goto labels instead. Do not "simplify" it back to else.
rem
rem  ---- THE OUTPUT PATH IS A CONTENTION POINT
rem  interpreter\ekoc.exe is a SINGLE SHARED FILE that test\run_all_expected.py
rem  execs. Windows refuses to replace a running .exe, so when two people (or
rem  two agents) build at the same time the loser gets
rem  "cannot open output file ...: Permission denied" -- which reads like a
rem  compiler bug and is not one. Measured 2026-10-01 with two ekoc.exe and
rem  two cc1plus running. If others are working in here, build privately:
rem      set EKO_OUT=build\agent-x\ekoc.exe  &  build.bat
rem      set EKO_BIN=build\agent-x\ekoc.exe  &  python test\run_all_expected.py
rem  Both env vars are honoured by the test runner (run_all_expected.py:38).
rem
rem  ---- WHY THIS FILE IS ASCII-ONLY (do not "improve" it by adding Chinese)
rem  cmd.exe reads a .bat byte by byte using the CONSOLE CODEPAGE, not UTF-8.
rem  On this machine that is 936 (GBK). A UTF-8 Chinese comment is 3 bytes per
rem  char, and GBK decoding splits those 3 bytes at arbitrary points; the
rem  leftover tail byte frequently lands on 0x26 (&), 0x7C (|), 0x3E (>),
rem  0x0D, 0x0A or 0x21 (!) -- i.e. command separators. So the "comment"
rem  executes as garbage commands. Measured 2026-10-01: the ASCII build
rem  lines were swallowed as text and the build did nothing at all. The
rem  Chinese explanation of this file is doc\build-freshness-report.md.
rem
rem  ---- output name
rem  Must be interpreter\ekoc.exe, because that is what test\run_all_expected.py
rem  looks for. This file used to emit interp.exe, which is why nobody
rem  maintained it: it built something no test wanted, so everyone compiled
rem  privately under build\ instead.
rem
rem  ---- -lws2_32
rem  Required on Windows: interpreter\runtime\ (NetPoller / Syscall / Hook) uses
rem  winsock2 -- WSAPoll, socket, bind, listen, accept, connect. Without the
rem  link fails with a wall of __imp_WSAStartup / __imp_accept / __imp_htons
rem  undefined reference (measured 2026-10-01). Linux needs no flag, hence
rem  the per-platform choice.
rem
rem  ---- -Wall
rem  Kept on purpose, matching build.ps1. It emits ~33k lines of computed-goto
rem  / shadow warnings from interpreter\vm\VMOptimized.hpp. That volume is
rem  pre-existing and not this script's job to hide -- dropping -Wall would
rem  silently delete diagnostics nobody is reading yet. To find a real error:
rem      build.bat > build.log 2>&1
rem      findstr /C:"error:" build.log
rem
rem  ---- line endings
rem  CRLF only. cmd.exe is unreliable with goto/labels in LF-only .bat files.
rem
rem  ---- after building
rem  python tools\check_build_freshness.py   -- is the binary newer than src?
rem  python test\run_all_expected.py         -- only meaningful if it is.
rem ==========================================================================
setlocal enabledelayedexpansion

pushd "%~dp0"
set "RC=0"

set "OUT=%~1"
if not defined OUT set "OUT=%EKO_OUT%"
if not defined OUT set "OUT=interpreter\ekoc.exe"

set "OUTDIR="
for %%D in ("!OUT!") do set "OUTDIR=%%~dpD"
if not defined OUTDIR set "OUTDIR=."
if not exist "!OUTDIR!" mkdir "!OUTDIR!" 2>nul
if not exist "!OUTDIR!" (
    echo [FAIL] cannot create output directory "!OUTDIR!"
    popd
    exit /b 1
)

rem --- semantic: the semantic\ directory no longer exists (verified 2026-10-01)
rem This used to call gcc unconditionally, so cc1.exe printed "No such file or
rem directory" on every build. build.ps1 is worse: it exit 1's here, aborting
rem the whole build BEFORE ekoc is ever attempted.
if not exist "semantic\semantic.c" goto :skip_semantic
echo === compile semantic (C) ===
gcc -std=c99 -Wall -Wextra -O2 -o semantic\semantic.exe semantic\semantic.c semantic\semantic_main.c
if errorlevel 1 goto :semantic_failed
goto :semantic_done
:skip_semantic
echo === skip semantic: semantic\ not present, see docs\tech\03-semantic-type.md ===
goto :semantic_done
:semantic_failed
echo [FAIL] semantic: gcc failed
set "RC=1"
:semantic_done

rem --- ekoc: one translation unit, Interpreter.hpp is header-only ----------
echo === compile ekoc (C++ single exe^) -^> "!OUT!"
set "NETLINK="
if exist "%SystemRoot%\System32\ws2_32.dll" set "NETLINK=-lws2_32"

rem --- -static: single-file release binary ---------------------------------
rem  Without it ekoc.exe depends on libgcc_s_seh-1.dll / libstdc++-6.dll /
rem  libwinpthread-1.dll (measured with objdump). Copying just ekoc.exe to a
rem  clean Windows machine then fails at startup with a missing-DLL dialog.
rem  -static links the MinGW runtime in; the exe grows ~2.0MB -> ~5.3MB but only
rem  depends on Windows system DLLs (KERNEL32 / api-ms-win-crt-* / WS2_32).
rem  If your toolchain cannot link statically, set EKO_NO_STATIC=1.
set "STATIC=-static"
if defined EKO_NO_STATIC set "STATIC="

g++ -std=c++17 -Wall -Wextra -O2 -Iinterpreter !STATIC! ^
    -DEKO_VERSION_MAJOR=0 -DEKO_VERSION_MINOR=1 -DEKO_VERSION_PATCH=0 ^
    -o "!OUT!" ^
    interpreter\main.cpp ^
    interpreter\console\console.cpp ^
    !NETLINK!
if errorlevel 1 goto :ekoc_failed
echo [ok] "!OUT!"
goto :ekoc_done

:ekoc_failed
echo [FAIL] ekoc: g++ failed.
rem Separate "the shared binary is running" from a real compile error.
rem `type nul >> f` is the classic batch lock probe: it opens the file for
rem writing without writing, and fails with "Access is denied" iff the file
rem is held by another process.
type nul >> "!OUT!" 2>nul
if not errorlevel 1 goto :ekoc_real_error
echo.
echo [LOCKED] "!OUT!" is in use by another process.
echo         Windows cannot replace a running .exe, so this is NOT a compiler
echo         problem. Close whatever is running it, or build a private copy:
echo             set EKO_OUT=build\agent-mywork\ekoc.exe
echo             build.bat
echo             set EKO_BIN=build\agent-mywork\ekoc.exe
echo             python test\run_all_expected.py
set "RC=1"
goto :ekoc_done

:ekoc_real_error
echo         the output file is writable, so this IS a real compile error.
echo         __imp_WSAStartup / __imp_accept undefined reference means the
echo         winsock link flag was lost.
set "RC=1"
:ekoc_done

if not "!RC!"=="0" goto :done

rem --- precompiled runtime headers (pure speedup, never fatal) -------------
rem  Native backend compiles a fresh g++ TU per program; eko_runtime.h costs
rem  ~2.66s of that. The four pch\*.h variants exist so the PCH actually hits
rem  (macros must match at the include point). Failure here only means native
rem  compiles fall back to parsing the header -- still correct, just slower.
if not exist "tools\build_native_pch.py" goto :skip_pch
echo === precompile native runtime headers ===
python tools\build_native_pch.py
goto :skip_pch
:skip_pch

rem --- test_runner (10.1 unit tests) ----------------------------------------
if not exist "test\test_runner.cpp" goto :skip_runner
echo === compile test_runner ===
g++ -std=c++17 -Wall -Wextra -O2 -Iinterpreter -o test\test_runner.exe test\test_runner.cpp
if errorlevel 1 (
    echo [FAIL] test_runner: g++ failed.
    set "RC=1"
    goto :done
)
goto :skip_runner
:skip_runner

:done
echo.
if "!RC!"=="0" goto :all_ok
echo === build FAILED, exit !RC! ===
popd
exit /b !RC!

:all_ok
echo === build ok: "!OUT!" ===
echo     verify: python tools\check_build_freshness.py
echo     then:   python test\run_all_expected.py
popd
exit /b 0
