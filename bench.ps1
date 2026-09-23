# bench.ps1 — eko 速度矩阵对比
# 列: bench | cpp-O2(s) | eko(s) | eko -o(s) | native(s)
# - eko(s)      : 字节码 VM (ekoc xxx.eko --no-cache)
# - eko -o(s)   : 优化 VM (ekoc -o xxx.eko --no-cache)
# - native(s)   : 原生 AOT 后端 (先 --target=native --keep-cpp 编译生成 .native.exe，再单独计时分离 g++ 开销)
# - cpp-O2(s)   : 直接 g++ -O2 编译的 C++ 基准
$cpp    = "test\bench_cpp.exe"
$cppSrc = "test\bench_cpp.cpp"
$eko    = "interpreter\ekoc.exe"

# 映射: probe_speed_*.eko 后缀 -> C++ bench 参数
$map = @{
    "loop"  = "loop"
    "arith" = "arith"
    "call"  = "fib"   # probe_speed_call.eko 内为 fib(30)
}

# 缺 C++ 基准则编译
if (-not (Test-Path $cpp)) {
    Write-Host "编译 C++ 基准..."
    g++ -std=c++17 -O2 -o $cpp $cppSrc
    if (-not (Test-Path $cpp)) { Write-Error "C++ 基准编译失败"; exit 1 }
}

$header = "{0,-8} {1,11} {2,11} {3,11} {4,11} {5,9}" -f "bench", "cpp-O2(s)", "eko(s)", "eko -o(s)", "native(s)", "n/cpp"
Write-Host $header
Write-Host ("-" * $header.Length)

foreach ($k in $map.Keys) {
    $ekoFile = "test\probe_speed_$k.eko"
    $cppArg  = $map[$k]
    $nativeExe = "test\probe_speed_$k.native.exe"

    # 1) 原生 AOT：首次编译生成 .native.exe（含 g++ 开销，不计入计时）
    if (-not (Test-Path $nativeExe)) {
        & $eko $ekoFile --target=native --keep-cpp > $null 2>&1
    }
    if (-not (Test-Path $nativeExe)) {
        Write-Warning "native 产物缺失: $nativeExe"
    }

    # 2) 计时（全部丢弃 stdout/stderr，统一口径）
    $tc = Measure-Command { & $cpp $cppArg            > $null 2>&1 }
    $te = Measure-Command { & $eko $ekoFile --no-cache > $null 2>&1 }
    $to = Measure-Command { & $eko -o $ekoFile --no-cache > $null 2>&1 }
    $tn = Measure-Command { & $nativeExe              > $null 2>&1 }

    $cs = $tc.TotalSeconds
    $es = $te.TotalSeconds
    $os = $to.TotalSeconds
    $ns = $tn.TotalSeconds

    # 倍率：native 相对 C++ 基线的慢倍率 (native/cpp)
    $nativeX = if ($cs -gt 0) { $ns / $cs } else { [double]::PositiveInfinity }

    Write-Host ("{0,-8} {1,11:N3} {2,11:N3} {3,11:N3} {4,11:N3} {5,8:N1}x" -f $cppArg, $cs, $es, $os, $ns, $nativeX)
}
