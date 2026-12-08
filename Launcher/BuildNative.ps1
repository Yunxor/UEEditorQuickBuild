$ErrorActionPreference = 'Stop'
$vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
if (![IO.File]::Exists($vswhere)) { throw '从源码构建启动器需要 Visual Studio 2022 的桌面 C++ 工具和 Windows SDK。' }
$builder = & $vswhere -latest -products '*' -requires Microsoft.Component.MSBuild Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'MSBuild\**\Bin\MSBuild.exe' |
    Select-Object -First 1
if (!$builder) { throw '找不到带 MSVC 的 MSBuild，请安装 Visual Studio 桌面 C++ 工具。' }
& $builder (Join-Path $PSScriptRoot 'Native\UEEditorQuickBuild.vcxproj') /nologo /m /v:minimal /p:Configuration=Release /p:Platform=x64
if ($LASTEXITCODE -ne 0) { throw "启动器编译失败（退出码 $LASTEXITCODE）。" }
