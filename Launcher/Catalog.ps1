function Read-QBDescriptor($Path) {
    $json = [IO.File]::ReadAllText($Path)
    try { return ($json | ConvertFrom-Json -ErrorAction Stop) }
    catch {
        # UE 允许注释和末尾逗号，Windows PowerShell 5.1 的 JSON 解析器不支持它们。字符串里的 URL 和标点必须原样保留。
        $stringToken = '"(?:\\.|[^"\\])*"'
        $json = [regex]::Replace($json, "$stringToken|//[^\r\n]*|/\*[\s\S]*?\*/", {
            param($token)
            if ($token.Value[0] -eq '"') { return $token.Value }
            return ' '
        })
        $json = [regex]::Replace($json, "$stringToken|,(?=\s*[}\]])", {
            param($token)
            if ($token.Value[0] -eq '"') { return $token.Value }
            return ''
        })
        try { return ($json | ConvertFrom-Json -ErrorAction Stop) }
        catch { throw "读取 UE 描述文件失败（$Path）：$($_.Exception.Message)" }
    }
}

function Get-QBPluginFiles($Root) {
    if (![IO.Directory]::Exists($Root)) { return }
    $pending = [Collections.Generic.Stack[string]]::new()
    $pending.Push($Root)
    while ($pending.Count) {
        $directory = $pending.Pop()
        $files = [IO.Directory]::GetFiles($directory, '*.uplugin')
        if ($files.Length) {
            $files
            continue
        }
        # 与 UE 一样，发现插件就停止向下查找，避免递归进入插件自己的资源、构建产物和示例工程。
        foreach ($child in [IO.Directory]::EnumerateDirectories($directory)) { $pending.Push($child) }
    }
}

function Test-QBEditorReference($Reference, [string]$Configuration) {
    Set-StrictMode -Off
    if (!$Reference.Enabled) { return $false }
    $platforms = $Reference.PlatformAllowList
    if (!$platforms) { $platforms = $Reference.WhitelistPlatforms }
    $targets = $Reference.TargetAllowList
    if (!$targets) { $targets = $Reference.WhitelistTargets }
    $configurations = $Reference.TargetConfigurationAllowList
    if (!$configurations) { $configurations = $Reference.WhitelistTargetConfigurations }
    return (((!$platforms -and !$Reference.HasExplicitPlatforms) -or $platforms -contains 'Win64') -and (!$targets -or $targets -contains 'Editor') -and
        (!$configurations -or $configurations -contains $Configuration) -and $Reference.TargetConfigurationDenyList -notcontains $Configuration -and
        $Reference.BlacklistTargetConfigurations -notcontains $Configuration -and
        $Reference.PlatformDenyList -notcontains 'Win64' -and $Reference.BlacklistPlatforms -notcontains 'Win64' -and
        $Reference.TargetDenyList -notcontains 'Editor' -and $Reference.BlacklistTargets -notcontains 'Editor')
}

function Get-QBCatalog($Environment, [string]$Target, [string]$Configuration = 'Development') {
    Set-StrictMode -Off
    $project = Read-QBDescriptor $Environment.ProjectFile
    $projectDir = $Environment.ProjectDir.TrimEnd('\', '/')
    $engineDir = Join-Path $Environment.EngineRoot 'Engine'
    $roots = [ordered]@{
        Engine = @((Join-Path $engineDir 'Plugins'), (Join-Path $engineDir 'Platforms/Windows/Plugins'))
        Project = @((Join-Path $projectDir 'Plugins'), (Join-Path $projectDir 'Platforms/Windows/Plugins'), (Join-Path $projectDir 'Mods'))
    }
    foreach ($dir in $project.AdditionalPluginDirectories) {
        $roots.Project += [IO.Path]::GetFullPath([IO.Path]::Combine($projectDir, $dir))
    }

    $settings = @{}
    foreach ($reference in $project.Plugins) { $settings[$reference.Name] = (Test-QBEditorReference $reference $Configuration) -and $reference.TargetsToExplicitlyLoad -notcontains 'Editor' }
    $allowEngineDefaults = !$project.DisableEnginePluginsByDefault
    $built = @{}
    $receiptDirectory = Join-Path $projectDir 'Binaries/Win64'
    $projectName = [IO.Path]::GetFileNameWithoutExtension($Environment.ProjectFile)
    $receiptFiles = @(Get-ChildItem -LiteralPath $receiptDirectory -Filter '*.target' -File -ErrorAction SilentlyContinue |
        Sort-Object @{ Expression = { $_.BaseName -eq "${projectName}Editor" }; Descending = $true }, LastWriteTime -Descending)
    foreach ($file in $receiptFiles) {
        $receipt = Read-QBDescriptor $file.FullName
        if ($receipt.TargetType -ne 'Editor' -or $receipt.Platform -ne 'Win64' -or $receipt.Configuration -ne $Configuration -or ($Target -and $receipt.TargetName -ne $Target)) { continue }
        foreach ($name in $receipt.BuildPlugins) { $built[$name] = $true }
        foreach ($entry in $receipt.Plugins) { $settings[$entry.Name] = [bool]$entry.Enabled }
        foreach ($entry in $receipt.AdditionalProperties) {
            if ($entry.Name -eq 'bAllowEnginePluginsEnabledByDefault' -and $entry.Value -eq 'false') { $allowEngineDefaults = $false }
        }
        break
    }

    $configReferences = @{}
    $configDir = Join-Path $projectDir 'Config'
    foreach ($ini in Get-ChildItem -LiteralPath $configDir -Recurse -Filter '*.ini' -File -ErrorAction SilentlyContinue) {
        $lineNumber = 0
        foreach ($line in [IO.File]::ReadLines($ini.FullName)) {
            $lineNumber++
            # INI 段名或被移除的数组元素不会实例化该类。只采集实际配置值中的脚本对象引用。
            if ($line -notmatch '^\s*[+.]?\w+\s*=') { continue }
            foreach ($reference in [regex]::Matches($line, '(?i)/Script/([A-Z0-9_]+)\.')) {
                $moduleName = $reference.Groups[1].Value
                if (!$configReferences.ContainsKey($moduleName)) { $configReferences[$moduleName] = "$($ini.FullName.Substring($projectDir.Length + 1)):${lineNumber}" }
            }
        }
    }

    $projectCategories = @{}
    $categoryFile = Join-Path $configDir 'UEEditorQuickBuildCategories.json'
    if ([IO.File]::Exists($categoryFile)) {
        $overrides = Read-QBDescriptor $categoryFile
        foreach ($entry in $overrides.PSObject.Properties) { $projectCategories[$entry.Name] = [string]$entry.Value }
    }
    $categories = @{
        Animation = '动画'; Camera = '相机'; Cameras = '相机'; Gameplay = '玩法与框架'; Framework = '玩法与框架'
        Editor = '编辑器工具'; Programming = '开发工具'; 'Developer Tools' = '开发工具'; Developer = '开发工具'; 'Build Distribution' = '开发工具'
        'Source Control' = '版本管理'; Importers = '资源导入'; Dataprep = '资源导入'; 'Content Browser' = '资源管理'
        Physics = '布料与物理'; AI = '人工智能'; ML = '机器学习'; Rendering = '渲染'; FX = '特效'; Audio = '音频'
        'Game Features' = '玩法功能'; UI = '界面'; 'Virtual Production' = '虚拟制片'; 'Media Players' = '媒体'; Media = '媒体'
        Input = '输入'; 'Input Devices' = '输入'; Insights = '性能分析'; Performance = '性能分析'; Profiling = '性能分析'
        Networking = '网络'; Messaging = '消息'; 'Online Platform' = '在线服务'; Platform = '平台'; Testing = '测试'
        Experimental = '实验功能'; Geometry = '几何建模'; Blueprints = '蓝图'; Scripting = '脚本'; Other = '其他'; Misc = '其他'
        '2D' = '二维图形'; Android = '安卓平台'; 'Augmented Reality' = '增强现实'; 'Virtual Reality' = '虚拟现实'; BlendSpace = '动画'
        Compositing = '合成'; Compression = '压缩'; CustomizableObjects = '可定制对象'; Database = '数据库'; Denoising = '图像降噪'
        'Device Profile Selectors' = '设备配置'; Examples = '示例'; Exporters = '资源导出'; Localization = '本地化'; MetaHuman = '数字人'
        Mobile = '移动平台'; Runtime = '运行时'; Telemetry = '遥测'; Water = '水体'
    }
    $plugins = @{}
    foreach ($source in $roots.Keys) {
        foreach ($root in $roots[$source]) {
            foreach ($file in Get-QBPluginFiles $root) {
                $description = Read-QBDescriptor $file
                if ($description.bIsPluginExtension -or $description.IsPluginExtension) { continue }
                $name = [IO.Path]::GetFileNameWithoutExtension($file)
                $category = $categories[[string]$description.Category]
                if (!$category) { $category = [string]$description.Category }
                if (!$category) { $category = '其他' }
                if ($source -eq 'Project' -and $projectCategories.ContainsKey($name)) { $category = $projectCategories[$name] }
                $default = if ($source -eq 'Project') { $description.EnabledByDefault -ne $false } else { $allowEngineDefaults -and $description.EnabledByDefault }
                # 编辑器也会挂载供其他目标平台使用的插件；SupportedTargetPlatforms 不是编辑器宿主平台的过滤条件。
                $enabled = if ($settings.ContainsKey($name)) { $settings[$name] } else { [bool]$default }
                $required = [Collections.Generic.List[string]]::new()
                $optional = [Collections.Generic.List[string]]::new()
                foreach ($ref in $description.Plugins) {
                    if (!(Test-QBEditorReference $ref $Configuration)) { continue }
                    if (!$ref.Optional) { $required.Add($ref.Name) }
                    elseif (!$built.Count -or $built.ContainsKey($ref.Name)) { $optional.Add($ref.Name) }
                }
                $modules = @(foreach ($module in $description.Modules) {
                    $phase = if ($module.LoadingPhase) { $module.LoadingPhase } else { 'Default' }
                    [pscustomobject]@{ Name = $module.Name; Type = $module.Type; LoadingPhase = $phase; ConfigReference = $configReferences[$module.Name] }
                })
                $plugins[$name] = [pscustomobject]@{
                    Name = $name; FriendlyName = $(if ($description.FriendlyName) { $description.FriendlyName } else { $name })
                    Category = $category; Source = $source; Enabled = [bool]$enabled
                    Modules = $modules; Dependencies = $required.ToArray(); OptionalDependencies = $optional.ToArray()
                }
            }
        }
    }

    # BuildPlugins 含可选依赖和仅编译的插件。由默认项、目标收据与工程声明出发遍历依赖，才能得到实际启用的插件集合。
    $pending = [Collections.Generic.Queue[string]]::new()
    foreach ($plugin in $plugins.Values) { if ($plugin.Enabled) { $pending.Enqueue($plugin.Name) } }
    while ($pending.Count) {
        $parent = $plugins[$pending.Dequeue()]
        foreach ($name in ($parent.Dependencies + $parent.OptionalDependencies)) {
            $plugin = $plugins[$name]
            if (!$plugin -or $plugin.Enabled) { continue }
            $plugin.Enabled = $true
            $pending.Enqueue($name)
        }
    }
    $plugins.Values | Where-Object { $_.Source -eq 'Project' -or $_.Enabled -or $settings.ContainsKey($_.Name) } | Sort-Object Category, Name
}

function Get-QBSelectionIssues($Catalog, [string[]]$DisabledPlugins, [string[]]$DisabledModules, $ModuleReferences, [string[]]$ProjectModuleNames) {
    Set-StrictMode -Off
    if (!$DisabledPlugins -and !$DisabledModules) { return }
    $issues = [Collections.Generic.List[string]]::new()
    $pluginMap = @{}
    $owners = @{}
    foreach ($plugin in $Catalog) {
        $pluginMap[$plugin.Name] = $plugin
        foreach ($module in $plugin.Modules) { $owners[$module.Name] = $plugin }
    }
    $offPlugins = @{}
    $offModules = @{}
    foreach ($name in $DisabledPlugins) {
        $plugin = $pluginMap[$name]
        if (!$plugin) { $issues.Add("岗位配置中的插件 $name 已不存在。"); continue }
        if (!$plugin.Enabled) { continue }
        $offPlugins[$name] = $true
        foreach ($module in $plugin.Modules) { $offModules[$module.Name] = $true }
    }
    foreach ($name in $DisabledModules) {
        $owner = $owners[$name]
        if (!$owner) { $issues.Add("岗位配置中的模块 $name 已不存在。"); continue }
        if ($owner.Enabled) { $offModules[$name] = $true }
    }
    foreach ($plugin in $Catalog) {
        if (!$plugin.Enabled) { continue }
        foreach ($module in $plugin.Modules) {
            if ($module.ConfigReference -and $offModules.ContainsKey($module.Name)) { $issues.Add("$($module.ConfigReference) 引用了 $($module.Name) 的脚本类。") }
        }
        if ($offPlugins.ContainsKey($plugin.Name)) { continue }
        foreach ($name in $plugin.Dependencies) {
            if ($offPlugins.ContainsKey($name)) { $issues.Add("已启用的插件 $($plugin.Name) 需要插件 $name。") }
        }
        foreach ($name in $plugin.OptionalDependencies) {
            if ($offPlugins.ContainsKey($name)) { $issues.Add("插件 $($plugin.Name) 会重新启用此目标中的可选依赖 $name。") }
        }
    }

    # 从工程与仍会启动的插件模块遍历目标的实际硬依赖，同时记录上一跳以展示完整的依赖路径。
    $pending = [Collections.Generic.Queue[string]]::new()
    $previous = @{}
    $roots = [Collections.Generic.List[string]]::new()
    foreach ($name in @($ProjectModuleNames) + @('Launch', 'UnrealEd')) { if ($name) { $roots.Add($name) } }
    foreach ($plugin in $Catalog) {
        if (!$plugin.Enabled -or $offPlugins.ContainsKey($plugin.Name)) { continue }
        foreach ($module in $plugin.Modules) {
            if ($module.LoadingPhase -ne 'None' -and !$offModules.ContainsKey($module.Name)) { $roots.Add($module.Name) }
        }
    }
    foreach ($root in $roots) {
        if ($previous.ContainsKey($root) -or !$ModuleReferences -or !$ModuleReferences.ContainsKey($root)) { continue }
        $previous[$root] = $null
        $pending.Enqueue($root)
    }
    while ($pending.Count) {
        $name = $pending.Dequeue()
        if ($offModules.ContainsKey($name)) {
            $path = $name
            for ($parent = $previous[$name]; $parent; $parent = $previous[$parent]) { $path = "$parent → $path" }
            $issues.Add("目标模块硬依赖：$path（$($owners[$name].Name)）。")
            continue
        }
        foreach ($dependency in $ModuleReferences[$name]) {
            if ($previous.ContainsKey($dependency)) { continue }
            $previous[$dependency] = $name
            $pending.Enqueue($dependency)
        }
    }
    $issues
}
