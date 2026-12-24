# bench_native.ps1 —— 纯 native 路线（--target=native）对比 C 的可复现基准。
#
# 与 bench.ps1 的区别：
#   · 每次都**重新编译** native 产物，确保用的是当前 NativeBackend 与编译参数
#     （bench.ps1 靠「exe 已存在就跳过」，改了后端会测到旧产物）。
#   · C 基线用 test/bench_c.c（覆盖 loop/arith/fib/str/str12 全部 5 项；
#     bench_cpp.cpp 只有前三项）。
#   · 每项跑 5 次取最小，输出相对 C 的倍率。
#
# 用法：powershell -File bench_native.ps1
# 可用 EKO_NATIVE_CXXFLAGS 覆盖 native 编译参数（默认 -O3 -march=native）。

$ErrorActionPreference = "Continue"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
Push-Location $root
try {
    $eko = "interpreter\ekoc.exe"
    if (-not (Test-Path $eko)) { Write-Error "缺少 $eko，先跑 build.bat"; exit 1 }

    $cExe = Join-Path $env:TEMP "eko_bench_c.exe"
    Write-Host "编译 C 基线..."
    gcc -O2 -o $cExe "test\bench_c.c"
    if (-not (Test-Path $cExe)) { Write-Error "C 基线编译失败"; exit 1 }

    # C++ 基线：与 native 同属 C++ 运行时（都受 libstdc++/异常运行时启动影响），
    # 只覆盖 loop/arith/fib 三项（bench_cpp.cpp 没有 str/str12）。
    $cppExe = Join-Path $env:TEMP "eko_bench_cpp.exe"
    Write-Host "编译 C++ 基线..."
    g++ -std=c++17 -O2 -o $cppExe "test\bench_cpp.cpp"
    if (-not (Test-Path $cppExe)) { Write-Error "C++ 基线编译失败"; exit 1 }

    $nd = Join-Path $env:TEMP "eko_bench_native"
    Remove-Item $nd -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force -Path $nd | Out-Null

    $specs = @(
        @{ n = "loop";  p = "test\manual\probe_speed_loop.eko" },
        @{ n = "arith"; p = "test\manual\probe_speed_arith.eko" },
        @{ n = "fib";   p = "test\manual\probe_speed_call.eko" },
        @{ n = "str";   p = "test\manual\probe_speed_str.eko" },
        @{ n = "str12"; p = "test\manual\probe_speed_str12.eko" }
    )

    $rows = @()
    foreach ($s in $specs) {
        Write-Host ("native 编译 " + $s.n + " ...")
        & $eko $s.p --target=native --artifacts $nd --no-cache 2>&1 | Out-Null
        $base = [System.IO.Path]::GetFileNameWithoutExtension($s.p)
        $exe = Get-ChildItem $nd -Filter ($base + ".native.exe") | Select-Object -First 1
        if (-not $exe) { Write-Error ($s.n + " 的 native 产物缺失"); exit 1 }
        $rows += [pscustomobject]@{ name = $s.n; carg = $s.n; nat = $exe.FullName }
    }

    $N = 5
    function Time-Min([string]$exe, [string[]]$arglist) {
        $best = [double]::MaxValue
        for ($i = 0; $i -lt $N; $i++) {
            $sw = [System.Diagnostics.Stopwatch]::StartNew()
            & $exe @arglist > $null 2>&1
            $sw.Stop()
            if ($sw.Elapsed.TotalSeconds -lt $best) { $best = $sw.Elapsed.TotalSeconds }
        }
        return $best
    }

    "{0,-7} {1,12} {2,12} {3,12} {4,9} {5,9}" -f "bench", "C(gcc-O2)", "C++(g++-O2)", "native", "nat/C", "nat/C++"
    "{0,-7} {1,12} {2,12} {3,12} {4,9} {5,9}" -f "-----", "---------", "----------", "------", "-----", "-------"
    foreach ($r in $rows) {
        $tc = Time-Min $cExe @($r.carg)
        $tn = Time-Min $r.nat @()
        # C++ 基线只有 loop/arith/fib 三项；str/str12 留空。
        $hasCpp = $r.name -in @("loop", "arith", "fib")
        $tcpp = if ($hasCpp) { Time-Min $cppExe @($r.carg) } else { [double]::NaN }
        $x = if ($tc -gt 0) { $tn / $tc } else { [double]::NaN }
        $xc = if ($hasCpp -and $tcpp -gt 0) { $tn / $tcpp } else { [double]::NaN }
        $cppText = if ($hasCpp) { "{0,12:N4}" -f $tcpp } else { "{0,12}" -f "-" }
        $xcText = if ($hasCpp) { "{0,8:N2}x" -f $xc } else { "{0,9}" -f "-" }
        "{0,-7} {1,12:N4} {2} {3,12:N4} {4,8:N2}x {5}" -f $r.name, $tc, $cppText, $tn, $x, $xcText
    }
}
finally {
    Pop-Location
}
