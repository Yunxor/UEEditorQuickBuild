param([Parameter(Mandatory)][string]$ProjectFile, [string]$EditorPluginArgument, [string]$DisablePluginsFile)

$ErrorActionPreference = 'Stop'
# 兼容先前生成的工程启动脚本。直接启动 GUI 进程，PowerShell 随即退出。
$launcher = Join-Path $PSScriptRoot 'Win64\UEEditorQuickBuild.exe'
if (![IO.File]::Exists($launcher)) { & ([Management.Automation.WildcardPattern]::Escape((Join-Path $PSScriptRoot 'BuildNative.ps1'))) }
$project = (Get-Item -LiteralPath $ProjectFile).FullName
$arguments = '--project "' + $project + '"'
if (!$EditorPluginArgument -and $DisablePluginsFile) { $EditorPluginArgument = '-DisablePlugins=' + $DisablePluginsFile }
if ($EditorPluginArgument) { $arguments += ' "' + $EditorPluginArgument + '"' }
Start-Process -FilePath $launcher -ArgumentList $arguments
