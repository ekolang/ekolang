# bench.ps1 — eko 速度矩阵对比
# 列: bench | cpp-O2(s) | eko(s) | eko -o(s) | native(s)
# - eko(s)      : 字节码 VM (ekoc xxx.eko --no-cache)
# - eko -o(s)   : 优化 VM (ekoc -o xxx.eko --no-cache)
# - native(s)   : 原生 AOT 后端 (先 --target=native --keep-cpp --artifacts $nativeDir
#                 编译生成 .native.exe，再单独计时以分离 g++ 开销)
# - cpp-O2(s)   : 直接 g++ -O2 编译的 C++ 基准
$cpp    = "test\bench_cpp.exe"
$cppSrc = "test\bench_cpp.cpp"
$eko    = "interpreter\ekoc.exe"
# 原生产物的固定落点。用固定目录而不是默认的临时目录（<temp>/eko-native-<pid>/），
# 因为下面靠「exe 是否已存在」来跳过重复编译，而临时目录每次都不同。
# 这个目录不会被 ekoc 自动清理（--artifacts 指定时目录归调用方），要清就手动删。
$nativeDir = "test\_native_bench"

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
    $ekoFile = "test\manual\probe_speed_$k.eko"
    $cppArg  = $map[$k]
    # 产物不再落在 test/ 旁边，而是 <系统临时目录>/eko-native-<pid>/（见 main.cpp
    # 的 --artifacts）。默认的临时目录带 pid、每次都不同，所以「exe 已存在就跳过
    # 编译」这个缓存必须换成一个**固定**目录才能成立。
    $nativeExe = "$nativeDir\probe_speed_$k.native.exe"

    # 1) 原生 AOT：首次编译生成 .native.exe（含 g++ 开销，不计入计时）
    if (-not (Test-Path $nativeExe)) {
        & $eko $ekoFile --target=native --keep-cpp --artifacts $nativeDir > $null 2>&1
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
