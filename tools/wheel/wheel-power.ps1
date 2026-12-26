# Run in Windows as Administrator. Only the dedicated QEMU wheel needs this.
param(
    [ValidateSet('status', 'active', 'default')]
    [string]$Mode = 'status'
)

$ErrorActionPreference = 'Stop'
# QEMU's tablet and keyboard can share the mouse's USB vendor and product IDs.
$mice = @(Get-PnpDevice -PresentOnly | Where-Object {
    $_.InstanceId -like 'USB\VID_0627&PID_0001\*' -and
    (Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_BusReportedDeviceDesc).Data -eq 'QEMU USB Mouse'
})
if ($mice.Count -ne 1) {
    throw "Expected one QEMU USB Mouse, found $($mice.Count)."
}

$id = $mice[0].InstanceId
$path = "HKLM:\SYSTEM\CurrentControlSet\Enum\$id\Device Parameters"
$name = 'SelectiveSuspendEnabled'
$key = Get-Item -LiteralPath $path
if ($key.GetValue($name) -notin 0, 1 -or $key.GetValueKind($name) -ne 'DWord') {
    throw "Unexpected or missing selective suspend setting for $id."
}

$original = $key.GetValue($name)
if ($Mode -ne 'status') {
    $target = [int]($Mode -eq 'default')
    if ($original -ne $target) {
        Set-ItemProperty -LiteralPath $path -Name $name -Value $target
        try {
            pnputil.exe /restart-device $id
            if ($LASTEXITCODE -ne 0 -or (Get-PnpDevice -InstanceId $id).Status -ne 'OK' -or
                (Get-Item -LiteralPath $path).GetValue($name) -ne $target) {
                throw "Could not verify the device restart for $id."
            }
        } catch {
            Set-ItemProperty -LiteralPath $path -Name $name -Value $original
            throw
        }
    }
}

Get-ItemProperty -LiteralPath $path | Select-Object @{Name='Device'; Expression={$id}}, SelectiveSuspendEnabled
