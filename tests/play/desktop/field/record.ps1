# Local evidence only. No network settings are changed.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('First','Round')][string] $Task,
    [Parameter(Mandatory)][string] $OutputDirectory,
    [string] $Dotnet,
    [switch] $Live,
    [switch] $ExclusiveDesktop
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if ($Live -ne $ExclusiveDesktop) { throw 'Live and ExclusiveDesktop must be used together.' }
$python = (Get-Command python.exe -CommandType Application | Select-Object -First 1).Source
$base = [IO.Path]::GetFullPath($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory))
if ((Test-Path -LiteralPath $base) -or !(Test-Path -LiteralPath (Split-Path -Parent $base) -PathType Container)) {
    throw 'Use a new directory under an existing local directory.'
}
for ($parent = [IO.Directory]::GetParent($base); $null -ne $parent; $parent = $parent.Parent) {
    if (Test-Path -LiteralPath (Join-Path $parent.FullName '.git')) { throw 'Use a folder outside the checkout.' }
}
function Get-FieldDigest([string] $Path) {
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}
function Expand-FieldInput([string] $Path, [string] $Pin, [string] $Destination) {
    if ((Get-FieldDigest $Path) -ne $Pin) { throw "Wrong input digest for $Path" }
    Expand-Archive -LiteralPath $Path -DestinationPath $Destination -ErrorAction Stop
}
function Write-FieldEvent([hashtable] $Data) {
    $Data.utc = [DateTime]::UtcNow.ToString('o')
    $Data.elapsedMs = $timer.ElapsedMilliseconds
    [IO.File]::AppendAllText($journal, (ConvertTo-Json -InputObject $Data -Compress -Depth 6) + [Environment]::NewLine)
}
function Test-FieldLinks {
    try {
        $links = @([Net.NetworkInformation.NetworkInterface]::GetAllNetworkInterfaces() |
            Where-Object { $_.NetworkInterfaceType -ne 'Loopback' })
        $up = @($links | Where-Object { $_.OperationalStatus -eq 'Up' }).Count
        Write-FieldEvent @{event='links'; total=$links.Count; up=$up}
        return ($up -eq 0)
    } catch {
        Write-FieldEvent @{event='sampleError'}
        return $false
    }
}
function Invoke-FieldTool([string] $Step, [string[]] $Arguments) {
    $argv = @('-I','-B','-S','-X','utf8') + $Arguments
    $command = ($argv | ForEach-Object { '"' + $_ + '"' }) -join ' '
    Write-FieldEvent @{event='begin'; step=$Step; argv=$argv}
    if ($Live -and !(Test-FieldLinks)) { throw 'Offline sample unavailable or an interface is up.' }
    $child = Start-Process -FilePath $python -ArgumentList $command -WorkingDirectory $base -PassThru -WindowStyle Hidden `
        -RedirectStandardOutput "$base/$Step.stdout" -RedirectStandardError "$base/$Step.stderr"
    $interrupted = $false
    while (!$child.WaitForExit(500)) {
        if ($Live -and !(Test-FieldLinks)) { $interrupted = $true }
    }
    $child.WaitForExit()
    if ($Live -and !(Test-FieldLinks)) { $interrupted = $true }
    Write-FieldEvent @{event='end'; step=$Step; exit=$child.ExitCode; linkWarning=$interrupted}
    if ($child.ExitCode -ne 0 -or $interrupted) { throw "Retain this directory and review $Step logs and link samples." }
}
$timer = [Diagnostics.Stopwatch]::StartNew()
$journal = "$base/events.jsonl"
New-Item -ItemType Directory -Path $base | Out-Null
Write-FieldEvent @{event='start'; task=$Task; live=[bool]$Live; tool=(Get-FieldDigest $PSCommandPath)}
$clear = Test-FieldLinks
if ($Live -and !$clear) { throw 'An adapter is up or unreadable. No player started. Never disconnect a remote session.' }
$payload = "$base/input"
if ($Task -eq 'First') {
    Expand-FieldInput "$PSScriptRoot/PLFIRST-03.zip" '61be0aa3df604ceb240cc5900cae826113a10974908b12bad6b5b694d38102e1' $payload
    $tool = "$payload/PLFIRST-03/field.py"
    Invoke-FieldTool prepare @($tool,'prepare','--out',"$base/S1")
    if ($Live) {
        Invoke-FieldTool play @("$base/S1/Nova-Offline-S1/verify.py",'--play','--out',"$base/run")
        $pin = Get-FieldDigest "$base/run/offline.json"
        Invoke-FieldTool review @($tool,'review','--run',"$base/run",'--pin',$pin)
    }
} else {
    if (!$Dotnet) { throw 'Specify the trusted x64 dotnet.exe with Microsoft.NETCore.App 10.0.16.' }
    $net = (Get-Item -LiteralPath $Dotnet).FullName
    if ((Split-Path -Leaf $net) -ne 'dotnet.exe') { throw 'Expected dotnet.exe.' }
    Expand-FieldInput "$PSScriptRoot/PLROUND-02-reviewer.zip" '951976331646072dd6957dc054b18e4a72d51172f98f9d425998445d8f20c286' $payload
    Expand-FieldInput "$payload/receipt.zip" '5f23922d58d78c472f980d687b695c1a00057b42fac3002c3519bb0b07bbd029' "$payload/receipt"
    $tool = "$payload/receipt/tests/play/desktop/receipt/receipt.py"
    $source = @('--release',"$payload/release01",'--pins',"$payload/release01.json")
    Invoke-FieldTool verify (@($tool,'verify') + $source)
    Invoke-FieldTool prepare (@($tool,'prepare','--out',"$base/check",'--dotnet',$net) + $source)
    if ($Live) {
        Invoke-FieldTool play (@($tool,'live','--out',"$base/run",'--dotnet',$net,'--exclusive-desktop') + $source)
        $pin = (Get-Content -LiteralPath "$base/play.stdout" -Raw -Encoding UTF8 | ConvertFrom-Json).reviewPin
        if ((Get-FieldDigest "$base/run/review.json") -ne $pin) { throw 'Review pin mismatch.' }
        Invoke-FieldTool review (@($tool,'replay','--review',"$base/run/review.json",'--review-pin',$pin,
                                   '--evidence',"$base/run/evidence") + $source)
    }
}
$clear = Test-FieldLinks
if ($Live -and !$clear) { throw 'Final link sample failed.' }
$result = @{task=$Task; live=[bool]$Live; eventsSha256=(Get-FieldDigest $journal);
            physicalDisconnectionVerified=$false; independentMachineVerified=$false; siteReview='pending'}
if ($Live) { $result.receiptSha256 = $pin }
$summary = Join-Path $base 'summary.json'
[IO.File]::WriteAllText($summary, (ConvertTo-Json -InputObject $result))
Get-Content -LiteralPath $summary
Write-Output "summary.json SHA-256 $(Get-FieldDigest $summary)"
