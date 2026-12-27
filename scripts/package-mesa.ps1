# Run on the Windows signing machine with the WDK and SDK tools on PATH.
[CmdletBinding()]
param(
    [string]$Base,
    [string]$Mesa,
    [string]$OutputDirectory,
    [version]$Version
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

# The guest agent sends the same inputs as the standalone PowerShell command.
if ($request) {
    if ($request.id -notmatch '^[a-f0-9]{32}$') { throw 'Invalid staging ID' }
    $Mesa = Join-Path $env:windir "Temp\VQT$($request.id)"
    $Base = "$Mesa\base.zip"
    $OutputDirectory = "$Mesa\releases"
    $Version = [version]$request.version
    $env:Path = "$($request.tools);$env:Path"
    switch ($request.action) {
        'prepare' {
            Get-Command Inf2Cat.exe, signtool.exe | Out-Null
            New-Item -ItemType Directory -Path $Mesa | Out-Null
            New-Item -ItemType Directory -Path "$Mesa\x64","$Mesa\x86" | Out-Null
            return (ConvertTo-Json @{result=$Mesa} -Compress)
        }
        'cleanup' {
            Remove-Item -LiteralPath $Mesa -Recurse -Force
            return '{"result":true}'
        }
        'package' { break }
        default { throw 'Unknown signing operation' }
    }
} elseif (!$Base -or !$Mesa -or !$OutputDirectory) {
    throw 'Supply -Base, -Mesa and -OutputDirectory'
}

function Sign-DriverFile([string]$Path) {
    $log = & signtool.exe sign /fd SHA256 /sm /s My /sha1 $cert.Thumbprint $Path
    if ($LASTEXITCODE) { throw "Signing $Path failed: $log" }
    $signature = Get-AuthenticodeSignature -LiteralPath $Path
    if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Thumbprint -ne $cert.Thumbprint) {
        throw "Signature verification failed for $Path"
    }
}

function Get-Digest([string]$Path) {
    # Use the same lowercase SHA-256 representation as Python's hashlib.
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Update-DriverVersion([string]$Inf, [version]$Requested) {
    # Windows ranks the driver date before the version.
    $text = Get-Content -Raw -LiteralPath $Inf
    if ($text -notmatch '(?im)^DriverVer\s*=\s*([^,]+),\s*([\d.]+)') { throw 'Missing DriverVer' }
    $culture = [cultureinfo]::InvariantCulture
    $previousDate = [datetime]::ParseExact($Matches[1].Trim(), 'MM/dd/yyyy', $culture)
    $old = [version]$Matches[2]
    if (!$Requested) {
        $Requested = [version]::new($old.Major, $old.Minor, $old.Build, $old.Revision + 1)
    }
    if ($Requested.Revision -lt 0 -or $Requested -le $old -or [datetime]::Today -lt $previousDate) {
        throw 'Use a higher four-part version and a nondecreasing signing date'
    }
    $date = [datetime]::Today.ToString('MM/dd/yyyy', $culture)
    $text -replace '(?im)^DriverVer\s*=[^\r\n]*', "DriverVer = $date,$Requested" |
        Set-Content -LiteralPath $Inf -Encoding ASCII -NoNewline
    return $Requested.ToString()
}

$build = Get-Content -Raw -LiteralPath "$Mesa\build.json" | ConvertFrom-Json
if ((Get-Digest $Base) -ne $build.base) { throw 'Base ZIP differs from the approved release' }
$cert = Get-Item "Cert:\LocalMachine\My\$($build.signer)"
if (!$cert.HasPrivateKey) { throw 'Signing key unavailable' }

$work = Join-Path $env:TEMP ("mesa-" + [guid]::NewGuid().ToString('N'))
try {
    Expand-Archive -LiteralPath $Base -DestinationPath $work
    Get-ChildItem $work -File -Recurse | ForEach-Object { $_.IsReadOnly = $false }
    $kernel = Get-Digest "$work\viogpu3d.sys"
    if ($kernel -ne $build.kernel) { throw 'Unexpected Yttrium kernel' }
    $release = Update-DriverVersion "$work\viogpu3d.inf" $Version
    $out = Join-Path $OutputDirectory $release
    if (Test-Path $out) { throw "Release directory already exists: $out" }

    foreach ($arch in 'x64','x86') {
        $relative = "$arch\viogpu_d3d10_$arch.dll"
        Copy-Item -LiteralPath "$Mesa\$relative" -Destination "$work\$relative" -Force
        if ((Get-Digest "$work\$relative") -ne $build.$arch) { throw "Stale $arch DLL" }
    }
    Remove-Item -LiteralPath "$work\viogpu3d.cat" -Force
    if ($build.unsigned_kernel) {
        Copy-Item -LiteralPath "$Mesa\viogpu3d.sys" -Destination "$work\viogpu3d.sys" -Force
        if ((Get-Digest "$work\viogpu3d.sys") -ne $build.unsigned_kernel) { throw 'Stale kernel' }
        # The catalog must cover the signed SYS, whose bytes differ from the build.
        Sign-DriverFile "$work\viogpu3d.sys"
        $kernel = Get-Digest "$work\viogpu3d.sys"
    }
    $log = & Inf2Cat.exe "/driver:$work" /os:10_X64 /uselocaltime
    if ($LASTEXITCODE) { throw "Catalog generation failed: $log" }
    Sign-DriverFile "$work\viogpu3d.cat"

    New-Item -ItemType Directory -Path $out | Out-Null
    Compress-Archive -Path "$work\*" -DestinationPath "$out\driver.zip"
    Export-Certificate -Cert $cert -FilePath "$out\signer.cer" -Type CERT | Out-Null
    @"
[release]
version = "$release"
mesa = "$($build.mesa)"
yttrium = "$($build.yttrium)"
archive = "$release/driver.zip"
certificate = "$release/signer.cer"
signer = "$($cert.Thumbprint)"

[sha256]
archive = "$(Get-Digest "$out\driver.zip")"
kernel = "$kernel"
x64 = "$($build.x64)"
x86 = "$($build.x86)"
certificate = "$(Get-Digest "$out\signer.cer")"
"@ | Set-Content -LiteralPath "$out\manifest.toml" -Encoding ASCII
    if ($request) { ConvertTo-Json @{result=$out} -Compress }
    else { Write-Output "Signed release: $out" }
} finally {
    if (Test-Path $work) { Remove-Item -LiteralPath $work -Recurse -Force }
}
