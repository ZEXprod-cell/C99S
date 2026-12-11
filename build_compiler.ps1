# Builds the C99S compiler with GCC (MinGW-w64):
#   c99s.exe              - transpiles .C9S to C (build|run --emit-c)
#   build\c99s-check.exe  - parser/typecheck/borrow checker
#
# Usage:  powershell -ExecutionPolicy Bypass -File .\build_compiler.ps1

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path

Push-Location $Root
try {
    $CC = "gcc"
    $CFLAGS = @("-std=c99", "-Wall", "-Wextra", "-O2")

    $buildDir = Join-Path $Root "build"
    if (-not (Test-Path $buildDir)) {
        New-Item -ItemType Directory -Path $buildDir | Out-Null
    }

    Write-Host "[1/2] Building c99s.exe ..."
    $c99sSrc = @(
        "tools/c99s/main.c",
        "compiler/lexer/lexer.c",
        "compiler/parser/parser.c",
        "compiler/typecheck/typecheck.c",
        "compiler/borrow/borrow.c",
        "compiler/ir/mir.c",
        "compiler/ir/mir_lower.c",
        "compiler/backend/c/mir_c.c",
        "compiler/backend/c/c_backend.c"
    )
    $includes = @(
        "-Icompiler/lexer",
        "-Icompiler/parser",
        "-Icompiler/ast",
        "-Icompiler/typecheck",
        "-Icompiler/borrow",
        "-Icompiler/backend/c"
    )
    & $CC @CFLAGS @includes @c99sSrc -o c99s.exe
    if ($LASTEXITCODE -ne 0) { throw "Compilation of c99s.exe failed." }

    Write-Host "[2/2] Building build\c99s-check.exe ..."
    $checkSrc = @(
        "tools/c99s-check/main.c",
        "compiler/lexer/lexer.c",
        "compiler/parser/parser.c",
        "compiler/typecheck/typecheck.c",
        "compiler/borrow/borrow.c",
        "compiler/ir/ir.c"
    )
    $checkIncludes = @(
        "-Icompiler/lexer",
        "-Icompiler/parser",
        "-Icompiler/ast",
        "-Icompiler/typecheck",
        "-Icompiler/borrow",
        "-Icompiler/ir"
    )
    & $CC @CFLAGS @checkIncludes @checkSrc -o build/c99s-check.exe
    if ($LASTEXITCODE -ne 0) { throw "Compilation of c99s-check.exe failed." }

    Write-Host "OK: c99s.exe, build\c99s-check.exe"
}
finally {
    Pop-Location
}
