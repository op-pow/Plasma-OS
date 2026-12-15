<#
.SYNOPSIS
Boot PlasmaOS interactively in QEMU + OVMF on Windows.

.DESCRIPTION
Native Windows counterpart of scripts/run-qemu.sh. Works from PowerShell 5.1
or PowerShell 7+.

  .\scripts\run-qemu.ps1                 windowed (gtk)
  .\scripts\run-qemu.ps1 -Nographic      serial only, in this console
  .\scripts\run-qemu.ps1 -DryRun         print what would run, then exit
  .\scripts\run-qemu.ps1 -NoInstall      never run winget
  .\scripts\run-qemu.ps1 -ExtraArgs @("-device","VGA,edid=on,xres=1920,yres=1080")

Missing QEMU is installed with winget when possible. OVMF (firmware) is looked
up in common QEMU/MSYS2 locations, or pass PLASMA_OVMF_CODE / PLASMA_OVMF_VARS
(or drop OVMF_CODE.4m.fd + OVMF_VARS.4m.fd into build\ovmf\).

If build\plasma-esp.img is missing the script asks WSL to run `make esp`.
#>
[CmdletBinding()]
param(
    [switch]$Nographic,
    [switch]$NoInstall,
    [switch]$DryRun,
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$ExtraArgs
)

$ErrorActionPreference = 'Stop'
$Repo = Split-Path -Parent $PSScriptRoot
Set-Location $Repo

function Fail([string]$msg) {
    Write-Host "plasma: $msg" -ForegroundColor Red
    exit 1
}

function Info([string]$msg) {
    Write-Host "plasma: $msg" -ForegroundColor Yellow
}

function Find-Exe([string]$name, [string[]]$candidates) {
    $cmd = Get-Command $name -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    foreach ($c in $candidates) {
        if ($c -and (Test-Path -LiteralPath $c)) { return $c }
    }
    return $null
}

# ---- QEMU ---------------------------------------------------------------
$qemuCandidates = @(
    "$env:ProgramFiles\qemu\qemu-system-x86_64.exe",
    "${env:ProgramFiles(x86)}\qemu\qemu-system-x86_64.exe",
    "$env:LOCALAPPDATA\Microsoft\WinGet\Links\qemu-system-x86_64.exe",
    "$env:USERPROFILE\scoop\shims\qemu-system-x86_64.exe",
    "C:\msys64\mingw64\bin\qemu-system-x86_64.exe",
    "C:\msys64\ucrt64\bin\qemu-system-x86_64.exe"
)
$qemu = $env:PLASMA_QEMU
if (-not $qemu) { $qemu = Find-Exe 'qemu-system-x86_64' $qemuCandidates }

if (-not $qemu) {
    if ($NoInstall) { Fail 'qemu-system-x86_64 not found (install it with: winget install SoftwareFreedomConservancy.QEMU)' }
    $winget = Get-Command winget -ErrorAction SilentlyContinue
    if (-not $winget) {
        Fail 'qemu-system-x86_64 not found and winget is unavailable - install QEMU from https://www.qemu.org/download/#windows'
    }
    Info 'qemu-system-x86_64 not found - installing with winget (SoftwareFreedomConservancy.QEMU)'
    & winget install --id SoftwareFreedomConservancy.QEMU -e `
        --accept-source-agreements --accept-package-agreements
    if ($LASTEXITCODE -ne 0) { Fail "winget failed (exit $LASTEXITCODE)" }
    $env:Path = [Environment]::GetEnvironmentVariable('Path', 'Machine') + ';' +
                [Environment]::GetEnvironmentVariable('Path', 'User')
    $qemu = Find-Exe 'qemu-system-x86_64' $qemuCandidates
    if (-not $qemu) { Fail 'QEMU was installed but qemu-system-x86_64.exe is not on PATH - reopen PowerShell' }
}
Info "qemu: $qemu"

# ---- OVMF firmware ------------------------------------------------------
$qemuDirs = @()
if ($qemu) { $qemuDirs += (Split-Path -Parent $qemu) }
$qemuDirs += @(
    "$env:ProgramFiles\qemu",
    "C:\msys64\mingw64\bin",
    "C:\msys64\ucrt64\bin"
)

function Find-Firmware([string]$envValue, [string[]]$patterns) {
    if ($envValue -and (Test-Path -LiteralPath $envValue)) { return (Resolve-Path -LiteralPath $envValue).Path }
    $dirs = @()
    foreach ($d in $qemuDirs) {
        $dirs += $d
        $dirs += (Join-Path $d 'share')
        $dirs += (Join-Path $d 'share\qemu')
    }
    $dirs += (Join-Path $Repo 'build\ovmf')
    $dirs += (Join-Path $Repo 'build')
    foreach ($pattern in $patterns) {
        foreach ($d in $dirs) {
            if (Test-Path -LiteralPath $d) {
                $hit = Get-ChildItem -LiteralPath $d -Filter $pattern -File -ErrorAction SilentlyContinue |
                    Sort-Object Name | Select-Object -First 1
                if ($hit) { return $hit.FullName }
            }
        }
    }
    return $null
}

$ovmfCode = Find-Firmware $env:PLASMA_OVMF_CODE @(
    'OVMF_CODE.4m.fd', 'OVMF_CODE_4M.fd', 'OVMF_CODE.fd', 'edk2-x86_64-code.fd'
)
$ovmfVars = Find-Firmware $env:PLASMA_OVMF_VARS @(
    'OVMF_VARS.4m.fd', 'OVMF_VARS_4M.fd', 'OVMF_VARS.fd', 'edk2-i386-vars.fd'
)

if (-not $ovmfCode -or -not $ovmfVars) {
    Fail @"
OVMF firmware not found.
  Need two files: OVMF_CODE*.fd and OVMF_VARS*.fd.
  Options:
    1) put them in build\ovmf\ (e.g. build\ovmf\OVMF_CODE.4m.fd, build\ovmf\OVMF_VARS.4m.fd)
    2) set PLASMA_OVMF_CODE and PLASMA_OVMF_VARS
    3) MSYS2: pacman -S mingw-w64-x86_64-edk2-ovmf
    4) Debian/Ubuntu WSL: apt-get install ovmf (then use run-qemu.sh there)
"@
}
Info "ovmf code: $ovmfCode"
Info "ovmf vars: $ovmfVars"

# ---- disk image ---------------------------------------------------------
$espImg  = Join-Path $Repo 'build\plasma-esp.img'
$dataImg = Join-Path $Repo 'build\data.img'

function Invoke-WslMake {
    $wsl = Get-Command wsl -ErrorAction SilentlyContinue
    if (-not $wsl) { return $false }
    $wslRepo = (& wsl wslpath -a ($Repo -replace '\\', '/') 2>$null)
    if ($LASTEXITCODE -ne 0 -or -not $wslRepo) { return $false }
    Info "build\plasma-esp.img missing - running 'make esp' in WSL"
    & wsl -e bash -lc "cd '$wslRepo' && make esp"
    return (Test-Path -LiteralPath $espImg)
}

if (-not (Test-Path -LiteralPath $espImg)) {
    if ($DryRun) {
        Info "build\plasma-esp.img missing (DryRun: would try WSL 'make esp')"
    } elseif (-not (Invoke-WslMake)) {
        Fail "build\plasma-esp.img missing - run 'make esp' on Linux/WSL (or copy the file in)"
    }
}

$varsOut = Join-Path $Repo 'build\OVMF_VARS_win.fd'
if (-not $DryRun) {
    New-Item -ItemType Directory -Force -Path (Join-Path $Repo 'build') | Out-Null
    Copy-Item -LiteralPath $ovmfVars -Destination $varsOut -Force
}

# ---- acceleration -------------------------------------------------------
$accel = @()
$accelHelp = (& $qemu -accel help 2>$null) -join "`n"
if ($accelHelp -match 'whpx') { $accel = @('-accel', 'whpx') }
elseif ($accelHelp -match 'haxm') { $accel = @('-accel', 'hax') }
Info ("accel: " + $(if ($accel.Count) { $accel[1] } else { 'tcg' }))

# ---- command line -------------------------------------------------------
function Q([string]$p) { return ($p -replace '\\', '/') }

$qemuArgs = @('-machine', 'q35')
$qemuArgs += $accel
$qemuArgs += @('-smp', '4', '-m', '512')
$qemuArgs += @('-drive', "if=pflash,format=raw,readonly=on,file=$(Q $ovmfCode)")
$qemuArgs += @('-drive', "if=pflash,format=raw,file=$(Q $varsOut)")
$qemuArgs += @('-drive', "format=raw,file=$(Q $espImg)")
if (Test-Path -LiteralPath $dataImg) {
    $qemuArgs += @('-drive', "format=raw,file=$(Q $dataImg),if=ide,index=1")
}
$qemuArgs += @('-device', 'virtio-tablet-pci')
$qemuArgs += @('-netdev', 'user,id=n0', '-device', 'e1000,netdev=n0', '-vga', 'std')
if ($Nographic) { $qemuArgs += '-nographic' }
else { $qemuArgs += @('-display', 'gtk') }
if ($ExtraArgs) { $qemuArgs += $ExtraArgs }

if ($DryRun) {
    Info "would run: `"$qemu`" $($qemuArgs -join ' ')"
    exit 0
}

Info "booting PlasmaOS (type 'boot' at the UEFI shell prompt)"
& $qemu @qemuArgs
exit $LASTEXITCODE
