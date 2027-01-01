# Run in a disposable PowerShell process. Exercise real file replacement and
# manifest checks with a local stand-in for the Windows logon task.
param([string]$Sandbox, [scriptblock]$Deploy)

$env:ProgramFiles = $Sandbox
$env:ProgramData = $Sandbox
$bin = Join-Path $Sandbox 'VirtViewerQt\Test\bin'
New-Item -ItemType Directory -Path $bin | Out-Null
$target = Join-Path $bin 'win10-bridge-agent.exe'
Copy-Item "$Sandbox\TestWire.exe" $target
$original = (Get-FileHash $target).Hash
$fake = @{
    State = 'Running'
    Actions = @(@{Execute=$target})
    Triggers = @(@{Enabled=$true; CimClass=@{CimClassName='MSFT_TaskLogonTrigger'}})
}
function Get-ScheduledTask { return $fake }
function Stop-ScheduledTask { $fake.State = 'Ready' }
function Start-ScheduledTask { $fake.State = 'Running' }
function Start-Sleep {}
function Get-Process {
    if ($fake.State -eq 'Running') {
        [pscustomobject]@{Id=1; SessionId=1; Path=$target}
    }
}
$copyBuild = {
    param($SourceDirectory, $OutputDirectory)
    New-Item -ItemType Directory -Path $OutputDirectory | Out-Null
    Copy-Item "$SourceDirectory\win10-bridge-agent.exe" $OutputDirectory
}
& $Deploy -Mode Install -TaskName 'TestOnly' -SourceDirectory $Sandbox -BuildCommand $copyBuild
& $Deploy -Mode Verify -TaskName 'TestOnly'
if ((Get-FileHash $target).Hash -ne (Get-FileHash "$Sandbox\win10-bridge-agent.exe").Hash) {
    throw 'Test installation mismatch'
}
& $Deploy -Mode Rollback -TaskName 'TestOnly'
if ((Get-FileHash $target).Hash -ne $original) { throw 'Test rollback mismatch' }
Write-Output 'Agent deployment and rollback passed with a simulated task.'
