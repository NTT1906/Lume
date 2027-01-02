[CmdletBinding()]
param(
    [Parameter(Position = 0)]
    [ValidateSet("scan", "fix")]
    [string]$Mode = "scan",

    [Parameter(Position = 1, ValueFromRemainingArguments = $true)]
    [string[]]$Files = @()
)

$ErrorActionPreference = "Stop"

$extensions = @(".c", ".cc", ".cxx", ".cpp", ".h", ".hpp")

function Resolve-ClangFormat {
    if ($env:CLANG_FORMAT -and (Test-Path -LiteralPath $env:CLANG_FORMAT)) {
        return $env:CLANG_FORMAT
    }

    $command = Get-Command clang-format -ErrorAction SilentlyContinue
    if ($null -ne $command) {
        return $command.Source
    }

    try {
        $python = Get-Command python -ErrorAction SilentlyContinue
        if ($null -ne $python) {
            $scriptsPath = & $python.Source -c "import sysconfig; print(sysconfig.get_path('scripts'))"
            if ($LASTEXITCODE -eq 0 -and $scriptsPath) {
                $candidate = Join-Path $scriptsPath.Trim() "clang-format.exe"
                if (Test-Path -LiteralPath $candidate) {
                    return $candidate
                }
            }
        }
    } catch {
        # Fall through to the error below.
    }

    throw "clang-format was not found. Install clang-format 21.1.0 (python -m pip install clang-format==21.1.0) or set CLANG_FORMAT."
}

$clangFormat = Resolve-ClangFormat
$repoRoot = (& git rev-parse --show-toplevel).Trim()
if ($LASTEXITCODE -ne 0 -or -not $repoRoot) {
    throw "This script must be run inside the git repository."
}

Push-Location $repoRoot
try {
    if ($Files.Count -gt 0) {
        $targetFiles = @(
            $Files | ForEach-Object {
                $resolved = Resolve-Path -LiteralPath $_ -ErrorAction Stop
                $resolved.Path.Substring($repoRoot.Length).TrimStart('\', '/')
            } | Where-Object {
                $extensions -contains [IO.Path]::GetExtension($_).ToLowerInvariant()
            }
        )
    } else {
        $targetFiles = @(
            & git ls-files src tools |
                Where-Object { $extensions -contains [IO.Path]::GetExtension($_).ToLowerInvariant() }
        )
    }

    if (-not $targetFiles) {
        Write-Host "No C/C++ source files to process."
        exit 0
    }

    $modeLabel = if ($Mode -eq "fix") { "Formatting" } else { "Checking clang-format on" }
    Write-Host "${modeLabel} $($targetFiles.Count) file(s)..."

    $violations = @()
    $failed = $false

    foreach ($file in $targetFiles) {
        if (-not (Test-Path -LiteralPath $file)) {
            continue
        }

        if ($Mode -eq "fix") {
            & $clangFormat -i $file
            if ($LASTEXITCODE -ne 0) {
                Write-Host "Failed to format $file" -ForegroundColor Red
                $failed = $true
            }
            continue
        }

        & $clangFormat --dry-run --Werror $file
        if ($LASTEXITCODE -ne 0) {
            $violations += $file
            $failed = $true
        }
    }

    if ($Mode -eq "fix") {
        if ($failed) {
            exit 1
        }
        Write-Host "clang-format fix complete." -ForegroundColor Green
        exit 0
    }

    if ($violations.Count -gt 0) {
        Write-Host ""
        Write-Host "$($violations.Count) file(s) need formatting:" -ForegroundColor Yellow
        $violations | ForEach-Object { Write-Host "  $_" }
        Write-Host ""
        Write-Host "Run '.\tools\format.ps1 fix' to format them."
        exit 1
    }

    Write-Host "All files are clang-format clean." -ForegroundColor Green
    exit 0
} finally {
    Pop-Location
}
