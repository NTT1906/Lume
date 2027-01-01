param(
    [ValidateSet("Debug", "Release", "RelWithDebInfo", "Nightly")]
    [string]$Config = "Debug",
    [string]$BuildDir = "",
    [switch]$Clean,
    [switch]$Inject,
    [switch]$Eject
)

$ErrorActionPreference = "Stop"

if (-not $BuildDir) {
    $BuildDir = "cmake-build-$($Config.ToLower())"
}

$ctlExe = Join-Path $PSScriptRoot "tools\lume_ctl.exe"

if ($Eject -and -not $Inject) {
    if (-not (Test-Path $ctlExe)) {
        throw "Missing $ctlExe"
    }
    & $ctlExe eject lume
    exit $LASTEXITCODE
}

function Initialize-MsvcEnv {
    if (Get-Command cl.exe -ErrorAction SilentlyContinue) {
        return
    }

    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vcvars = $null

    if (Test-Path $vswhere) {
        $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($vsPath) {
            $candidate = Join-Path $vsPath "VC\Auxiliary\Build\vcvars64.bat"
            if (Test-Path $candidate) {
                $vcvars = $candidate
            }
        }
    }

    if (-not $vcvars) {
        $fallback = "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
        if (Test-Path $fallback) {
            $vcvars = $fallback
        }
    }

    if (-not $vcvars) {
        throw "Could not find vcvars64.bat. Run from a Visual Studio Developer PowerShell or install MSVC x64 build tools."
    }

    Write-Host "Initializing MSVC x64 environment from $vcvars..." -ForegroundColor Cyan
    $envLines = cmd /c "`"$vcvars`" >nul && set"
    foreach ($line in $envLines) {
        if ($line -match "^([^=]+)=(.*)$") {
            [System.Environment]::SetEnvironmentVariable($matches[1], $matches[2], "Process")
        }
    }
}

Initialize-MsvcEnv

if ($Clean -and (Test-Path $BuildDir)) {
    Write-Host "Cleaning $BuildDir..." -ForegroundColor Yellow
    Remove-Item -Recurse -Force $BuildDir
}

if (-not (Test-Path (Join-Path $BuildDir "CMakeCache.txt"))) {
    Write-Host "Configuring CMake ($Config) in $BuildDir..." -ForegroundColor Cyan
    cmake -B $BuildDir -G Ninja `
        -DCMAKE_BUILD_TYPE="$Config" `
        -DCMAKE_C_COMPILER=cl.exe `
        -DCMAKE_CXX_COMPILER=cl.exe
    if ($LASTEXITCODE -ne 0) {
        exit $LASTEXITCODE
    }
}

Write-Host "Building $Config in $BuildDir..." -ForegroundColor Cyan
cmake --build $BuildDir --parallel
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}

$baseName = switch ($Config) {
    "Debug" { "LumeDebug" }
    "Nightly" { "LumeNightly" }
    default { "Lume" }
}
$dllPath = Join-Path $BuildDir "$baseName.dll"

# Stage a timestamped clone (without copying .pdb) so injecting never locks build outputs.
$stageDir = Join-Path $BuildDir "stage"
New-Item -ItemType Directory -Path $stageDir -Force | Out-Null

Get-ChildItem -Path $stageDir -Filter "$baseName*.dll" -ErrorAction SilentlyContinue | ForEach-Object {
    try {
        Remove-Item $_.FullName -Force -ErrorAction Stop
    } catch {
        # Leave older still-loaded clones in place; a new timestamped clone is used below.
    }
}

$stamp = Get-Date -Format "yyyyMMdd_HHmmss"
$stagedDll = Join-Path $stageDir "${baseName}_${stamp}.dll"
Copy-Item -Path $dllPath -Destination $stagedDll -Force

Write-Host "Build succeeded: $dllPath" -ForegroundColor Green
Write-Host "Staged clone:    $stagedDll" -ForegroundColor Green

if ($Inject) {
    if (-not (Test-Path $ctlExe)) {
        throw "Missing $ctlExe"
    }
    $mc = Get-Process -Name "Minecraft.Windows" -ErrorAction SilentlyContinue
    if (-not $mc) {
        Write-Host "Minecraft is not running. Launching minecraft:// ..." -ForegroundColor Cyan
        Start-Process "minecraft://"
        $deadline = (Get-Date).AddSeconds(30)
        do {
            Start-Sleep -Milliseconds 500
            $mc = Get-Process -Name "Minecraft.Windows" -ErrorAction SilentlyContinue
        } while (-not $mc -and (Get-Date) -lt $deadline)
        if (-not $mc) {
            throw "Timed out waiting for Minecraft.Windows.exe to start."
        }
        Start-Sleep -Seconds 2
    } else {
        & $ctlExe eject lume
    }
    & $ctlExe inject $stagedDll
    exit $LASTEXITCODE
}
