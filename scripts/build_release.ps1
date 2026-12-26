# Builds and packages portable Release builds for both main (D:\Code\viewexer)
# and mod (D:\Code\viewexer-mod) into D:\Code\viewexer\out\release-{main,mod}\.
param(
    [string]$MainDir = "D:\Code\viewexer",
    [string]$ModDir  = "D:\Code\viewexer-mod",
    [string]$OutRoot = "D:\Code\viewexer\out"
)

$ErrorActionPreference = "Stop"
$vcvars = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"

function Build-Worktree {
    param(
        [string]$Label,
        [string]$RepoDir,
        [string]$OutDir
    )

    if (-not (Test-Path $RepoDir)) {
        Write-Warning "Skipping $Label (not found: $RepoDir)"
        return
    }

    Write-Host "`n=== Building $Label ($RepoDir) ===" -ForegroundColor Cyan

    # 1. Build Rust image-png C-API crate if present
    $pngManifest = Join-Path $RepoDir "crates\png_capi\Cargo.toml"
    if (Test-Path $pngManifest) {
        cargo build --manifest-path $pngManifest --release
        if ($LASTEXITCODE -ne 0) { throw "cargo build png_capi failed for $Label" }
    }

    # 2. Build resvg C-API if missing
    $resvgDll = Join-Path $RepoDir "third_party\resvg\target\release\resvg.dll"
    $resvgManifest = Join-Path $RepoDir "third_party\resvg\crates\c-api\Cargo.toml"
    if ((-not (Test-Path $resvgDll)) -and (Test-Path $resvgManifest)) {
        cargo build --manifest-path $resvgManifest --release
        if ($LASTEXITCODE -ne 0) { throw "cargo build resvg failed for $Label" }
    }

    # 3. Configure & build Release viewexer.exe via MSVC + Ninja
    Push-Location $RepoDir
    try {
        $cmd = """$vcvars"" && cmake --preset win-msvc-release && cmake --build --preset release --target viewexer"
        & cmd /c $cmd
        if ($LASTEXITCODE -ne 0) { throw "CMake Release build failed for $Label" }
    } finally {
        Pop-Location
    }

    # 4. Package portable folder (viewexer.exe + runtime DLLs only)
    $buildDir = Join-Path $RepoDir "build\release"
    if (Test-Path $OutDir) { Remove-Item $OutDir -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

    Copy-Item (Join-Path $buildDir "viewexer.exe") $OutDir -Force
    Copy-Item (Join-Path $buildDir "*.dll") $OutDir -Force

    $exePath = Join-Path $OutDir "viewexer.exe"
    $ver = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($exePath)
    $dllCount = (Get-ChildItem $OutDir -Filter "*.dll").Count
    Write-Host ("Packaged {0}: {1} ({2} DLLs) | FileDescription='{3}' ProductName='{4}' Version={5}" -f `
        $Label, $exePath, $dllCount, $ver.FileDescription, $ver.ProductName, $ver.FileVersion) -ForegroundColor Green
}

Build-Worktree -Label "main" -RepoDir $MainDir -OutDir (Join-Path $OutRoot "release-main")
Build-Worktree -Label "mod"  -RepoDir $ModDir  -OutDir (Join-Path $OutRoot "release-mod")
