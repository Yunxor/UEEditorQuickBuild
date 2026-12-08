# 岗位文件和启动用的扩展描述符均保存到当前项目的 Saved 目录。

function Get-QBProfileHash([string]$Value) {
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        return [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($Value))).Replace('-', '').ToLowerInvariant()
    } finally {
        $sha.Dispose()
    }
}

function Write-QBProfileFile([string]$Path, [string]$Contents) {
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Path))
    if ([IO.File]::Exists($Path) -and [string]::Equals([IO.File]::ReadAllText($Path), $Contents, [StringComparison]::Ordinal)) { return }
    $pending = "$Path.$([Guid]::NewGuid().ToString('N')).tmp"
    [IO.File]::WriteAllText($pending, $Contents, [Text.UTF8Encoding]::new($false))
    # 同一岗位可由多个启动器编辑，读取方只会看到一份完整的 JSON。
    if (![IO.File]::Exists($Path)) {
        try {
            [IO.File]::Move($pending, $Path)
            return
        } catch [IO.IOException] {
            if (![IO.File]::Exists($Path)) { throw }
        }
    }
    [IO.File]::Replace($pending, $Path, [System.Management.Automation.Language.NullString]::Value)
}

function Get-QBProfiles($Environment) {
    [pscustomobject]@{ Name = '项目默认'; DisabledPlugins = @(); DisabledModules = @(); IsBuiltIn = $true }
    $directory = Join-Path $Environment.ProjectDir 'Saved\UEEditorQuickBuild\Profiles'
    if ([IO.Directory]::Exists($directory)) {
        $profiles = foreach ($file in [IO.Directory]::EnumerateFiles($directory, '*.json')) {
            $profile = ConvertFrom-Json -InputObject ([IO.File]::ReadAllText($file)) -ErrorAction Stop
            [pscustomobject]@{
                Name = $profile.Name
                DisabledPlugins = [string[]]$profile.DisabledPlugins
                DisabledModules = [string[]]$profile.DisabledModules
                IsBuiltIn = $false
            }
        }
        $profiles | Sort-Object Name
    }
}

function Save-QBProfile($Environment, [string]$Name, [string[]]$DisabledPlugins, [string[]]$DisabledModules) {
    $Name = $Name.Trim()
    if (!$Name -or $Name -eq '项目默认') { throw '请输入自定义岗位名称，“项目默认”用于恢复工程的默认加载设置。' }
    $profile = [ordered]@{
        Name = $Name
        DisabledPlugins = @($DisabledPlugins | Where-Object { $_ } | Sort-Object -Unique)
        DisabledModules = @($DisabledModules | Where-Object { $_ } | Sort-Object -Unique)
    }
    $key = Get-QBProfileHash $Name.ToUpperInvariant()
    $path = Join-Path $Environment.ProjectDir "Saved\UEEditorQuickBuild\Profiles\$key.json"
    Write-QBProfileFile $path (ConvertTo-Json $profile -Depth 4)
}

function ConvertTo-QBEditorArgument([string]$Value) {
    if ($Value -ne '' -and $Value -notmatch '[\s"]') { return $Value }
    # UE 从原始命令行读取键值参数；让等号后的引号保护完整的值，包括带空格的路径。
    $key = ''
    if ($Value -match '^(-[\w.-]+=)(.*)$') {
        $key = $Matches[1]
        $Value = $Matches[2]
    }
    $escaped = ($Value -replace '(\\*)"', '$1$1\"') -replace '(\\+)$', '$1$1'
    return $key + '"' + $escaped + '"'
}

function Get-QBTimingArguments([string]$Configuration, [string[]]$ExistingArguments) {
    # 自己指定了录制目的地、通道或关闭 Trace 的运行项保留原行为，避免停止用户的 Insights 会话。
    if ($ExistingArguments -match '^"?(?:-trace(?:file|host|store)?(?:=|$)|-notrace(?:=|$)|-ExecCmds=.*\bTrace\.)') { return }
    if ($Configuration -notin 'Debug','DebugGame','Development','Shipping','Test') { $Configuration = 'Unknown' }
    '-trace=cpu,bookmark'
    "-tracefile=UEEditorQuickBuild/$Configuration/"
    # UE 5.6 / 5.8 的 ParseExecCmdsFromCommandLine 会依次合并每个 ExecCmds。单独追加可保留原命令的引号和顺序。
    '-ExecCmds=Trace.Stop'
}

function Get-QBIdeTimingChange([string]$Configuration, [string[]]$Arguments) {
    $start = -1
    for ($i = 0; $i + 3 -lt $Arguments.Count; $i++) {
        if ($Arguments[$i] -eq '-trace=cpu,bookmark' -and $Arguments[$i+1] -match '^-tracefile=UEEditorQuickBuild/(?:DebugGame|Debug|Development|Test|Shipping|Unknown)/$' -and
            $Arguments[$i+2] -eq '-ExecCmds=Trace.Stop' -and $Arguments[$i+3] -eq '-UEQBManagedTiming') { $start = $i; break }
    }
    # 先排除工具上次写入的完整参数组，再识别用户后来增加的 Insights 会话。只撤回带标记的原组。
    $others = @(for ($i = 0; $i -lt $Arguments.Count; $i++) { if ($start -lt 0 -or $i -lt $start -or $i -ge $start + 4) { $Arguments[$i] } })
    $wanted = @(Get-QBTimingArguments $Configuration $others)
    if ($wanted.Count) { $wanted += '-UEQBManagedTiming' }
    if ($start -ge 0 -and $wanted.Count -and $wanted[1] -eq $Arguments[$start+1]) { $start = -1; $wanted = @() }
    [pscustomobject]@{ Start = $start; Arguments = $wanted }
}

function Invoke-QBProfileUpdate($Environment, [scriptblock]$Action) {
    $key = Get-QBProfileHash ([IO.Path]::GetFullPath($Environment.ProjectDir).TrimEnd('\', '/').ToUpperInvariant())
    $mutex = [Threading.Mutex]::new($false, "Local\UEEditorQuickBuild-Profile-$key")
    try {
        try { [void]$mutex.WaitOne() } catch [Threading.AbandonedMutexException] { }
        try { & $Action } finally { $mutex.ReleaseMutex() }
    } finally {
        $mutex.Dispose()
    }
}

function Get-QBDisableListPath($Environment, [string]$DisablePluginsFile) {
    if ([string]::IsNullOrWhiteSpace($DisablePluginsFile)) { $DisablePluginsFile = 'Saved\UEEditorQuickBuild\DisabledPlugins.txt' }
    $path = [IO.Path]::GetFullPath([IO.Path]::Combine($Environment.ProjectDir, $DisablePluginsFile))
    # FPluginManager 对命令行值按逗号拆分，然后才逐项打开 .txt；带引号的逗号同样会被拆分。
    if ([IO.Path]::GetExtension($path) -ine '.txt' -or $path.Contains(',')) { throw '请选择扩展名为 .txt 且完整路径不含英文逗号的插件名单。' }
    $directory = Join-Path $Environment.ProjectDir 'Saved\UEEditorQuickBuild'
    if ($path -in @((Join-Path $directory 'ActiveEditor.txt'), (Join-Path $directory 'EditorModules.txt'))) { throw '这个文件用于保存编辑器启动参数，请另选插件名单。' }
    return $path
}

function Initialize-QBProfileStorage($Environment) {
    $directory = Join-Path $Environment.ProjectDir 'Saved\UEEditorQuickBuild'
    $legacy = Join-Path $Environment.ProjectDir 'Saved\WGameQuickBuild'
    $list = Get-QBDisableListPath $Environment
    Invoke-QBProfileUpdate $Environment {
        $migration = Join-Path $directory 'LegacyProfilesMigrated'
        if ([IO.Directory]::Exists($legacy) -and ![IO.File]::Exists($migration)) {
            $files = @(Get-Item -LiteralPath (Join-Path $legacy 'Launcher.json') -ErrorAction Ignore)
            $profiles = Join-Path $legacy 'Profiles'
            if ([IO.Directory]::Exists($profiles)) { $files += @(Get-ChildItem -LiteralPath $profiles -File -Filter '*.json') }
            foreach ($file in $files) {
                $destination = Join-Path $directory ($file.FullName.Substring($legacy.Length + 1))
                if (![IO.File]::Exists($destination)) {
                    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($destination))
                    [IO.File]::Copy($file.FullName, $destination, $false)
                }
            }
            Write-QBProfileFile $migration '1'
        }
        if (![IO.File]::Exists($list)) { Write-QBProfileFile $list '' }
        $moduleResponse = Join-Path $directory 'EditorModules.txt'
        if (![IO.File]::Exists($moduleResponse)) { Write-QBProfileFile $moduleResponse '' }
        $response = Join-Path $directory 'ActiveEditor.txt'
        if (![IO.File]::Exists($response)) { Write-QBProfileFile $response ('-DisablePlugins="' + $list + '"') }
    }
}

function Set-QBActiveProfile($Environment, $Catalog, [string[]]$DisabledPlugins = @(), [string[]]$DisabledModules = @(), [string]$DisablePluginsFile) {
    $list = Get-QBDisableListPath $Environment $DisablePluginsFile
    $directory = Join-Path $Environment.ProjectDir 'Saved\UEEditorQuickBuild'
    $plugins = @($DisabledPlugins | Where-Object { $_ } | Sort-Object -Unique)
    $remaining = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($name in $DisabledModules) { [void]$remaining.Add($name) }
    $descriptors = [ordered]@{}
    foreach ($plugin in $Catalog) {
        if (!$remaining.Count) { break }
        $modules = @(foreach ($module in $plugin.Modules) {
            if ($remaining.Remove($module.Name) -and $plugins -notcontains $plugin.Name) {
                [ordered]@{ Name = $module.Name; Type = $module.Type; PlatformDenyList = @('Win64') }
            }
        })
        if (!$modules.Count) { continue }
        if ($plugin.Name.Contains('_')) { throw "UE 平台扩展描述符无法定位名称含下划线的父插件 $($plugin.Name)，请改为选择整个插件。" }
        $descriptors[$plugin.Name] = ConvertTo-Json ([ordered]@{ FileVersion = 3; bIsPluginExtension = $true; Modules = $modules }) -Depth 5 -Compress
    }
    if ($remaining.Count) { throw ('岗位包含当前项目找不到的模块：' + ($remaining -join '、')) }

    Invoke-QBProfileUpdate $Environment {
        $response = Join-Path $directory 'ActiveEditor.txt'
        $moduleResponse = Join-Path $directory 'EditorModules.txt'
        $moduleArguments = @()
        $moduleFilterDirectory = $null
        if ($descriptors.Count) {
            $key = Get-QBProfileHash (ConvertTo-Json $descriptors -Compress)
            $moduleFilterDirectory = Join-Path $directory "ModuleFilters\$key"
            foreach ($entry in $descriptors.GetEnumerator()) {
                $file = Join-Path $moduleFilterDirectory ($entry.Key + '\' + $entry.Key + '_Win64.uplugin')
                if (![IO.File]::Exists($file)) { Write-QBProfileFile $file $entry.Value }
                $moduleArguments += '-PLUGIN="' + $file + '"'
            }
        }
        $contents = $plugins -join [Environment]::NewLine
        Write-QBProfileFile $list $contents
        $defaultList = Get-QBDisableListPath $Environment
        if ($list -ine $defaultList) { Write-QBProfileFile $defaultList $contents }
        # CmdLineFile 在插件发现前展开。写完全部扩展后再发布，已启动的进程继续使用它已有的描述符目录。
        Write-QBProfileFile $moduleResponse ($moduleArguments -join ' ')
        Write-QBProfileFile $response ((@('-DisablePlugins="' + $list + '"') + $moduleArguments) -join ' ')
        [pscustomobject]@{ DisablePluginsFile = $list; ActiveEditorFile = $response; EditorModulesFile = $moduleResponse; ModuleFilterDirectory = $moduleFilterDirectory }
    }
}

function Start-QBEditor($Environment, [string]$Executable, $Catalog, [string[]]$DisabledPlugins = @(), [string[]]$DisabledModules = @(),
                        [string[]]$AdditionalArguments = @(), [string]$DisablePluginsFile) {
    $profile = Set-QBActiveProfile $Environment $Catalog $DisabledPlugins $DisabledModules $DisablePluginsFile
    $launch = [Diagnostics.ProcessStartInfo]::new()
    $launch.FileName = $Executable
    $launch.WorkingDirectory = $Environment.ProjectDir
    $launch.UseShellExecute = $false
    $options = @($Environment.ProjectFile, ('-DisablePlugins=' + $profile.DisablePluginsFile)) + $AdditionalArguments
    $launch.Arguments = ($options | Where-Object { $null -ne $_ } | ForEach-Object { ConvertTo-QBEditorArgument $_ }) -join ' '
    $pathVariable = 'UE_ADDITIONAL_PLUGIN_PATHS'
    # 父编辑器可能来自旧版或新版启动器；其他工具设置的插件路径仍须保留。
    $filters = Join-Path $Environment.ProjectDir 'Saved\UEEditorQuickBuild\ModuleFilters\'
    $legacyFilters = Join-Path $Environment.ProjectDir 'Saved\WGameQuickBuild\ModuleFilters\'
    $searchPaths = @(foreach ($path in ($launch.EnvironmentVariables[$pathVariable] -split ';')) {
        if (!$path) { continue }
        $absolute = [IO.Path]::GetFullPath($path)
        if (!$absolute.StartsWith($filters, [StringComparison]::OrdinalIgnoreCase) -and !$absolute.StartsWith($legacyFilters, [StringComparison]::OrdinalIgnoreCase)) { $path }
    })
    if ($profile.ModuleFilterDirectory) { $searchPaths += $profile.ModuleFilterDirectory }
    if ($searchPaths.Count) { $launch.EnvironmentVariables[$pathVariable] = $searchPaths -join ';' }
    else { $launch.EnvironmentVariables.Remove($pathVariable) }
    return [Diagnostics.Process]::Start($launch)
}

