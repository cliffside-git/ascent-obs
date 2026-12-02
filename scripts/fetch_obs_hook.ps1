param(
    # Where the six files go: <Destination>/graphics-hook64.dll etc.
    # build_script.ps1 copies them to data/obs-plugins/win-capture/obs/.
    [Parameter(Mandatory = $true)][string]$Destination,
    # A zip already downloaded (skips the download; still hash-checked).
    [string]$ZipPath = "",
    # Only check files already in $Destination (CI runs this after signing,
    # to prove our signing step left OBS's signature alone).
    [switch]$VerifyOnly
)

# OBS mode: ascent-obs ships OBS Studio's own graphics hook, unmodified and
# signed by OBS, for games whose anti-cheat admits only known hooks (League,
# Valorant). The files must stay byte-for-byte OBS's: never re-sign, patch
# or rebuild them. Bumping the OBS version means changing every pin below
# from the new official release (see SOURCE.txt beside the files).

$ErrorActionPreference = "Stop"

$ObsVersion = "33.0.3"
$ZipName = "OBS-Studio-$ObsVersion-Windows-x64.zip"
$ZipUrl = "https://github.com/obsproject/obs-studio/releases/download/$ObsVersion/$ZipName"
# GitHub's own digest for the release asset
$ZipSha256 = "18A68C325ADBDA6F6082D5281021A8D1E35A6432842800618E8690B71925C107"
$Signer = 'CN="OBS Project, LLC"'

$Files = [ordered]@{
    "graphics-hook32.dll"        = "E51B81645DF3B06458547D9433EAA6B679B1E8FEB214EC14ECDFEB23E2A34B66"
    "graphics-hook64.dll"        = "1261CF476829354A3831E97BC77B9AF6A1340832E3ED4E079DC2B98B79857D2A"
    "inject-helper32.exe"        = "2BCD432D538EF4A9999FF9BE5BE1CD9079DFF94EB60C7E1AD0886BF6A822D122"
    "inject-helper64.exe"        = "4ECC338F9232817F19A3F0228BD3DE4FB8BDDABFFA65A94B9227C02A1545BB0D"
    "get-graphics-offsets32.exe" = "D761A8ABFC2AFB8392D561766A06A7D44D072558C49996DC78952CA221B6AD13"
    "get-graphics-offsets64.exe" = "46AA1BD9B246D5165A27B597B791B3B6D5E8BF6A1B4008F510BC9995CCCEBDAC"
}

function Test-ObsFile([string]$Path, [string]$Expected) {
    $name = Split-Path $Path -Leaf
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { throw "missing: $name" }
    $hash = (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
    if ($hash -ne $Expected) { throw "$name sha256 $hash, expected $Expected" }
    $sig = Get-AuthenticodeSignature -LiteralPath $Path
    if ($sig.Status -ne "Valid") { throw "$name signature is $($sig.Status)" }
    if (-not $sig.SignerCertificate.Subject.StartsWith($Signer)) {
        throw "$name signed by '$($sig.SignerCertificate.Subject)', expected $Signer"
    }
    Write-Host "  ok $name $hash ($Signer)"
}

New-Item -ItemType Directory -Force $Destination | Out-Null
$Destination = (Resolve-Path $Destination).Path

if ($VerifyOnly) {
    Write-Host "Verifying OBS $ObsVersion hook files in $Destination"
    foreach ($f in $Files.Keys) { Test-ObsFile (Join-Path $Destination $f) $Files[$f] }
    exit 0
}

$Work = Join-Path ([IO.Path]::GetTempPath()) "obs-hook-$ObsVersion-$PID"
New-Item -ItemType Directory -Force $Work | Out-Null
try {
    if ($ZipPath -eq "") {
        $ZipPath = Join-Path $Work $ZipName
        Write-Host "Downloading $ZipUrl"
        $ProgressPreference = "SilentlyContinue"
        Invoke-WebRequest -Uri $ZipUrl -OutFile $ZipPath -UseBasicParsing
    }
    $zipHash = (Get-FileHash -LiteralPath $ZipPath -Algorithm SHA256).Hash
    if ($zipHash -ne $ZipSha256) { throw "$ZipName sha256 $zipHash, expected $ZipSha256" }
    Write-Host "  ok $ZipName $zipHash"

    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [IO.Compression.ZipFile]::OpenRead($ZipPath)
    try {
        foreach ($f in $Files.Keys) {
            # the hook files live in win-capture's data folder; the layout
            # above it changed across OBS versions, so match the tail only
            $entries = @($zip.Entries | Where-Object {
                ($_.FullName -replace '\\', '/') -match "(^|/)win-capture/data/$([regex]::Escape($f))$"
            })
            if ($entries.Count -ne 1) { throw "$f found $($entries.Count) times in $ZipName" }
            $out = Join-Path $Destination $f
            [IO.Compression.ZipFileExtensions]::ExtractToFile($entries[0], $out, $true)
            Test-ObsFile $out $Files[$f]
        }
    } finally {
        $zip.Dispose()
    }
} finally {
    Remove-Item -Recurse -Force $Work -ErrorAction SilentlyContinue
}

Write-Host "OBS $ObsVersion hook files ready in $Destination"
