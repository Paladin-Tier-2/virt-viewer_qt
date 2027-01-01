# Invoked through the 64-bit Windows guest agent. $request is data from the host.
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$backupRoot = Join-Path $env:ProgramData 'VirtViewerQt\Drivers'

function Get-DisplayDriver {
    $devices = @(Get-CimInstance Win32_PnPSignedDriver |
        Where-Object { $_.DeviceClass -eq 'DISPLAY' -and $_.DeviceName -like '*Yttrium*' })
    if ($devices.Count -ne 1 -or $devices[0].InfName -notmatch '^oem\d+\.inf$') {
        throw 'Expected one Yttrium display device with a published INF'
    }
    return $devices[0]
}

function Get-State {
    if (![Environment]::Is64BitProcess) { throw 'Use the x64 guest agent' }
    $driver = Get-DisplayDriver
    $gpu = Get-CimInstance Win32_VideoController |
        Where-Object PNPDeviceID -eq $driver.DeviceID
    $service = Get-CimInstance Win32_SystemDriver -Filter "Name='VioGpu3D'"
    if (!$gpu -or $service.State -ne 'Running') { throw 'Yttrium is not running' }
    $kernel = $service.PathName -replace '^\\SystemRoot', $env:SystemRoot
    $modules = @()
    foreach ($process in Get-Process -Name @('dwm', 'ONENOTE') -ErrorAction SilentlyContinue) {
        foreach ($module in $process.Modules) {
            if ($module.ModuleName -ne 'viogpu_d3d10.dll') { continue }
            $modules += @{
                name = $process.Name
                path = $module.FileName
                hash = (Get-FileHash -LiteralPath $module.FileName).Hash
            }
        }
    }
    return @{
        device = $driver.DeviceID
        inf = $driver.InfName
        version = $driver.DriverVersion
        error = $gpu.ConfigManagerErrorCode
        hz = $gpu.CurrentRefreshRate
        boot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.Ticks
        modules = $modules
        kernel = (Get-FileHash -LiteralPath $kernel).Hash
        x64 = (Get-FileHash "$env:windir\System32\viogpu_d3d10.dll").Hash
        x86 = (Get-FileHash "$env:windir\SysWOW64\viogpu_d3d10.dll").Hash
    }
}

function Invoke-Pnp([string[]]$Arguments) {
    $output = & pnputil.exe @Arguments 2>&1
    if ($LASTEXITCODE -notin 0,3010) { throw "PnP $LASTEXITCODE $output" }
}

function Assert-Current {
    $driver = Get-DisplayDriver
    if ($driver.DeviceID -ne $request.device -or $driver.InfName -ne $request.inf) {
        throw 'Display adapter or active INF changed during deployment'
    }
}

function Export-Backup {
    Assert-Current
    $path = Join-Path $backupRoot $request.id
    New-Item -ItemType Directory -Path $path | Out-Null
    Invoke-Pnp -Arguments @('/export-driver', $request.inf, $path)
    Assert-Export $path
    return $path
}

function Assert-Export([string]$path) {
    $files = @(Get-ChildItem $path -Recurse -Filter viogpu3d.inf)
    if ($files.Count -ne 1) { throw 'Export missing or ambiguous' }
    Assert-Package $files[0].DirectoryName
}

function Assert-Package([string]$dir) {
    foreach ($entry in @{
        kernel = 'viogpu3d.sys'
        x64 = 'x64\viogpu_d3d10_x64.dll'
        x86 = 'x86\viogpu_d3d10_x86.dll'
    }.GetEnumerator()) {
        $hash = (Get-FileHash (Join-Path $dir $entry.Value)).Hash
        if ($hash -ne $request.previous.($entry.Key)) {
            throw "Package $($entry.Key) differs from installed file. Inspect before upgrading."
        }
    }
}

function Install-PackageFiles {
    Assert-Current
    $stage = $request.stage
    if ((Get-FileHash "$stage\driver.zip").Hash -ne $request.archive) { throw 'Transfer mismatch' }
    $pkg = Join-Path $stage 'package'
    Expand-Archive -LiteralPath "$stage\driver.zip" -DestinationPath $pkg
    $certificate = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2("$stage\signer.cer")
    if ($certificate.Thumbprint -ne $request.signer) { throw 'Unexpected signer' }

    # Trust is scoped to the PnP operation. Never remove an existing store entry.
    $added = @()
    try {
        foreach ($store in 'Root','TrustedPublisher') {
            $location = "Cert:\LocalMachine\$store"
            $entry = "$location\$($certificate.Thumbprint)"
            if (!(Test-Path $entry)) {
                Import-Certificate -FilePath "$stage\signer.cer" -CertStoreLocation $location | Out-Null
                $added += $entry
            }
        }
        foreach ($ext in 'sys','cat') {
            $sig = Get-AuthenticodeSignature "$pkg\viogpu3d.$ext"
            if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Thumbprint -ne $request.signer) {
                throw "Signature check failed for viogpu3d.$ext"
            }
        }
        Invoke-Pnp -Arguments @('/add-driver', "$pkg\viogpu3d.inf", '/install')
    } finally {
        foreach ($entry in $added) { Remove-Item -LiteralPath $entry }
    }
}

function Assert-StagedDriver {
    $previous = $request.previous
    $old = Get-WindowsDriver -Online -Driver $previous.inf
    if ($old.Version.ToString() -ne $previous.version -or
        (Split-Path $old.OriginalFileName -Leaf) -ne 'viogpu3d.inf') {
        throw 'Previous driver no longer staged. Recover from the export.'
    }
    Assert-Package (Split-Path $old.OriginalFileName)
}

function Confirm-Upgrade {
    Assert-Current
    $installed = Get-PnpDeviceProperty -InstanceId $request.device -KeyName DEVPKEY_Device_InstallDate
    $boot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToUniversalTime()
    $export = Get-Item -LiteralPath (Join-Path $backupRoot $request.id)
    if (!$installed.Data -or $installed.Data.ToUniversalTime() -ge $boot -or $export.CreationTimeUtc -ge $boot) {
        throw 'Restart Windows after installation and run deploy again'
    }
    Assert-Export $export.FullName
    Assert-StagedDriver
    return $true
}

function Restore-StagedDriver {
    Assert-Current
    $path = Join-Path $backupRoot $request.id
    if (!(Test-Path -LiteralPath $path)) { throw 'Backup missing' }
    # Removing a published INF affects every device using it. Refuse shared packages.
    $users = @(Get-CimInstance Win32_PnPSignedDriver | Where-Object InfName -eq $request.inf)
    if ($users.Count -ne 1) { throw 'Active INF is shared or unused' }
    Assert-StagedDriver
    # Win32_PnPSignedDriver can keep reporting the deleted INF until reboot.
    Invoke-Pnp -Arguments @('/delete-driver', $request.inf, '/uninstall')
}

$result = switch ($request.action) {
    'status' { Get-State }
    'prepare' {
        if (!(bcdedit /enum '{current}' | Select-String 'testsigning +Yes')) {
            throw 'Test signing is required for this package'
        }
        New-Item -ItemType Directory -Path $request.stage | Out-Null
    }
    'backup' { Export-Backup }
    'install' { Install-PackageFiles }
    'confirm' { Confirm-Upgrade }
    'rollback' { Restore-StagedDriver }
    'cleanup' { Remove-Item -LiteralPath $request.stage -Recurse -Force }
    default { throw 'Unknown operation' }
}
ConvertTo-Json -InputObject @{result=$result} -Depth 5 -Compress
