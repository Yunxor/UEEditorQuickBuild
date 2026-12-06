function Get-QBEnvironment {
    param([Parameter(Mandatory)][string]$ProjectFile)

    $project = Get-Item -LiteralPath $ProjectFile -ErrorAction Stop
    $association = [string](([IO.File]::ReadAllText($project.FullName) | ConvertFrom-Json).EngineAssociation)
    $engineRoot = $null
    if ($association) {
        $builds = Get-ItemProperty -LiteralPath 'HKCU:\Software\Epic Games\Unreal Engine\Builds' -ErrorAction SilentlyContinue
        if ($builds -and $builds.PSObject.Properties[$association]) { $engineRoot = $builds.PSObject.Properties[$association].Value }
        if (-not $engineRoot) {
            foreach ($prefix in 'HKLM:\SOFTWARE\EpicGames\Unreal Engine', 'HKLM:\SOFTWARE\WOW6432Node\EpicGames\Unreal Engine') {
                $install = Get-ItemProperty -LiteralPath (Join-Path $prefix $association) -ErrorAction SilentlyContinue
                if ($install -and $install.InstalledDirectory) { $engineRoot = $install.InstalledDirectory; break }
            }
        }
    } else {
        # 与引擎源码位于同一目录树的工程可以没有 EngineAssociation。
        for ($dir = $project.Directory; $dir; $dir = $dir.Parent) {
            if ([IO.File]::Exists((Join-Path $dir.FullName 'Engine\Build\BatchFiles\Build.bat'))) { $engineRoot = $dir.FullName; break }
        }
    }
    if (-not $engineRoot) { throw "无法解析工程关联的引擎「$association」，请检查 .uproject 的引擎关联。" }
    $engineRoot = (Get-Item -LiteralPath $engineRoot -ErrorAction Stop).FullName
    $engine = Join-Path $engineRoot 'Engine'
    $ubt = Join-Path $engine 'Binaries\DotNET\UnrealBuildTool\UnrealBuildTool.dll'
    $buildBat = Join-Path $engine 'Build\BatchFiles\Build.bat'
    if (-not [IO.File]::Exists($ubt) -or -not [IO.File]::Exists($buildBat)) { throw "关联引擎缺少构建工具：$engineRoot" }
    $runtime = [IO.File]::ReadAllText([IO.Path]::ChangeExtension($ubt, 'runtimeconfig.json')) | ConvertFrom-Json
    $version = $runtime.runtimeOptions.tfm -replace '^net', ''
    $arch = if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64' -or [Environment]::GetEnvironmentVariable('ProgramFiles(Arm)')) { 'win-arm64' } else { 'win-x64' }
    $sdks = Get-ChildItem -LiteralPath (Join-Path $engine 'Binaries\ThirdParty\DotNet') -Directory |
        Where-Object { $_.Name -eq $version -or $_.Name.StartsWith("$version.") } | Sort-Object { [version]$_.Name } -Descending
    $dotnet = $sdks | ForEach-Object { Join-Path $_.FullName "$arch\dotnet.exe" } | Where-Object { [IO.File]::Exists($_) } | Select-Object -First 1
    if (-not $dotnet) { throw "引擎缺少 UBT 所需的 .NET $version ($arch)。" }
    [pscustomobject]@{ ProjectDir = $project.DirectoryName; ProjectFile = $project.FullName; EngineRoot = $engineRoot; BuildBat = $buildBat
        DotNet = $dotnet; Ubt = $ubt; DataDir = (Join-Path $project.DirectoryName 'Saved\UEEditorQuickBuild'); Cache = @{} }
}

function Invoke-QBUbt {
    param($Environment, [string[]]$Arguments, [switch]$Asynchronous)

    [void][IO.Directory]::CreateDirectory($Environment.DataDir)
    $info = New-Object Diagnostics.ProcessStartInfo
    $info.FileName = $Environment.DotNet
    $info.WorkingDirectory = Join-Path $Environment.EngineRoot 'Engine\Source'
    # 直接启动随引擎分发的 .NET，参数不经 cmd.exe 展开；路径和每个开关均作为一个 argv 传递。
    $info.Arguments = (@($Environment.Ubt) + $Arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = -not $Asynchronous
    $info.RedirectStandardError = -not $Asynchronous
    if (-not $Asynchronous) {
        $info.StandardOutputEncoding = [Text.Encoding]::UTF8
        $info.StandardErrorEncoding = [Text.Encoding]::UTF8
    }
    $info.EnvironmentVariables['DOTNET_ROOT'] = [IO.Path]::GetDirectoryName($Environment.DotNet)
    $info.EnvironmentVariables['DOTNET_MULTILEVEL_LOOKUP'] = '0'
    $info.EnvironmentVariables['PATH'] = $info.EnvironmentVariables['DOTNET_ROOT'] + ';' + $info.EnvironmentVariables['PATH']

    # UBT 在等待自身互斥锁前便会创建 Trace 和日志。串行化启动检查，避免两个启动器同时轮换同一个文件。
    $gateName = 'Local\UEEditorQuickBuild-' + $Environment.EngineRoot.ToUpperInvariant().Replace('\', '_').Replace(':', '_')
    $gate = New-Object Threading.Mutex($false, $gateName)
    try {
        try { $ownsGate = $gate.WaitOne(0) } catch [Threading.AbandonedMutexException] { $ownsGate = $true }
        if (-not $ownsGate) { throw '另一个启动器正在使用该引擎的构建工具，请稍后重试。' }
        try {
            $others = Get-CimInstance Win32_Process -Filter "Name='dotnet.exe' OR Name='UnrealBuildTool.exe'" -ErrorAction Stop
            foreach ($other in $others) {
                $enginePrefix = $Environment.EngineRoot + '\'
                $sameHost = $other.ExecutablePath -and $other.ExecutablePath.StartsWith($enginePrefix, [StringComparison]::OrdinalIgnoreCase)
                $sameDll = $other.CommandLine -and $other.CommandLine.IndexOf($Environment.Ubt, [StringComparison]::OrdinalIgnoreCase) -ge 0
                if ($sameDll -or ($sameHost -and ($other.Name -eq 'UnrealBuildTool.exe' -or $other.CommandLine -match 'UnrealBuildTool\.dll'))) {
                    throw "该引擎正在运行 UBT（PID $($other.ProcessId)），请待当前任务结束后重试。"
                }
            }
            $process = [Diagnostics.Process]::Start($info)
        } finally { $gate.ReleaseMutex() }
    } finally { $gate.Dispose() }
    if ($Asynchronous) { return $process }
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        $process.WaitForExit()
        $lines = @($stdout.Result -split '\r?\n')
        if ($process.ExitCode -ne 0) {
            $detail = (@($lines + @($stderr.Result) | Where-Object { $_ } | Select-Object -Last 12)) -join [Environment]::NewLine
            throw "UBT 查询失败（退出码 $($process.ExitCode)）。$([Environment]::NewLine)$detail"
        }
        $lines
    } finally { $process.Dispose() }
}

function Get-QBTargets {
    param([Parameter(Mandatory)]$Environment)

    if ($Environment.Cache.ContainsKey('Targets')) { return $Environment.Cache['Targets'] }
    $queryDir = Join-Path $Environment.DataDir 'Query'
    $lines = Invoke-QBUbt $Environment @('-Mode=Query', '-Query=AvailableTargets', '-LoadTargets', '-IncludeEngineSource=false',
        "-Project=$($Environment.ProjectFile)", "-LogDirectory=$queryDir")
    $payload = $lines | Where-Object { $_.StartsWith('{"targets":') } | Select-Object -Last 1
    if (-not $payload) { throw 'UBT 未返回工程目标信息。' }
    $targets = ($payload | ConvertFrom-Json).targets
    $sdkLines = Invoke-QBUbt $Environment @('-Mode=ValidatePlatforms', '-AllPlatforms')
    $localPlatforms = @(foreach ($line in $sdkLines) {
        # Apple 平台可由远程 Mac 构建，Windows 上的 SDK 验证仍可能为 VALID，此处只提供本机构建。
        if ($line -match '^##PlatformValidate:\s+(\w+)\s+VALID\b' -and $Matches[1] -notin @('Mac', 'IOS', 'TVOS', 'VisionOS')) { $Matches[1] }
    })
    $installedCombinations = $null
    if ([IO.File]::Exists((Join-Path $Environment.EngineRoot 'Engine\Build\InstalledBuild.txt'))) {
        # Query 的 LoadTargets 返回 TargetRules 支持的组合；Launcher 安装版还受随引擎分发的预编译目标清单约束。
        $baseIni = [IO.File]::ReadAllText((Join-Path $Environment.EngineRoot 'Engine\Config\BaseEngine.ini'))
        $section = [regex]::Match($baseIni, '(?ims)^\[InstalledPlatforms\][^\n]*\n(.*?)(?=^\[|\z)').Groups[1].Value
        if ($section -match '(?im)^\s*HasInstalledPlatformInfo\s*=\s*(true|1)\s*$') {
            $installedCombinations = @{}
            foreach ($line in ($section -split '\r?\n')) {
                if ($line -notmatch '^\s*\+?InstalledPlatformConfigurations\s*=') { continue }
                $fields = @{}
                foreach ($field in [regex]::Matches($line, '(\w+)\s*=\s*(?:"([^"]*)"|([\w.-]+))')) {
                    $fields[$field.Groups[1].Value] = $field.Groups[2].Value + $field.Groups[3].Value
                }
                if ($fields.ProjectType -and $fields.ProjectType -notin 'Any', 'Code') { continue }
                if ($fields.RequiredFile -and -not [IO.File]::Exists((Join-Path $Environment.EngineRoot $fields.RequiredFile))) { continue }
                $type = if ($fields.PlatformType) { $fields.PlatformType } else { 'Game' }
                $installedCombinations["$type/$($fields.PlatformName)/$($fields.Configuration)"] = $true
            }
        }
    }
    $result = @(foreach ($entry in $targets.PSObject.Properties) {
        $rules = $entry.Value
        if (-not $rules.projectPath -or [IO.Path]::GetFullPath($rules.projectPath) -ne $Environment.ProjectFile) { continue }
        $byPlatform = @{}
        $byConfig = @{}
        foreach ($platform in $rules.platforms) {
            if ($platform -notin $localPlatforms) { continue }
            foreach ($config in $rules.configurations) {
                if ($null -ne $installedCombinations -and !$installedCombinations.ContainsKey("$($rules.targetType)/$platform/$config")) { continue }
                $byPlatform[$platform] = @($byPlatform[$platform] | Where-Object { $_ }) + $config
                $byConfig[$config] = @($byConfig[$config] | Where-Object { $_ }) + $platform
            }
        }
        [pscustomobject]@{ Name = $entry.Name; Type = $rules.targetType; Configurations = @($rules.configurations | Where-Object { $byConfig.ContainsKey($_) })
            Platforms = @($rules.platforms | Where-Object { $byPlatform.ContainsKey($_) }); DeclaredPlatforms = @($rules.platforms)
            ConfigurationsByPlatform = $byPlatform; PlatformsByConfiguration = $byConfig }
    })
    if (-not $result.Count) { throw 'UBT 没有发现属于本工程的构建目标，请检查 Source 下的 Target.cs。' }
    $Environment.Cache['Targets'] = $result
    $result
}

function Start-QBBuild {
    param([Parameter(Mandatory)]$Environment, [Parameter(Mandatory)][string]$Target, [Parameter(Mandatory)][string]$Platform,
        [Parameter(Mandatory)][string]$Configuration, [string]$LogFile)

    $rules = Get-QBTargets $Environment | Where-Object { $_.Name -eq $Target } | Select-Object -First 1
    if (-not $rules -or $Configuration -notin $rules.ConfigurationsByPlatform[$Platform]) { throw "当前工程不支持本机构建组合 $Target / $Platform / $Configuration。" }
    if (-not $LogFile) {
        $LogFile = Join-Path $Environment.DataDir ('Logs\{0}-{1}-{2}.log' -f (Get-Date -Format 'yyyyMMdd-HHmmss'), $Target, [Guid]::NewGuid().ToString('N'))
    }
    if (-not [IO.Path]::IsPathRooted($LogFile)) { throw '请传入绝对路径作为编译日志。' }
    $LogFile = [IO.Path]::GetFullPath($LogFile)
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($LogFile))
    $process = Invoke-QBUbt $Environment @($Target, $Platform, $Configuration, "-Project=$($Environment.ProjectFile)", '-NoHotReloadFromIDE', '-WaitMutex', "-log=$LogFile") -Asynchronous
    $process | Add-Member -MemberType NoteProperty -Name LogFile -Value $LogFile
    $process
}

function Get-QBEditorExecutable {
    param([Parameter(Mandatory)]$Environment, [Parameter(Mandatory)][string]$Target, [Parameter(Mandatory)][string]$Platform,
        [Parameter(Mandatory)][string]$Configuration)

    $directory = Join-Path $Environment.ProjectDir "Binaries\$Platform"
    $receipts = Get-ChildItem -LiteralPath $directory -File -Filter "$Target*.target" -ErrorAction SilentlyContinue
    foreach ($receipt in ($receipts | Sort-Object { $_.Name.Length })) {
        $data = [IO.File]::ReadAllText($receipt.FullName) | ConvertFrom-Json
        if ($data.TargetName -ne $Target -or $data.Platform -ne $Platform -or $data.Configuration -ne $Configuration -or $data.TargetType -ne 'Editor') { continue }
        $launch = $data.Launch.Replace('$(EngineDir)', (Join-Path $Environment.EngineRoot 'Engine')).Replace('$(ProjectDir)', $Environment.ProjectDir)
        if (-not [IO.Path]::IsPathRooted($launch)) { $launch = Join-Path $receipt.DirectoryName $launch }
        if ([IO.File]::Exists($launch)) { return [IO.Path]::GetFullPath($launch) }
        throw "构建收据指定的编辑器不存在，请先编译 $Target / $Platform / $Configuration：$launch"
    }
    throw "未找到 $Target / $Platform / $Configuration 的编辑器构建收据，请先编译此目标。"
}

function Get-QBModuleReferences {
    param([Parameter(Mandatory)]$Environment, [Parameter(Mandatory)][string]$Target, [Parameter(Mandatory)][string]$Platform,
        [Parameter(Mandatory)][string]$Configuration)

    $key = "$Target/$Platform/$Configuration"
    $queryDir = Join-Path $Environment.DataDir 'Query'
    # UBT 跟踪规则和构建输入的变更，由它复用仍有效的查询缓存。
    $lines = Invoke-QBUbt $Environment @('-Mode=Query', '-Query=TargetModuleReferences', "-Target=$Target", "-Configuration=$Configuration",
        "-Platform=$Platform", "-Project=$($Environment.ProjectFile)", "-LogDirectory=$queryDir")
    $payload = $lines | Where-Object { $_.StartsWith('{"modules":') } | Select-Object -Last 1
    if (-not $payload) { throw "UBT 未返回 $key 的模块依赖信息，请检查 $queryDir。" }
    $modules = ($payload | ConvertFrom-Json).modules
    $graph = @{}
    foreach ($entry in $modules.PSObject.Properties) {
        $module = $entry.Value
        # 仅这三类链接关系要求依赖模块存在；头文件路径和可选动态加载不属于同一约束。
        $graph[$entry.Name] = [string[]]@($module.public + $module.private + $module.circular | Select-Object -Unique)
    }
    $graph
}
