param([Parameter(Mandatory)][string]$EngineRoot, [string]$BuildDirectory = (Join-Path $env:TEMP 'UEEditorQuickBuild-TraceReader'), [switch]$PrepareOnly)
$ErrorActionPreference = 'Stop'
$BuildDirectory = [IO.Path]::GetFullPath($BuildDirectory)
[void][IO.Directory]::CreateDirectory($BuildDirectory)
$project = Join-Path $BuildDirectory 'QuickBuildTrace.uproject'
if (!(Test-Path -LiteralPath $project)) { [IO.File]::WriteAllText($project, '{"FileVersion":3}') }
# 单独的 Program 工程仅供维护者构建随插件分发的读取器，避免把工具目标加入用户工程。
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'Source') -Destination $BuildDirectory -Recurse -Force
if ($PrepareOnly) { return }
& (Join-Path $EngineRoot 'Engine\Build\BatchFiles\Build.bat') QuickBuildTrace Win64 Development "-Project=$project" -WaitMutex -NoHotReloadFromIDE
if ($LASTEXITCODE) { throw "Trace reader build failed ($LASTEXITCODE)" }
Copy-Item -LiteralPath (Join-Path $BuildDirectory 'Binaries\Win64\QuickBuildTrace.exe') -Destination $PSScriptRoot -Force
