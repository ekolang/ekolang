# Swap a freshly built ekoc.exe into place.
#
#   g++ ... -o interpreter\ekoc_new.exe ...
#   powershell -NoProfile -ExecutionPolicy Bypass -File test/swap_ekoc.ps1
#
# Why this exists instead of a plain Copy-Item:
#
#   * `Move-Item` **silently fails** when the target is locked on Windows, so
#     you end up running the old binary and believing you tested the new one.
#     That is the worst possible failure mode for a test run, so the swap
#     verifies the hash afterwards instead of trusting the copy.
#
#   * ekoc.exe is very often locked -- by a leftover test process, or by
#     another agent session working in the same tree. `Get-Process ekoc` is
#     the direct way to find them (filtering by Path misses processes this
#     session cannot open; filtering by *name* alone would also match an
#     unrelated ekoc from a different checkout, so both are used together).
#
#   * Retrying matters because the other session may re-launch its own tests
#     the instant we yield the CPU, so a single attempt genuinely loses.
#
# Exits 0 only when interpreter/ekoc.exe hashes equal to ekoc_new.exe.

$built  = Join-Path $PSScriptRoot '..\interpreter\ekoc_new.exe'
$target = Join-Path $PSScriptRoot '..\interpreter\ekoc.exe'

if (-not (Test-Path $built)) { Write-Output "nothing to swap: ekoc_new.exe missing"; exit 1 }
$want = (Get-FileHash $built).Hash

for ($i = 0; $i -lt 40; $i++) {
    Get-Process ekoc -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 700
    try {
        Remove-Item -Force -ErrorAction Stop $target
        Copy-Item -Force -ErrorAction Stop $built $target
        if ((Get-FileHash $target).Hash -eq $want) {
            Write-Output "swapped on attempt $i  hash=$($want.Substring(0,12))"
            Remove-Item -Force -ErrorAction SilentlyContinue $built
            exit 0
        }
    } catch { }
    Start-Sleep -Milliseconds 400
}

Write-Output "FAILED to swap after 40 attempts (another session is holding ekoc.exe)"
exit 1
