param([Parameter(Mandatory)][string]$ProjectFile, [string]$EditorPluginArgument, [string]$DisablePluginsFile)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName PresentationFramework
Add-Type -AssemblyName Microsoft.VisualBasic
try {
    foreach ($file in 'Build.ps1','Catalog.ps1','Profiles.ps1','LiveLog.ps1') { . ([Management.Automation.WildcardPattern]::Escape((Join-Path $PSScriptRoot $file))) }
    $environment = Get-QBEnvironment -ProjectFile $ProjectFile
    if ($EditorPluginArgument) {
        if (!$EditorPluginArgument.StartsWith('-DisablePlugins=', [StringComparison]::OrdinalIgnoreCase)) { throw '启动脚本中的插件名单参数无效。' }
        $DisablePluginsFile = $EditorPluginArgument.Substring('-DisablePlugins='.Length)
    }
    Initialize-QBProfileStorage $environment
    $DisablePluginsFile = Get-QBDisableListPath $environment $DisablePluginsFile
    $reader = [Xml.XmlReader]::Create((Join-Path $PSScriptRoot 'QuickBuild.xaml'))
    try { $window = [Windows.Markup.XamlReader]::Load($reader) } finally { $reader.Close() }
} catch {
    [void][Windows.MessageBox]::Show($_.Exception.Message, '快速编译 · 打开失败')
    return
}
$ui = @{}
foreach ($name in ('ProjectLabel Status LogButton LogPanel LogTitle LogText FollowLog RetryButton ApplyButton SyncIdeButton CopyArgsButton BuildLaunchButton LaunchButton BuildButton BuildOptions ProfileBar CatalogBar ' +
    'ConfigurationBox TargetBox PlatformBox SaveAsButton SaveButton ProfileBox ShowEngine SearchBox CatalogHint PluginTree').Split(' ')) {
    $ui[$name] = $window.FindName($name)
}
$state = @{
    Catalog = @(); Targets = @(); Profiles = @(); Plugins = @{}; Modules = @{}
    Profile = '项目默认'; Dirty = $false; Syncing = $false; Ready = $false; Busy = $false
    Worker = $null; Build = $null; Editor = $null; Pending = $null; Selection = @{}; KnownPlugins = @{}; KnownModules = @{}
    Log = $null
}
$prefsPath = Join-Path $environment.DataDir 'Launcher.json'
$ui.ProjectLabel.Text = [IO.Path]::GetFileNameWithoutExtension($environment.ProjectFile)

function Set-QBStatus([string]$Message, [bool]$IsError = $false) {
    $ui.Status.Foreground = if ($IsError) { [Windows.Media.Brushes]::Firebrick } else { [Windows.Media.BrushConverter]::new().ConvertFromString('#30455D') }
    $ui.Status.Text = $Message
}

function Update-QBActions {
    $editable = $state.Ready -and !$state.Busy
    foreach ($name in 'BuildOptions','ProfileBar','CatalogBar','PluginTree') { $ui[$name].IsEnabled = $editable }
    $target = $ui.TargetBox.SelectedItem.Tag
    $platform = $ui.PlatformBox.SelectedItem.Content
    $canBuild = $editable -and $target -and $platform -and $ui.ConfigurationBox.SelectedItem.IsEnabled -and
        ($target.ConfigurationsByPlatform[$platform] -contains $ui.ConfigurationBox.SelectedItem.Content)
    $ui.BuildButton.IsEnabled = [bool]$canBuild
    $ui.LaunchButton.IsEnabled = $ui.BuildLaunchButton.IsEnabled = [bool]($canBuild -and $target.Type -eq 'Editor' -and $ui.PlatformBox.SelectedItem.Content -eq 'Win64')
    $ui.ApplyButton.IsEnabled = $ui.LaunchButton.IsEnabled
    $ui.SyncIdeButton.IsEnabled = $editable -and ($ui.LaunchButton.IsEnabled -or !$state.Targets.Count)
    $ui.SaveButton.IsEnabled = $editable -and $state.Dirty
}

function Save-QBPreferences {
    $state.Selection = [ordered]@{
        Target = $state.Selection.Target; Configuration = $state.Selection.Configuration; Platform = $state.Selection.Platform; Profile = $state.Profile
    }
    if ($ui.TargetBox.SelectedItem.Tag) {
        $state.Selection.Target = $ui.TargetBox.SelectedItem.Tag.Name
        $state.Selection.Configuration = $ui.ConfigurationBox.SelectedItem.Content
        $state.Selection.Platform = $ui.PlatformBox.SelectedItem.Content
    }
    Write-QBProfileFile $prefsPath ($state.Selection | ConvertTo-Json)
}

function Add-QBOption($Box, [string]$Text, $Value, [bool]$Available, [string]$Reason = '') {
    $item = [Windows.Controls.ComboBoxItem]::new()
    $item.Content = $Text
    $item.Tag = $Value
    $item.IsEnabled = $Available
    if ($Reason) { $item.ToolTip = $Reason; [Windows.Controls.ToolTipService]::SetShowOnDisabled($item, $true) }
    [void]$Box.Items.Add($item)
    return $item
}

function Update-QBTargetOptions {
    $target = $ui.TargetBox.SelectedItem.Tag
    if (!$target) { return }
    $oldConfig = $ui.ConfigurationBox.SelectedItem.Content
    $oldPlatform = $ui.PlatformBox.SelectedItem.Content
    if (!$oldConfig) { $oldConfig = $state.Selection.Configuration }
    if (!$oldPlatform) { $oldPlatform = $state.Selection.Platform }
    $ui.ConfigurationBox.Items.Clear()
    foreach ($config in 'Debug','DebugGame','Development','Shipping','Test') {
        $valid = $target.Configurations -contains $config
        $item = Add-QBOption $ui.ConfigurationBox $config $config $valid '由该目标的 UBT 配置规则决定'
        if ($valid -and $config -eq $oldConfig) { $ui.ConfigurationBox.SelectedItem = $item }
    }
    $ui.PlatformBox.Items.Clear()
    foreach ($platform in @( @('Win64') + @($target.DeclaredPlatforms) + @($target.Platforms) | Where-Object { $_ } | Select-Object -Unique )) {
        $valid = $target.Platforms -contains $platform
        $item = Add-QBOption $ui.PlatformBox $platform $platform $valid '当前本机工具链或目标不支持此平台'
        if ($valid -and $platform -eq $oldPlatform) { $ui.PlatformBox.SelectedItem = $item }
    }
    foreach ($pair in @(@($ui.ConfigurationBox,'DebugGame'), @($ui.PlatformBox,'Win64'))) {
        $box = $pair[0]
        if (!$box.SelectedItem) {
            $available = @($box.Items | Where-Object IsEnabled)
            $preferred = $available | Where-Object Content -eq $pair[1] | Select-Object -First 1
            if ($preferred) { $box.SelectedItem = $preferred } elseif ($available.Count) { $box.SelectedItem = $available[0] }
        }
    }
    Update-QBActions
}

function Show-QBTree {
    $tree = $ui.PluginTree
    $tree.Items.Clear()
    $search = $ui.SearchBox.Text.Trim()
    $groups = @{}
    $visibleCount = 0
    foreach ($plugin in $state.Catalog) {
        if ($plugin.Source -eq 'Engine' -and !$ui.ShowEngine.IsChecked) { continue }
        $label = $plugin.Name
        if ($plugin.FriendlyName -and $plugin.FriendlyName -ne $label) { $label += ' · ' + $plugin.FriendlyName }
        $matchesPlugin = !$search -or ($label + ' ' + $plugin.Category).IndexOf($search, [StringComparison]::OrdinalIgnoreCase) -ge 0
        $modules = if ($matchesPlugin) { $plugin.Modules } else { $plugin.Modules | Where-Object { $_.Name.IndexOf($search, [StringComparison]::OrdinalIgnoreCase) -ge 0 } }
        if (!$matchesPlugin -and !$modules) { continue }
        if (!$groups.ContainsKey($plugin.Category)) {
            $section = [Windows.Controls.TreeViewItem]::new()
            $section.Header = $plugin.Category
            $section.FontWeight = [Windows.FontWeights]::SemiBold
            $section.IsExpanded = $true
            [void]$tree.Items.Add($section)
            $groups[$plugin.Category] = $section
        }
        $node = [Windows.Controls.TreeViewItem]::new()
        $node.FontWeight = [Windows.FontWeights]::Normal
        $node.IsExpanded = [bool]$search
        $box = [Windows.Controls.CheckBox]::new()
        if ($plugin.Source -eq 'Engine') { $label += '  [引擎]' }
        if (!$plugin.Enabled) { $label += '  [项目未启用]' }
        $box.Content = $label
        $box.ToolTip = '控制整个插件。展开可单独调整模块的启动加载。'
        $box.IsEnabled = [bool]$plugin.Enabled
        $box.IsChecked = $plugin.Enabled -and !$state.Plugins.ContainsKey($plugin.Name)
        $box.Tag = @{ Name = $plugin.Name; Kind = 'Plugin'; Node = $node }
        $node.Header = $box
        foreach ($module in $modules) {
            $child = [Windows.Controls.TreeViewItem]::new()
            $check = [Windows.Controls.CheckBox]::new()
            $check.Content = '{0}   ·   {1} / {2}' -f $module.Name, $module.Type, $module.LoadingPhase
            $check.IsChecked = [bool]$box.IsChecked -and !$state.Modules.ContainsKey($module.Name) -and $module.LoadingPhase -ne 'None'
            $check.IsEnabled = [bool]$box.IsChecked -and $plugin.Name -notmatch '_' -and $module.LoadingPhase -ne 'None'
            $check.ToolTip = if ($plugin.Name -match '_') { '此插件名称不支持 UE 平台扩展，只能整体控制。' }
                elseif ($module.LoadingPhase -eq 'None') { '该模块由代码显式加载。' } else { '控制此模块的启动自动加载。' }
            if ($module.ConfigReference) { $check.ToolTip += " 工程配置引用：$($module.ConfigReference)" }
            $check.Tag = @{ Name = $module.Name; Kind = 'Module'; HasStartupPhase = $module.LoadingPhase -ne 'None'; CanFilter = $plugin.Name -notmatch '_' }
            $child.Header = $check
            [void]$node.Items.Add($child)
        }
        [void]$groups[$plugin.Category].Items.Add($node)
        $visibleCount++
    }
    # 已改名或移除的条目仍可在旧岗位中取消，修复岗位时保留其他选择。
    $stale = $null
    foreach ($kind in 'Plugin','Module') {
        $names = if ($kind -eq 'Plugin') { $state.Plugins } else { $state.Modules }
        $known = if ($kind -eq 'Plugin') { $state.KnownPlugins } else { $state.KnownModules }
        foreach ($name in $names.Keys) {
            if ($known.ContainsKey($name) -or ($search -and $name.IndexOf($search, [StringComparison]::OrdinalIgnoreCase) -lt 0)) { continue }
            if (!$stale) {
                $stale = [Windows.Controls.TreeViewItem]::new()
                $stale.Header = '岗位中已找不到的条目 · 勾选以移出禁用清单'
                $stale.IsExpanded = $true
                [void]$tree.Items.Insert(0, $stale)
            }
            $orphan = [Windows.Controls.CheckBox]::new()
            $orphan.Content = $name
            $orphan.Tag = @{ Name = $name; Kind = $kind; Stale = $true }
            [void]$stale.Items.Add($orphan)
        }
    }
    $ui.CatalogHint.Text = "显示 $visibleCount 个插件。勾选表示随项目启用，展开插件可调整模块。"
}

function Set-QBProfile($Profile) {
    $state.Profile = $Profile.Name
    $state.Plugins = @{}
    $state.Modules = @{}
    foreach ($name in $Profile.DisabledPlugins) { if ($name) { $state.Plugins[$name] = $true } }
    foreach ($name in $Profile.DisabledModules) { if ($name) { $state.Modules[$name] = $true } }
    $state.Dirty = $false
    Show-QBTree
    Update-QBActions
}

function Save-QBCurrentProfile([bool]$AsCopy) {
    $name = $state.Profile
    if ($AsCopy -or $name -eq '项目默认') {
        $name = [Microsoft.VisualBasic.Interaction]::InputBox('输入新岗位名称，例如「动画」或「玩法程序」。', '另存岗位配置').Trim()
        if (!$name) { return }
        if ($state.Profiles.Name -contains $name) { throw "岗位「$name」已存在，请选择该岗位后使用「保存」。" }
    }
    Save-QBProfile -Environment $environment -Name $name -DisabledPlugins @($state.Plugins.Keys) -DisabledModules @($state.Modules.Keys) | Out-Null
    $state.Profiles = @(Get-QBProfiles -Environment $environment)
    $state.Syncing = $true
    try { $ui.ProfileBox.ItemsSource = @($state.Profiles.Name); $ui.ProfileBox.SelectedItem = $name } finally { $state.Syncing = $false }
    $state.Profile = $name
    $state.Dirty = $false
    Save-QBPreferences
    Update-QBActions
    Set-QBStatus "已保存岗位「$name」。"
}

# UBT 查询放在后台运行空间。界面线程只接收快照，避免规则查询期间窗口失去响应。
function Start-QBWorker([string]$Operation, [scriptblock]$Body, $Data) {
    $shell = [PowerShell]::Create()
    [void]$shell.AddScript({ param($dir,$code,$data)
        $ErrorActionPreference = 'Stop'
        foreach ($file in 'Build.ps1','Catalog.ps1','Profiles.ps1','IdeProfiles.ps1') { . ([Management.Automation.WildcardPattern]::Escape((Join-Path $dir $file))) }
        & ([scriptblock]::Create($code)) $data
    }).AddArgument($PSScriptRoot).AddArgument($Body.ToString()).AddArgument($Data)
    $state.Worker = @{ Shell = $shell; Async = $shell.BeginInvoke(); Operation = $Operation }
}

function Invoke-QBPending {
    $job = $state.Pending
    if ($job.SyncIde) {
        Set-QBStatus '正在应用岗位并同步 Rider 和 VS Code 的启动项…'
        Start-QBWorker 'SyncIde' {
            param($job)
            $active = Set-QBActiveProfile -Environment $job.Environment -Catalog $job.Catalog -DisabledPlugins $job.Plugins -DisabledModules $job.Modules -DisablePluginsFile $job.DisableFile
            Update-QBExistingIdeProfiles -ProjectFile $job.Environment.ProjectFile -DisablePluginsFile $active.DisablePluginsFile
        } $job
        return
    }
    if ($job.Build -and !$job.Built) {
        $path = Join-Path $job.LogDir 'Build.log'
        Set-QBLogSource $path 'UBT 编译'
        $state.Build = Start-QBBuild -Environment $environment -Target $job.Target -Platform $job.Platform -Configuration $job.Configuration -LogFile $path
        Set-QBStatus "正在编译 $($job.Target) · $($job.Configuration) · $($job.Platform)…"
        return
    }
    if ($job.Launch) {
        $exe = Get-QBEditorExecutable -Environment $environment -Target $job.Target -Platform $job.Platform -Configuration $job.Configuration
        $path = Join-Path $job.LogDir 'Editor.log'
        Set-QBLogSource $path '编辑器启动'
        $state.Editor = Start-QBEditor -Environment $environment -Executable $exe -Catalog $job.Catalog -DisabledPlugins $job.Plugins -DisabledModules $job.Modules -DisablePluginsFile $DisablePluginsFile -AdditionalArguments @("-abslog=$path")
        Set-QBStatus "编辑器进程已启动（PID $($state.Editor.Id)），正在读取本次日志。"
    } elseif ($job.Apply) {
        $null = Set-QBActiveProfile -Environment $environment -Catalog $job.Catalog -DisabledPlugins $job.Plugins -DisabledModules $job.Modules -DisablePluginsFile $DisablePluginsFile
        Set-QBStatus "已更新岗位名单：$DisablePluginsFile"
    } else { Set-QBStatus "编译成功：$($job.Target) · $($job.Configuration) · $($job.Platform)。" }
    $state.Pending = $null
    $state.Busy = $false
    Update-QBActions
}

function Start-QBAction([bool]$Build, [bool]$Launch, [switch]$SyncIde) {
    try {
        Save-QBPreferences
        $apply = !$Build -and !$Launch
        $logDir = $null
        if (!$apply) {
            $logDir = Join-Path $environment.DataDir ('Logs/' + [datetime]::Now.ToString('yyyyMMdd-HHmmss-fff') + '-' + [guid]::NewGuid().ToString('N').Substring(0,8))
            [void][IO.Directory]::CreateDirectory($logDir)
            if ($state.Editor) { $state.Editor.Dispose(); $state.Editor = $null }
            Close-QBLogSource
            $ui.LogText.Clear()
            $ui.LogButton.IsEnabled = $false
            $ui.LogTitle.Text = '准备运行'
            $ui.LogPanel.IsExpanded = $true
        }
        $job = @{
            Build = $Build; Launch = $Launch; Apply = $apply; Built = $false; LogDir = $logDir; Environment = $environment; Catalog = $state.Catalog
            SyncIde = $SyncIde.IsPresent; DisableFile = $DisablePluginsFile
            Target = $state.Selection.Target; Configuration = $state.Selection.Configuration; Platform = $state.Selection.Platform
            Plugins = [string[]]@($state.Plugins.Keys); Modules = [string[]]@($state.Modules.Keys)
        }
        $state.Pending = $job
        $state.Busy = $true
        Update-QBActions
        if (($Launch -or $apply) -and ($job.Plugins.Count -or $job.Modules.Count)) {
            if (!$ui.TargetBox.SelectedItem.Tag) { throw '当前岗位包含禁用项，需要可用的编辑器编译目标来核对依赖。请重新读取工程后再同步。' }
            Set-QBStatus '正在核对该编译目标的插件与模块依赖…'
            Start-QBWorker 'Validate' {
                param($job)
                $catalog = @(Get-QBCatalog -Environment $job.Environment -Target $job.Target -Configuration $job.Configuration)
                $refs = Get-QBModuleReferences -Environment $job.Environment -Target $job.Target -Platform $job.Platform -Configuration $job.Configuration
                $project = Read-QBDescriptor $job.Environment.ProjectFile
                $issues = @(Get-QBSelectionIssues -Catalog $catalog -DisabledPlugins $job.Plugins -DisabledModules $job.Modules -ModuleReferences $refs -ProjectModuleNames @($project.Modules.Name))
                [pscustomobject]@{ Catalog = $catalog; Issues = $issues }
            } $job
        } else { Invoke-QBPending }
    } catch {
        $state.Busy = $false; $state.Pending = $null
        Set-QBStatus $_.Exception.Message $true
        Update-QBActions
    }
}

function Set-QBTargets($Targets) {
    $state.Targets = @($Targets)
    $ui.TargetBox.Items.Clear()
    if (!$state.Targets.Count) { return }
    $state.Syncing = $true
    try {
        foreach ($target in $state.Targets) {
            $item = Add-QBOption $ui.TargetBox "$($target.Name) · $($target.Type)" $target $true
            if ($target.Name -eq $state.Selection.Target) { $ui.TargetBox.SelectedItem = $item }
        }
        foreach ($missing in 'Client','Server') {
            if ($state.Targets.Type -notcontains $missing) { [void](Add-QBOption $ui.TargetBox "$missing · 工程未定义" $null $false) }
        }
        if (!$ui.TargetBox.SelectedItem) {
            $editor = $ui.TargetBox.Items | Where-Object { $_.Tag.Type -eq 'Editor' } | Select-Object -First 1
            if ($editor) { $ui.TargetBox.SelectedItem = $editor } else { $ui.TargetBox.SelectedIndex = 0 }
        }
        Update-QBTargetOptions
    } finally { $state.Syncing = $false }
}

function Complete-QBLoad($Result) {
    $state.Catalog = @($Result.Catalog | Sort-Object Category,Name)
    foreach ($plugin in $state.Catalog) {
        $state.KnownPlugins[$plugin.Name] = $true
        foreach ($module in $plugin.Modules) { $state.KnownModules[$module.Name] = $true }
    }
    $state.Profiles = $Result.Profiles
    if (Test-Path -LiteralPath $prefsPath) {
        try { $state.Selection = [IO.File]::ReadAllText($prefsPath) | ConvertFrom-Json } catch { $state.Selection = @{} }
    }
    Set-QBTargets $Result.Targets
    $state.Syncing = $true
    try {
        $profile = $state.Profiles | Where-Object Name -eq $state.Selection.Profile | Select-Object -First 1
        if (!$profile) { $profile = $state.Profiles | Where-Object Name -eq '项目默认' | Select-Object -First 1 }
        $ui.ProfileBox.ItemsSource = @($state.Profiles.Name)
        $ui.ProfileBox.SelectedItem = $profile.Name
        Set-QBProfile $profile
    } finally { $state.Syncing = $false }
    $state.Ready = $true
    if ($Result.TargetError) {
        Set-QBStatus ("$($Result.TargetError) 当前可同步没有禁用项的岗位。") $true
        $ui.RetryButton.Visibility = 'Visible'
    } else { Set-QBStatus '就绪' }
    Update-QBActions
}

$timer = [Windows.Threading.DispatcherTimer]::new()
$timer.Interval = [TimeSpan]::FromMilliseconds(350)
$timer.Add_Tick({
    try {
        $worker = $state.Worker
        if ($worker -and $worker.Async.IsCompleted) {
            $state.Worker = $null
            try { $output = @($worker.Shell.EndInvoke($worker.Async)) } finally { $worker.Shell.Dispose() }
            if ($worker.Operation -eq 'Load') { Complete-QBLoad $output[0] }
            elseif ($worker.Operation -eq 'RetryTargets') {
                Set-QBTargets $output
                $ui.RetryButton.Visibility = 'Collapsed'
                $state.Busy = $false
                Set-QBStatus '编译目标已更新。'
                Update-QBActions
            }
            elseif ($worker.Operation -eq 'SyncIde') {
                $lines = foreach ($item in $output) {
                    $summary = "$($item.IDE)　匹配 $($item.Matched) 项，更新 $($item.Updated) 项，跳过 $($item.Skipped) 项。"
                    if ($item.Error) { $summary += ' ' + $item.Error }
                    elseif (!$item.Files) { $summary += ' 未找到运行配置文件。' }
                    elseif (!$item.Inspected) { $summary += ' 配置文件中没有可检查的编辑器启动项。' }
                    elseif (!$item.Matched) { $summary += ' 未找到本工程的本地 Win64 编辑器启动项。' }
                    elseif (!$item.Updated) { $summary += ' 所有匹配项均已同步。' }
                    $summary
                }
                $state.Pending = $null
                $state.Busy = $false
                Set-QBStatus ((@('已应用当前岗位。') + $lines) -join [Environment]::NewLine) ([bool]($output | Where-Object Error))
                Update-QBActions
            }
            else {
                $result = $output[0]
                $state.Pending.Catalog = $result.Catalog
                if ($result.Issues.Count) {
                    throw (($result.Issues | Select-Object -First 3) -join [Environment]::NewLine)
                }
                Invoke-QBPending
            }
        }
        if ($state.Log) { Read-QBLogTail }
        if ($state.Build) {
            if ($state.Build.HasExited) {
                $code = $state.Build.ExitCode
                $state.Build.Dispose()
                $state.Build = $null
                Read-QBLogTail -Final
                if ($code -ne 0) { throw "编译失败（退出码 $code），详见下方 UBT 日志。" }
                $state.Pending.Built = $true
                Invoke-QBPending
            }
        }
        if ($state.Editor -and $state.Editor.HasExited) {
            $code = $state.Editor.ExitCode
            $state.Editor.Dispose()
            $state.Editor = $null
            Read-QBLogTail -Final
            Set-QBStatus "编辑器已退出，退出码 $code。" ($code -ne 0)
        }
    } catch {
        $state.Busy = $false; $state.Pending = $null
        if (!$state.Ready -or !$state.Targets.Count) { $ui.RetryButton.Visibility = 'Visible' }
        Set-QBStatus $_.Exception.GetBaseException().Message $true
        Update-QBActions
    }
})
$ui.PluginTree.AddHandler([Windows.Controls.Primitives.ButtonBase]::ClickEvent, [Windows.RoutedEventHandler]{
    param($sender,$eventArgs)
    $box = $eventArgs.Source
    if ($box -isnot [Windows.Controls.CheckBox]) { return }
    $set = if ($box.Tag.Kind -eq 'Plugin') { $state.Plugins } else { $state.Modules }
    if ($box.IsChecked) { $set.Remove($box.Tag.Name) } else { $set[$box.Tag.Name] = $true }
    if ($box.Tag.Stale) { Show-QBTree }
    elseif ($box.Tag.Kind -eq 'Plugin') {
        foreach ($child in $box.Tag.Node.Items) {
            $check = $child.Header
            $check.IsEnabled = [bool]$box.IsChecked -and $check.Tag.HasStartupPhase -and $check.Tag.CanFilter
            $check.IsChecked = [bool]$box.IsChecked -and $check.Tag.HasStartupPhase -and !$state.Modules.ContainsKey($check.Tag.Name)
        }
    }
    $state.Dirty = $true
    Update-QBActions
    Set-QBStatus '岗位选择已修改。可以直接启动本次配置，或保存供下次使用。'
})
$ui.SearchBox.Add_TextChanged({ if ($state.Ready) { Show-QBTree } })
$ui.ShowEngine.Add_Click({ Show-QBTree })
$ui.TargetBox.Add_SelectionChanged({ if ($state.Ready -and !$state.Syncing) { Update-QBTargetOptions } })
$ui.PlatformBox.Add_SelectionChanged({ Update-QBActions })
$ui.ConfigurationBox.Add_SelectionChanged({ Update-QBActions })
$ui.ProfileBox.Add_SelectionChanged({
    if ($state.Syncing -or !$state.Ready) { return }
    $name = $ui.ProfileBox.SelectedItem
    if (!$name -or $name -eq $state.Profile) { return }
    if ($state.Dirty -and [Windows.MessageBox]::Show($window,'要放弃未保存的岗位选择并切换吗？','切换岗位','YesNo','Question') -ne 'Yes') {
        $state.Syncing = $true
        try { $ui.ProfileBox.SelectedItem = $state.Profile } finally { $state.Syncing = $false }
        return
    }
    try { Set-QBProfile ($state.Profiles | Where-Object Name -eq $name); Save-QBPreferences; Set-QBStatus "已选择岗位「$name」。" }
    catch { Set-QBStatus $_.Exception.Message $true }
})
$ui.SaveButton.Add_Click({ try { Save-QBCurrentProfile $false } catch { Set-QBStatus $_.Exception.Message $true } })
$ui.SaveAsButton.Add_Click({ try { Save-QBCurrentProfile $true } catch { Set-QBStatus $_.Exception.Message $true } })
$ui.BuildButton.Add_Click({ Start-QBAction $true $false })
$ui.LaunchButton.Add_Click({ Start-QBAction $false $true })
$ui.BuildLaunchButton.Add_Click({ Start-QBAction $true $true })
$ui.ApplyButton.Add_Click({ Start-QBAction $false $false })
$ui.SyncIdeButton.Add_Click({ Start-QBAction $false $false -SyncIde })
$ui.CopyArgsButton.Add_Click({
    try {
        $file = Join-Path $environment.DataDir 'ActiveEditor.txt'
        [Windows.Clipboard]::SetText(('-CmdLineFile="{0}"' -f $file))
        Set-QBStatus '已复制当前工程的 IDE 启动参数。点击「应用岗位」可更新其使用的名单。'
    } catch { Set-QBStatus $_.Exception.Message $true }
})
$ui.LogButton.Add_Click({ if ($state.Log -and [IO.File]::Exists($state.Log.Path)) { Start-Process notepad.exe -ArgumentList ('"{0}"' -f $state.Log.Path) } })
$window.Add_Closing({
    param($sender,$eventArgs)
    if ($state.Busy -and $state.Pending.Launch) {
        $eventArgs.Cancel = [Windows.MessageBox]::Show($window,'关闭将取消后续的自动启动，正在执行的编译会继续。确定关闭？','快速编译','YesNo','Question') -ne 'Yes'
    } elseif ($state.Dirty) {
        $eventArgs.Cancel = [Windows.MessageBox]::Show($window,'岗位选择尚未保存，确定关闭？','快速编译','YesNo','Question') -ne 'Yes'
    }
})
function Start-QBLoad([switch]$Retry) {
    if ($state.Worker -or $state.Busy -or ($state.Ready -and !$Retry)) { return }
    $ui.RetryButton.Visibility = 'Collapsed'
    if ($state.Ready) {
        $state.Busy = $true
        Update-QBActions
        Set-QBStatus '正在重新读取编译目标…'
        Start-QBWorker 'RetryTargets' { param($envInfo) Get-QBTargets -Environment $envInfo } $environment
        return
    }
    Set-QBStatus '正在读取工程目标和插件…'
    Start-QBWorker 'Load' {
        param($envInfo)
        $targets = @()
        $targetError = ''
        try { $targets = @(Get-QBTargets -Environment $envInfo) } catch { $targetError = $_.Exception.Message }
        [pscustomobject]@{ Targets = $targets; TargetError = $targetError; Catalog = @(Get-QBCatalog -Environment $envInfo); Profiles = @(Get-QBProfiles -Environment $envInfo) }
    } $environment
    $timer.Start()
}
$ui.RetryButton.Add_Click({ Start-QBLoad -Retry })
$window.Add_ContentRendered({ Start-QBLoad })
Update-QBActions
try { [void]$window.ShowDialog() } finally { $timer.Stop(); Close-QBLogSource; if ($state.Editor) { $state.Editor.Dispose() } }
