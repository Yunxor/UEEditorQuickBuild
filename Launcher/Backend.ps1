param([Parameter(Mandatory)][string]$ProjectFile, [Parameter(Mandatory)][string]$RequestFile, [Parameter(Mandatory)][string]$ResultFile)

$ErrorActionPreference = 'Stop'
$utf8 = [Text.UTF8Encoding]::new($false)
$result = [ordered]@{ Ok = $false; Message = '' }

function Read-QBTimingResult($Environment) {
    try {
        . ([Management.Automation.WildcardPattern]::Escape((Join-Path $PSScriptRoot 'Timing/ReadTiming.ps1')))
        Get-QBLastTiming $Environment
    } catch {
        [pscustomobject]@{ Status = 'Unavailable'; Message = $_.Exception.Message; Modules = @{}; PreviousModules = @{} }
    }
}

try {
    foreach ($file in 'Build.ps1','Catalog.ps1','Profiles.ps1','IdeProfiles.ps1') { . ([Management.Automation.WildcardPattern]::Escape((Join-Path $PSScriptRoot $file))) }
    $request = [IO.File]::ReadAllText($RequestFile) | ConvertFrom-Json
    $environment = Get-QBEnvironment $ProjectFile
    $action = [string]$request.Action
    $target = [string]$request.Target
    $platform = [string]$request.Platform
    $configuration = [string]$request.Configuration
    $targetType = [string]$request.TargetType
    $profile = [string]$request.Profile
    $plugins = [string[]]@($request.DisabledPlugins | Where-Object { $_ })
    $modules = [string[]]@($request.DisabledModules | Where-Object { $_ })
    $preferences = Join-Path $environment.DataDir 'Launcher.json'
    $disableFile = Get-QBDisableListPath $environment $request.DisablePluginsFile

    if ($action -eq 'Load') {
        Initialize-QBProfileStorage $environment
        $result.Profiles = @(Get-QBProfiles $environment)
        $result.TargetError = ''
        try { $result.Targets = @(Get-QBTargets $environment) }
        catch { $result.TargetError = $_.Exception.Message; $result.Targets = @() }
        $saved = $null
        if ([IO.File]::Exists($preferences)) { try { $saved = [IO.File]::ReadAllText($preferences) | ConvertFrom-Json } catch { } }
        $chosen = $result.Targets | Where-Object Name -eq $saved.Target | Select-Object -First 1
        if (!$chosen) { $chosen = $result.Targets | Where-Object Type -eq 'Editor' | Select-Object -First 1 }
        if (!$chosen -and $result.Targets.Count) { $chosen = $result.Targets[0] }
        if ($chosen) {
            $target = $chosen.Name; $targetType = $chosen.Type
            $platform = @(@($saved.Platform, 'Win64') + $chosen.Platforms | Where-Object { $_ -and $_ -in $chosen.Platforms }) | Select-Object -First 1
            if ($platform) {
                $allowed = $chosen.ConfigurationsByPlatform[$platform]
                $configuration = @(@($saved.Configuration, 'DebugGame') + $allowed | Where-Object { $_ -and $_ -in $allowed }) | Select-Object -First 1
            }
        }
        $profile = if ($saved.Profile -in $result.Profiles.Name) { $saved.Profile } else { '项目默认' }
        $result.Selection = [ordered]@{ Target = $target; Configuration = $configuration; Platform = $platform; Profile = $profile }
    }
    if ($action -in 'Load','Catalog') {
        if (!$platform) { $platform = 'Win64' }
        if (!$configuration) { $configuration = 'Development' }
        if (!$targetType -and $target) { $targetType = (Get-QBTargets $environment | Where-Object Name -eq $target | Select-Object -First 1).Type }
        if (!$targetType) { $targetType = 'Editor' }
        $result.Catalog = @(Get-QBCatalog $environment $target $configuration $targetType $platform)
        $result.GraphError = ''
        if ($target) {
            try {
                $refs = Get-QBModuleReferences $environment $target $platform $configuration
                $projectModules = (Read-QBDescriptor $environment.ProjectFile).Modules
                Add-QBTargetLinks $result.Catalog $refs @($projectModules.Name) $targetType
            } catch { $result.GraphError = $_.Exception.Message }
        }
        $argsFile = Join-Path $environment.DataDir 'ActiveEditor.txt'
        $result.CopyArguments = (@(ConvertTo-QBEditorArgument "-CmdLineFile=$argsFile") + @(Get-QBTimingArguments $configuration @())) -join ' '
    }
    if ($action -in 'Load','Timing') { $result.Timing = Read-QBTimingResult $environment }

    switch ($action) {
        'Save' {
            $profile = $profile.Trim()
            Invoke-QBProfileUpdate $environment {
                if ($request.AsCopy -and $profile -in @(Get-QBProfiles $environment).Name) { throw "岗位「$profile」已存在，请选择该岗位后使用保存。" }
                Save-QBProfile $environment $profile $plugins $modules
            }
            $result.Profiles = @(Get-QBProfiles $environment)
            $result.Message = "已保存岗位「$profile」。"
        }
        'Build' {
            $process = Start-QBBuild $environment $target $platform $configuration $request.LogFile
            try {
                $result.ProcessId = $process.Id; $result.LogFile = $process.LogFile
                $process.WaitForExit()
                if ($process.ExitCode -ne 0) { throw "编译失败（UBT 退出码 $($process.ExitCode)），详见本次编译日志。" }
            } finally { $process.Dispose() }
            $result.Message = "$target · $platform · $configuration 编译成功。"
        }
        { $_ -in 'Apply','Sync','Launch' } {
            $catalog = @()
            if ($plugins.Count -or $modules.Count) {
                if (!$target -or $platform -ne 'Win64') { throw '岗位包含禁用项，请先选择可用的 Win64 编辑器编译目标。' }
                $catalog = @(Get-QBCatalog $environment $target $configuration)
                $refs = Get-QBModuleReferences $environment $target $platform $configuration
                $projectModules = (Read-QBDescriptor $environment.ProjectFile).Modules
                $issues = @(Get-QBSelectionIssues $catalog $plugins $modules $refs @($projectModules.Name))
                if ($issues.Count) { throw ($issues -join [Environment]::NewLine) }
            }
            if ($action -eq 'Launch') {
                $exe = Get-QBEditorExecutable $environment $target $platform $configuration
                $log = [string]$request.LogFile
                if (!$log) { $log = Join-Path $environment.DataDir ('Logs/Editor-' + [guid]::NewGuid().ToString('N') + '.log') }
                [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($log))
                $arguments = @("-abslog=$log") + @(Get-QBTimingArguments $configuration @())
                $process = Start-QBEditor $environment $exe $catalog $plugins $modules $arguments $disableFile
                try { $result.ProcessId = $process.Id; $result.LogFile = $log } finally { $process.Dispose() }
                $result.Message = "编辑器已启动，PID $($result.ProcessId)。"
            } else {
                $active = Set-QBActiveProfile $environment $catalog $plugins $modules $disableFile
                $result.Message = "岗位已应用至 $($active.DisablePluginsFile)"
                if ($action -eq 'Sync') {
                    $result.IDEs = @(Update-QBExistingIdeProfiles $environment.ProjectFile $active.DisablePluginsFile)
                    $result.Message = (@(foreach ($ide in $result.IDEs) {
                        "$($ide.IDE) 匹配 $($ide.Matched) 项，更新 $($ide.Updated) 项。$($ide.Error)"
                    })) -join [Environment]::NewLine
                    if ($result.IDEs | Where-Object Error) { throw $result.Message }
                }
            }
        }
        { $_ -in 'Load','Catalog','Timing','Preferences' } { }
        default { throw "无法识别的启动器操作「$action」。" }
    }
    if ($action -in 'Preferences','Save','Apply','Sync','Build','Launch') {
        $selection = [ordered]@{ Target = $target; Configuration = $configuration; Platform = $platform; Profile = $profile }
        Write-QBProfileFile $preferences ($selection | ConvertTo-Json)
    }
    $result.Ok = $true
} catch {
    $result.Message = $_.Exception.Message
}

[IO.File]::WriteAllText($ResultFile, (ConvertTo-Json -InputObject $result -Depth 9 -Compress), $utf8)
if (!$result.Ok) { exit 1 }
