# eko.ps1 — 便捷运行器：自动编译（缺 exe 时）+ 执行 eko 代码
# 用法:
#   .\eko.ps1 test\foo.eko                     # 运行 .eko（默认 VM）
#   .\eko.ps1 test\foo.eko -x                  # 反汇编
#   .\eko.ps1 -Repl                            # 交互式 REPL
#   .\eko.ps1 test\foo.eko -NoCache            # 禁用字节码缓存（改过 ekoc 源码后重测用）
#   .\eko.ps1 test\foo.eko -Native             # 原生目标（等价 --target=native，默认运行）
#   .\eko.ps1 build-native test\foo.eko        # 一键原生编译并运行（等价 ekoc --target=native）
#   .\eko.ps1 build-native test\foo.eko -KeepCpp   # 保留中间 .gen.cpp
#   .\eko.ps1 build-native test\foo.eko -EmitOnly  # 只生成 .gen.cpp，不编译/运行

param(
    [Parameter(Mandatory=$false, Position=0)]
    [string]$Source = "",

    [Parameter(Mandatory=$false, Position=1)]
    [string]$File = "",

    [switch]$Repl,
    [switch]$NoCache,
    [switch]$Native,
    [switch]$KeepCpp,
    [switch]$Run,
    [switch]$EmitOnly
)

$ekoc   = "interpreter\ekoc.exe"
$dirty  = $false

# 缺 exe 则自动编译（先停掉占用锁的进程）
if (-not (Test-Path $ekoc)) {
    Write-Host "未找到 $ekoc，正在编译..."
    try { Stop-Process -Name ekoc -ErrorAction SilentlyContinue } catch {}
    gcc -std=c99 -Wall -Wextra -O2 -o semantic\semantic.exe semantic\semantic.c semantic\semantic_main.c
    # -lws2_32: 运行时模块用了 winsock2（WSAPoll/socket/bind/listen/accept/connect）
    $netLink = if ($IsWindows -or $env:OS -eq "Windows_NT") { "-lws2_32" } else { "" }
    g++ -std=c++17 -Wall -Wextra -O2 -Iinterpreter `
        -DEKO_VERSION_MAJOR=0 -DEKO_VERSION_MINOR=1 -DEKO_VERSION_PATCH=0 `
        -o interpreter\ekoc.exe interpreter\main.cpp interpreter\console\console.cpp `
        $netLink
    if (-not (Test-Path $ekoc)) { Write-Error "编译失败，请检查 g++ 是否安装"; exit 1 }
}

# ── build-native 子命令：一键原生编译并运行（语义等价于 `ekoc <file> --target=native`）──
if ($Source -eq "build-native") {
    if ([string]::IsNullOrEmpty($File)) {
        Write-Error "用法: .\eko.ps1 build-native <file> [-KeepCpp] [-Run] [-EmitOnly]"
        exit 1
    }
    $nativeSrc = $File
    $cliArgs   = @($nativeSrc, "--target", "native")
    if ($KeepCpp)  { $cliArgs += "--keep-cpp" }
    if ($EmitOnly) { $cliArgs += "--emit-cpp" }   # -Run 为默认行为，无需额外开关

    Write-Host "=== 原生编译: $nativeSrc ===" -ForegroundColor Cyan
    # 透传 ekoc 输出；g++ 报错（含 .gen.cpp 行号）/ 错误按红色高亮，warning 按黄色。
    & $ekoc @cliArgs 2>&1 | ForEach-Object {
        $line = $_
        if ($line -match '\.gen\.cpp:\d+:\d+:|\berror:') {
            Write-Host $line -ForegroundColor Red
        } elseif ($line -match '\bwarning:') {
            Write-Host $line -ForegroundColor Yellow
        } else {
            Write-Host $line
        }
    }
    exit $LASTEXITCODE
}

if ($Repl) {
    & $ekoc --repl
    exit
}

if ($Source -eq "") {
    & $ekoc --help
    exit 1
}

$args = @($Source)
if ($NoCache) { $args += "--no-cache" }
if ($Native)  { $args += "--target", "native" }

& $ekoc @args
