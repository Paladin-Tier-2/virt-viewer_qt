param(
    [string]$Compiler = "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319\csc.exe",
    [string]$OutputDirectory = (Join-Path $env:TEMP "virt-viewer-qt-guest"),
    [string]$SourceDirectory = $PSScriptRoot
)

$ErrorActionPreference = "Stop"

if (-not (Test-Path -LiteralPath $Compiler -PathType Leaf)) {
    throw "C# compiler was not found: $Compiler"
}

New-Item -ItemType Directory -Force -Path $OutputDirectory | Out-Null
$testExecutable = Join-Path $OutputDirectory "TestWire.exe"
$agentExecutable = Join-Path $OutputDirectory "win10-bridge-agent.exe"

& $Compiler /nologo /define:TRACE /target:exe "/out:$testExecutable" `
    (Join-Path $SourceDirectory "Wire.cs") `
    (Join-Path $SourceDirectory "ClipboardHtml.cs") `
    (Join-Path $SourceDirectory "Tests\TestWire.cs")
if ($LASTEXITCODE -ne 0) {
    throw "Guest wire tests did not compile (csc exit $LASTEXITCODE)"
}

& $testExecutable
if ($LASTEXITCODE -ne 0) {
    throw "Guest wire tests failed (exit $LASTEXITCODE)"
}

& $Compiler /nologo /define:TRACE /target:winexe /platform:x64 /optimize+ "/out:$agentExecutable" `
    /reference:System.Drawing.dll /reference:System.Windows.Forms.dll `
    (Join-Path $SourceDirectory "Wire.cs") `
    (Join-Path $SourceDirectory "ClipboardHtml.cs") `
    (Join-Path $SourceDirectory "GuestAgent.cs") `
    (Join-Path $SourceDirectory "ClipboardSync.cs") `
    (Join-Path $SourceDirectory "Program.cs")
if ($LASTEXITCODE -ne 0) {
    throw "Guest clipboard agent did not compile (csc exit $LASTEXITCODE)"
}

Write-Host "Built guest tests and agent in $OutputDirectory"
