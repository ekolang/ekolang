# run_net_concurrent.ps1 — 并发网络用例的独立校验
#
# test_net_concurrent.eko 会同时跑 16 个协程（8 个 accept + 8 个 client），
# 输出 8 行 "9" 但顺序不确定，所以它不配 .expected、也不进 run_tests.ps1
# 的精确比对套件。这个脚本改用「退出码 + 行数」来判定：
#   - 退出码必须为 0（不能崩、不能卡在 drain 超时）
#   - 必须恰好打印 8 行
#   - 每一行都必须是 9（回显长度正确）
#
# 连续跑 3 轮：调度顺序每轮都不同，能顺带暴露时序相关的偶发问题。

$ErrorActionPreference = 'Stop'
$exe = Join-Path $PSScriptRoot '..\interpreter\ekoc.exe'
$src = Join-Path $PSScriptRoot 'test_net_concurrent.eko'

$fail = 0
for ($round = 1; $round -le 3; $round++) {
    $out = & $exe $src --no-cache 2>&1
    $code = $LASTEXITCODE
    $lines = @($out | Where-Object { "$_".Trim() -ne '' })
    $bad = @($lines | Where-Object { "$_".Trim() -ne '9' })

    if ($code -ne 0) {
        Write-Output "round $round : FAIL exit=$code"
        $fail++
        continue
    }
    if ($lines.Count -ne 8) {
        Write-Output "round $round : FAIL expected 8 lines, got $($lines.Count)"
        $fail++
        continue
    }
    if ($bad.Count -ne 0) {
        Write-Output "round $round : FAIL bad lines: $($bad -join ', ')"
        $fail++
        continue
    }
    Write-Output "round $round : PASS (8/8 connections echoed 9 bytes)"
}

if ($fail -gt 0) {
    Write-Output "=== $fail/3 rounds failed ==="
    exit 1
}
Write-Output "=== ALL PASS ==="
exit 0
