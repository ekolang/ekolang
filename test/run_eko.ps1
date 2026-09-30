# run_eko.ps1 —— 带超时的 .eko 运行器（防死循环挂死）
#
# 用途：本语言存在会让 VM 死循环的缺陷（见 docs/tech/13 及后续），
# 直接 cmd /c 跑会挂住整个 shell。这里统一用 Start-Process + WaitForExit(ms)，
# 超时就杀掉并报告 HANG。
#
# 用法: powershell -File test\run_eko.ps1 -Src test\foo.eko [-Native] [-TimeoutMs 15000]

param(
    [Parameter(Mandatory=$true)][string]$Src,
    [switch]$Native,
    [int]$TimeoutMs = 15000
)

$root = Split-Path -Parent $PSScriptRoot
$exe  = Join-Path $root 'interpreter\ekoc.exe'
$base = [System.IO.Path]::GetFileNameWithoutExtension($Src)
$outF = Join-Path $root "test\_r_$base.out"
$errF = Join-Path $root "test\_r_$base.err"

$args = @()
if ($Native) { $args += '--target=native' }
$args += @('--no-cache', $Src)

$p = Start-Process -FilePath $exe -ArgumentList $args -NoNewWindow -PassThru `
                   -RedirectStandardOutput $outF -RedirectStandardError $errF
if ($p.WaitForExit($TimeoutMs)) {
    $code = $p.ExitCode
    $text = (Get-Content $outF -Encoding UTF8 -ErrorAction SilentlyContinue) -join ' | '
    if (-not $text) { $text = (Get-Content $errF -Encoding UTF8 -ErrorAction SilentlyContinue) -join ' | ' }
    if ($text.Length -gt 300) { $text = $text.Substring(0,300) }
    Write-Output "exit=$code  $text"
} else {
    try { $p.Kill() } catch {}
    Start-Sleep -Milliseconds 300
    $text = (Get-Content $outF -Encoding UTF8 -ErrorAction SilentlyContinue) -join ' | '
    if ($text.Length -gt 300) { $text = $text.Substring(0,300) }
    Write-Output "HANG  ${TimeoutMs}ms  $text"
}
Remove-Item $outF,$errF -Force -ErrorAction SilentlyContinue
