$ErrorActionPreference = 'Stop'

$cmd  = if ($args.Count -gt 0) { [string]$args[0] } else { '' }
$rest = if ($args.Count -gt 1) { @($args[1..($args.Count - 1)]) } else { @() }

function Show-Usage([switch]$Stderr) {
    $text = @'
Usage: .\dd.ps1 <command> [args...]   (or: dd <command> [args...])

Commands:
  build         Configure and build Debug and Release
  debug         Configure and build Debug
  release       Configure and build Release
  test          Build and run CTest for Debug and Release
  test-debug    Build and run CTest for Debug
  test-release  Build and run CTest for Release
  asan          Build Debug with AddressSanitizer and run CTest
  vs            Open this folder in Visual Studio
  clean         Remove Windows build directories
  fmt           Run clang-format on library sources
  env           Import the MSVC compiler environment into this shell
  help          Show this help
'@
    if ($Stderr) { [Console]::Error.WriteLine($text) } else { Write-Host $text }
}

if (-not $cmd -or $cmd -in @('help', '-h', '--help', '/?')) {
    Show-Usage
    exit 0
}

function Enter-Msvc {
    if ($env:VSCMD_VER -and (Get-Command cl.exe -ErrorAction SilentlyContinue)) { return }
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path -LiteralPath $vswhere)) { throw 'Visual Studio installer (vswhere.exe) not found.' }
    $arch = if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') { 'arm64' } else { 'x64' }
    $req  = if ($arch -eq 'arm64') { 'Microsoft.VisualStudio.Component.VC.Tools.ARM64' } else { 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64' }
    $vs   = @(& $vswhere -latest -products * -requires $req -property installationPath) | Select-Object -First 1
    if (-not $vs) { throw 'Visual Studio with C++ build tools not found.' }
    $env:VSCMD_VER = $null
    $env:VSCMD_ARG_TGT_ARCH = $null
    $env:VSCMD_ARG_HOST_ARCH = $null
    $vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvarsall.bat'
    & $env:ComSpec /d /s /c "`"$vcvars`" $arch >nul && set" | ForEach-Object {
        if ($_ -match '^([^=]+)=(.*)$') {
            [Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process')
        }
    }
    foreach ($tool in @('cl.exe', 'link.exe', 'rc.exe')) {
        if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
            throw "MSVC environment incomplete: $tool not found after vcvarsall.bat."
        }
    }
}

if ($cmd -eq 'env') {
    Enter-Msvc
    return
}

function Invoke-Checked([string]$Exe, [string[]]$Arguments) {
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

function Build-Config([string]$Preset, [string[]]$Extra) {
    Enter-Msvc
    Invoke-Checked cmake @('--preset', $Preset)
    Invoke-Checked cmake (@('--build', '--preset', $Preset) + $Extra)
}

function Test-Config([string]$Preset, [string[]]$Extra) {
    Build-Config $Preset @()
    Invoke-Checked ctest (@('--preset', $Preset) + $Extra)
}

Push-Location $PSScriptRoot
try {
    switch ($cmd) {
        'vs'           {
            if ($rest.Count -gt 0) { throw 'vs does not accept arguments.' }
            $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
            if (-not (Test-Path -LiteralPath $vswhere)) { throw 'Visual Studio installer (vswhere.exe) not found.' }
            $devenv = & $vswhere -latest -find 'Common7\IDE\devenv.exe'
            if ($LASTEXITCODE -ne 0) { throw "vswhere failed with exit code $LASTEXITCODE." }
            if (-not $devenv) { throw 'Visual Studio IDE not found. Build Tools alone cannot open a folder.' }
            Start-Process -FilePath $devenv -ArgumentList ('"{0}"' -f $PSScriptRoot) -WorkingDirectory $PSScriptRoot
        }
        'build'        { Build-Config 'debug' $rest; Build-Config 'release' $rest }
        'debug'        { Build-Config 'debug' $rest }
        'release'      { Build-Config 'release' $rest }
        'test'         { Test-Config 'debug' $rest; Test-Config 'release' $rest }
        'test-debug'   { Test-Config 'debug' $rest }
        'test-release' { Test-Config 'release' $rest }
        'asan'         { Test-Config 'asan' $rest }
        'clean'        { Remove-Item -Recurse -Force -ErrorAction SilentlyContinue build\debug, build\release }
        'fmt'          {
            $cf = (Get-Command clang-format -ErrorAction SilentlyContinue).Source
            if (-not $cf) {
                $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
                if (Test-Path $vswhere) {
                    $vs = & $vswhere -latest -products * -property installationPath
                    $candidate = Join-Path "$vs" 'VC\Tools\Llvm\x64\bin\clang-format.exe'
                    if ($vs -and (Test-Path $candidate)) { $cf = $candidate }
                }
            }
            if (-not $cf) { throw "clang-format not found on PATH or in Visual Studio's LLVM tools." }
            # Relative paths in batches keep each call under Windows' command-line limit.
            $files = @(Get-ChildItem include, src, tests, examples -Recurse -File -ErrorAction SilentlyContinue |
                Where-Object { $_.Extension -in @('.h', '.hpp', '.c', '.cpp', '.mm') } |
                Resolve-Path -Relative)
            for ($i = 0; $i -lt $files.Count; $i += 100) {
                Invoke-Checked $cf (@('-i') + $files[$i..([Math]::Min($i + 99, $files.Count - 1))])
            }
        }
        default {
            [Console]::Error.WriteLine("Unknown command: $cmd`n")
            Show-Usage -Stderr
            exit 2
        }
    }
}
finally {
    Pop-Location
}
