param([string]$Src, [int]$TimeoutSec = 10)
# 以超时方式运行一个 .eko，避免解析器/VM 死循环把整轮测试拖死
$exe = (Resolve-Path .\interpreter\ekoc.exe).Path
$srcPath = (Resolve-Path $Src).Path
$p = Start-Process -FilePath $exe -ArgumentList @($srcPath, '--no-cache') `
        -NoNewWindow -PassThru -RedirectStandardOutput "$env:TEMP\eko_run.out" `
        -RedirectStandardError "$env:TEMP\eko_run.err"
if ($p.WaitForExit($TimeoutSec * 1000)) {
    Get-Content "$env:TEMP\eko_run.out" -ErrorAction SilentlyContinue
    $errTxt = Get-Content "$env:TEMP\eko_run.err" -ErrorAction SilentlyContinue
    if ($errTxt) { $errTxt }
    Write-Output "[exit=$($p.ExitCode) in $([int]$p.ExitTime.TotalSeconds)s]"
} else {
    $p.Kill()
    Get-Content "$env:TEMP\eko_run.out" -ErrorAction SilentlyContinue
    Write-Output "[TIMEOUT after ${TimeoutSec}s]"
}
Remove-Item "$env:TEMP\eko_run.out","$env:TEMP\eko_run.err" -ErrorAction SilentlyContinue
