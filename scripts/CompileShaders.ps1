param(
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Debug",
    [string]$OutputDir = "",
    [string]$GlslcPath = ""
)

$SourceDir = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot "..\Chimera\shaders"))
if ([string]::IsNullOrWhiteSpace($OutputDir))
{
    $OutputDir = Join-Path $PSScriptRoot "..\build\Sandbox\$Configuration\shaders"
}
$OutputDir = [System.IO.Path]::GetFullPath($OutputDir)
$BackendDir = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot "..\Chimera\src\Renderer\Backend"))

if ([string]::IsNullOrWhiteSpace($GlslcPath))
{
    $GlslcCommand = Get-Command glslc -ErrorAction SilentlyContinue
    if ($GlslcCommand)
    {
        $GlslcPath = $GlslcCommand.Source
    }
    elseif (-not [string]::IsNullOrWhiteSpace($env:VULKAN_SDK))
    {
        $GlslcPath = Join-Path $env:VULKAN_SDK "Bin\glslc.exe"
    }
}

if ([string]::IsNullOrWhiteSpace($GlslcPath) -or
    -not (Test-Path -LiteralPath $GlslcPath))
{
    Write-Host "glslc not found. Add it to PATH, set VULKAN_SDK, or pass -GlslcPath." -ForegroundColor Red
    exit 1
}

if (-not (Test-Path $SourceDir))
{
    Write-Host "Source directory not found: $SourceDir" -ForegroundColor Red
    exit 1
}

$ShaderExtensions = @("*.vert", "*.frag", "*.comp", "*.rgen", "*.rmiss", "*.rchit", "*.rahit", "*.rcall", "*.rahit", "*.rint")
$ShaderFiles = Get-ChildItem -Path $SourceDir -Recurse -Include $ShaderExtensions

Write-Host "Found $($ShaderFiles.Count) shaders. Compiling into $OutputDir" -ForegroundColor Cyan

foreach ($File in $ShaderFiles)
{
    $RelativePath = $File.FullName.Replace($SourceDir + "\", "")
    $OutputFile = Join-Path $OutputDir ($RelativePath + ".spv")
    $OutputSubDir = Split-Path $OutputFile -Parent

    if (-not (Test-Path $OutputSubDir))
    {
        New-Item -ItemType Directory -Path $OutputSubDir -Force | Out-Null
    }

    Write-Host "Compiling: $RelativePath..."
    
    $Params = @(
        $File.FullName,
        "--target-env=vulkan1.3",
        "-I", "$BackendDir",
        "-I", "$SourceDir/common",
        "-I", "$SourceDir",
        "-o", $OutputFile
    )

    & $GlslcPath @Params

    if ($LASTEXITCODE -ne 0)
    {
        Write-Host "FATAL ERROR compiling $RelativePath" -ForegroundColor Red
        exit 1
    }
}

Write-Host "Shader compilation successful!" -ForegroundColor Green
