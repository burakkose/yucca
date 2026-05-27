#Requires -Version 5.1
<#
.SYNOPSIS
    Native Windows developer entrypoint for yucca. Mirrors Makefile targets.

.DESCRIPTION
    Wraps the cmake/ctest commands and `windows-clang*` presets so Windows
    contributors get the same one-word workflow as Linux contributors using
    `make`. Requires LLVM-MinGW UCRT and CMake 3.28+ on PATH; see README.md.

.EXAMPLE
    .\build.ps1 test
    Configure, build, and run unit tests with the `windows-clang` preset.

.EXAMPLE
    .\build.ps1 release
    Optimized release build with the `windows-clang-release` preset.

.EXAMPLE
    .\build.ps1 test -Preset windows-asan -Jobs 8
    Run tests under AddressSanitizer with 8 parallel build jobs.
#>
[CmdletBinding()]
param(
    [Parameter(Position = 0)]
    [ValidateSet('help', 'build', 'test', 'format', 'format-check', 'analyze',
                 'release', 'ubsan', 'clean')]
    [string]$Target = 'help',

    [string]$Preset = '',

    [int]$Jobs = 0
)

$ErrorActionPreference = 'Stop'

function Resolve-Preset {
    param([string]$Target, [string]$OverridePreset)
    if ($OverridePreset) { return $OverridePreset }
    switch ($Target) {
        'analyze' { 'windows-analyze' }
        'release' { 'windows-clang-release' }
        'ubsan'   { 'windows-ubsan' }
        default   { 'windows-clang' }
    }
}

function Assert-Tool {
    param([string]$Name)
    if (-not (Get-Command $Name -ErrorAction SilentlyContinue)) {
        throw "Required tool '$Name' is not on PATH. See README.md > Windows for setup."
    }
}

function Invoke-Native {
    param([Parameter(Mandatory)] [string]$Tool, [string[]]$Arguments = @())
    & $Tool @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "$Tool exited with code $LASTEXITCODE"
    }
}

function Show-Help {
    @'
yucca build.ps1 -- Windows developer entrypoint (mirrors the Makefile).

Usage:
    .\build.ps1 <target> [-Preset <name>] [-Jobs <n>] [-Verbose]

Targets:
    build           Configure and build (preset: windows-clang)
    test            Build and run unit tests
    format          Apply clang-format to all sources
    format-check    Verify clang-format compliance
    analyze         Build with clang-tidy enforced (preset: windows-analyze)
    release         Optimized release build (preset: windows-clang-release)
    ubsan           Build and test with UBSan (preset: windows-ubsan)
    clean           Remove the selected build tree
    help            Show this help

Options:
    -Preset <name>  Override the preset (e.g. windows-asan, windows-tsan)
    -Jobs <n>       Override parallel job count (default: logical CPU count)
    -Verbose        Pass --verbose to the cmake build step

Examples:
    .\build.ps1 test
    .\build.ps1 release
    .\build.ps1 test -Preset windows-asan -Jobs 8
'@ | Write-Host
}

if ($Target -eq 'help') {
    Show-Help
    return
}

$preset    = Resolve-Preset -Target $Target -OverridePreset $Preset
$buildDir  = Join-Path 'build' $preset
$jobCount  = if ($Jobs -gt 0) { $Jobs } else { [Environment]::ProcessorCount }
$isVerbose = $PSBoundParameters.ContainsKey('Verbose') -and $VerbosePreference -ne 'SilentlyContinue'

if ($Target -eq 'clean') {
    if (Test-Path $buildDir) {
        Remove-Item -Recurse -Force -LiteralPath $buildDir
        Write-Host "Removed $buildDir"
    } else {
        Write-Host "Nothing to clean at $buildDir"
    }
    return
}

Assert-Tool 'cmake'
if ($Target -in @('test', 'ubsan')) { Assert-Tool 'ctest' }

Invoke-Native cmake @('--preset', $preset)

$buildArgs = @('--build', '--preset', $preset, '--parallel', "$jobCount")
if ($isVerbose) { $buildArgs += '--verbose' }
switch ($Target) {
    'format'       { $buildArgs += @('--target', 'format-fix') }
    'format-check' { $buildArgs += @('--target', 'format-check') }
}
Invoke-Native cmake $buildArgs

if ($Target -in @('test', 'ubsan')) {
    Invoke-Native ctest @('--test-dir', $buildDir, '--output-on-failure')
}
