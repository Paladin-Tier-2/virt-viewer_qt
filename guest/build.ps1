param(
    [string]$Compiler = "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319\csc.exe",
    [string]$OutputDirectory = (Join-Path $env:TEMP "virt-viewer-qt-guest")
)

$ErrorActionPreference = "Stop"

if (-not (Test-Path -LiteralPath $Compiler -PathType Leaf)) {
    throw "C# compiler was not found: $Compiler"
}

New-Item -ItemType Directory -Force -Path $OutputDirectory | Out-Null
$testExecutable = Join-Path $OutputDirectory "TestTouchModel.exe"
$agentExecutable = Join-Path $OutputDirectory "win10-bridge-agent.exe"

& $Compiler /nologo /define:TRACE /target:exe "/out:$testExecutable" `
    (Join-Path $PSScriptRoot "Wire.cs") `
    (Join-Path $PSScriptRoot "TouchModel.cs") `
    (Join-Path $PSScriptRoot "Tests\TestTouchModel.cs")
if ($LASTEXITCODE -ne 0) {
    throw "Guest model tests did not compile (csc exit $LASTEXITCODE)"
}

& $testExecutable
if ($LASTEXITCODE -ne 0) {
    throw "Guest model tests failed (exit $LASTEXITCODE)"
}

& $Compiler /nologo /define:TRACE /target:winexe /platform:x64 /optimize+ "/out:$agentExecutable" `
    /reference:System.Drawing.dll /reference:System.Windows.Forms.dll `
    (Join-Path $PSScriptRoot "Wire.cs") `
    (Join-Path $PSScriptRoot "TouchModel.cs") `
    (Join-Path $PSScriptRoot "GuestAgent.cs") `
    (Join-Path $PSScriptRoot "ClipboardSync.cs") `
    (Join-Path $PSScriptRoot "Program.cs")
if ($LASTEXITCODE -ne 0) {
    throw "Guest touch agent did not compile (csc exit $LASTEXITCODE)"
}

Write-Host "Built guest tests and agent in $OutputDirectory"
