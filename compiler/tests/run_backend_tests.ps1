# Backend codegen regression tests.
# Usage: powershell -ExecutionPolicy Bypass -File .\compiler\tests\run_backend_tests.ps1
# Requires c99s.exe in the repository root (see build_compiler.ps1).

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path))
$Tmp = Join-Path $env:TEMP ("c99s_backend_test_" + [guid]::NewGuid().ToString("N") + ".c")

function Fail($Message) {
    Write-Host "FAIL: $Message"
    exit 1
}

Push-Location $Root
try {
    if (-not (Test-Path ".\c99s.exe")) { Fail "c99s.exe not found; run build_compiler.ps1 first" }

    & .\c99s.exe build .\compiler\tests\nested_ptr.C9S --emit-c | Out-File -Encoding ascii $Tmp
    if ($LASTEXITCODE -ne 0) { Fail "transpiler exited with $LASTEXITCODE" }

    $src = Get-Content -Raw $Tmp
    $expected = @(
        "uint8_t * * inout_frame",
        "uint8_t * * * frame",
        "const uint8_t * data",
        "uint8_t * const * cell",
        "const uint8_t * * data",
        "test_ref(const uint8_t * value)",
        "test_ref_mut(uint8_t * value)"
    )
    foreach ($pattern in $expected) {
        if (-not $src.Contains($pattern)) { Fail "missing generated type: $pattern" }
    }

    if (Get-Command gcc -ErrorAction SilentlyContinue) {
        & gcc -std=c99 -Wall -Werror -I.\runtime -c $Tmp -o "$Tmp.o"
        if ($LASTEXITCODE -ne 0) { Fail "gcc rejected generated C" }
        Remove-Item -Force "$Tmp.o" -ErrorAction SilentlyContinue
    } else {
        Write-Host "note: gcc not found, skipping C compile check"
    }

    Write-Host "OK: nested pointer codegen"
}
finally {
    Remove-Item -Force $Tmp -ErrorAction SilentlyContinue
    Pop-Location
}
