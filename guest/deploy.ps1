param(
    [ValidateSet('Install', 'Verify', 'Rollback')] [string]$Mode = 'Verify',
    [string]$TaskName = 'VQT-M3-Agent',
    [string]$SigningThumbprint,
    [string]$SourceDirectory = $PSScriptRoot,
    $BuildCommand
)

$ErrorActionPreference = 'Stop'
$task = Get-ScheduledTask -TaskPath '\' -TaskName $TaskName
$exe = $task.Actions.Execute
if ($task.Actions.Count -ne 1 -or $exe -notlike "$env:ProgramData\VirtViewerQt\*\bin\win10-bridge-agent.exe" -or
    $task.State -eq 'Disabled' -or !($task.Triggers | Where-Object { $_.Enabled -and $_.CimClass.CimClassName -eq 'MSFT_TaskLogonTrigger' })) {
    throw 'Expected an enabled VirtViewerQt agent logon task'
}
$state = Join-Path $env:ProgramFiles 'VirtViewerQt\Clipboard'
$manifest = Join-Path $state 'agent.json'
function Get-AgentHash($path) {
    (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash
}
function Test-Agent($hash) {
    $agents = @(Get-Process -Name win10-bridge-agent -ErrorAction SilentlyContinue)
    if ($agents.Count -ne 1 -or $agents[0].SessionId -eq 0 -or $agents[0].Path -ne $exe -or
        (Get-AgentHash $exe) -ne $hash -or
        (Get-ScheduledTask -TaskPath '\' -TaskName $TaskName).State -ne 'Running') {
        throw 'Missing or mismatched interactive agent, executable or task'
    }
    Write-Output "Agent PID $($agents[0].Id) session $($agents[0].SessionId) SHA256 $hash"
}
function Stop-Agent {
    Stop-ScheduledTask -InputObject $task
    for ($i = 0; $i -lt 40; ++$i) {
        if (!(Get-Process -Name win10-bridge-agent -ErrorAction SilentlyContinue)) { return }
        Start-Sleep -Milliseconds 250
    }
    throw 'Agent still running'
}
function Start-Agent($hash) {
    Start-ScheduledTask -InputObject $task
    Start-Sleep -Seconds 4
    Test-Agent $hash
}
if ($Mode -eq 'Verify') {
    $release = Get-Content -Raw -LiteralPath $manifest | ConvertFrom-Json
    if ($release.Path -ne $exe) { throw 'Task target changed' }
    Test-Agent $release.Hash
    return
}

New-Item -ItemType Directory -Force -Path $state | Out-Null
$previous = Get-AgentHash $exe
$staged = Join-Path $state ([Guid]::NewGuid().ToString() + '.exe')
$backup = Join-Path $state "$previous.exe"
if ($Mode -eq 'Install') {
    $build = Join-Path $state ([Guid]::NewGuid().ToString())
    try {
        if (!$BuildCommand) { $BuildCommand = Join-Path $PSScriptRoot 'build.ps1' }
        & $BuildCommand -SourceDirectory $SourceDirectory -OutputDirectory $build
        $next = Join-Path $build 'win10-bridge-agent.exe'
        if ($SigningThumbprint) {
            $cert = Get-Item -LiteralPath "Cert:\LocalMachine\My\$SigningThumbprint"
            $signature = Set-AuthenticodeSignature -FilePath $next -Certificate $cert -HashAlgorithm SHA256
            if ($signature.Status -ne 'Valid') { throw 'Agent signing failed' }
        } elseif ((Get-AuthenticodeSignature $exe).Status -ne 'NotSigned') {
            throw 'Refusing to replace a signed executable without a signing certificate'
        }
        $hash = Get-AgentHash $next
        if ($hash -eq $previous -and (Test-Path -LiteralPath $manifest)) {
            $release = Get-Content -Raw -LiteralPath $manifest | ConvertFrom-Json
            if ($release.Hash -eq $hash -and $release.Path -eq $exe -and $task.State -eq 'Running') {
                Test-Agent $hash
                return
            }
        }
        Move-Item -LiteralPath $next -Destination $staged
    } finally {
        if (Test-Path -LiteralPath $build) { Remove-Item -LiteralPath $build -Recurse -Force }
    }
} else {
    $release = Get-Content -Raw -LiteralPath $manifest | ConvertFrom-Json
    if ($release.Path -ne $exe -or $release.Hash -ne $previous) { throw 'Installed agent changed' }
    $hash = $release.Previous
    $next = Join-Path $state "$hash.exe"
    if ((Get-AgentHash $next) -ne $hash) { throw 'Backup mismatch' }
}
if (!(Test-Path -LiteralPath $backup)) { Copy-Item -LiteralPath $exe -Destination $backup }
if ((Get-AgentHash $backup) -ne $previous) { throw 'Backup mismatch' }
if ($Mode -eq 'Rollback') { Copy-Item -LiteralPath $next -Destination $staged }
$wasRunning = $task.State -eq 'Running'
try {
    Stop-Agent
    [IO.File]::Replace($staged, $exe, (Join-Path $state 'last-replaced.exe'))
    Start-Agent $hash
    @{Path=$exe; Hash=$hash; Previous=$previous} | ConvertTo-Json |
        Set-Content -LiteralPath "$manifest.new" -Encoding UTF8
    Move-Item -LiteralPath "$manifest.new" -Destination $manifest -Force
} catch {
    Stop-Agent
    Copy-Item -LiteralPath $backup -Destination $exe -Force
    if ($wasRunning) { Start-Agent $previous }
    throw
} finally {
    if (Test-Path -LiteralPath $staged) { Remove-Item -LiteralPath $staged }
}
