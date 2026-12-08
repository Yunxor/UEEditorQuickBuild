# 独立读取器处理 UE 的原生二进制 Trace，窗口只接收启动区间内的模块独占毫秒数。
function Get-QBEditorLogStart($Environment) {
    $projectName = [IO.Path]::GetFileNameWithoutExtension($Environment.ProjectFile)
    $logs = @(Get-ChildItem -LiteralPath (Join-Path $Environment.ProjectDir 'Saved/Logs') -Filter '*.log' -File -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -match ('^(?:' + [regex]::Escape($projectName) + '(?:[_-]\d+|-backup-[\d.-]+)?|UEEditorQuickBuild-IDE-.+)\.log$') })
    $logs += @(Get-ChildItem -LiteralPath (Join-Path $Environment.DataDir 'Logs') -Filter 'Editor*.log' -File -Recurse -ErrorAction SilentlyContinue)
    $last = $null
    foreach ($file in ($logs | Sort-Object LastWriteTime -Descending)) {
        if ($last -and $file.LastWriteTime -lt $last.Start) { break }
        try { $stream = [IO.FileStream]::new($file.FullName, 'Open', 'Read', ([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete)) } catch [IO.IOException] { continue }
        $reader = [IO.StreamReader]::new($stream)
        try {
            $started = [datetime]::MinValue
            $traceName = ''
            $argsLine = ''
            for ($i = 0; $i -lt 80 -and $null -ne ($line = $reader.ReadLine()); ++$i) {
                if ($line -match '^Log file open, (.+)$') {
                    [void][datetime]::TryParseExact($Matches[1].Trim(), 'MM/dd/yy HH:mm:ss', [cultureinfo]::InvariantCulture, 'AllowWhiteSpaces', [ref]$started)
                } elseif ($line -match 'Trace started \(writing to file "([^"]+)"') {
                    $traceName = [IO.Path]::GetFullPath($Matches[1])
                } elseif ($line -match 'Metadata set\s*:\s*commandline="(.*)"') {
                    $argsLine = $Matches[1]
                }
            }
            if ($started -eq [datetime]::MinValue -or $argsLine -match '(?:^|\s)-run=') { continue }
            if (!$last -or $started -gt $last.Start) {
                $last = [pscustomobject]@{ Start = $started; Trace = $traceName; Arguments = $argsLine; Path = $file.FullName }
            }
        } finally { $reader.Dispose() }
    }
    $last
}

function Get-QBLastTiming($Environment) {
    $root = Join-Path $Environment.ProjectDir 'Saved/Profiling/UEEditorQuickBuild'
    $cache = Join-Path $Environment.DataDir 'Timings'
    $namePattern = '^\d{8}_\d{6}(?:_[0-9A-Fa-f]{6,8})?$'
    $records = @{}
    $lastLog = Get-QBEditorLogStart $Environment
    foreach ($source in @(@{ Path = $root; Filter = '*.utrace' }, @{ Path = $cache; Filter = '*.json' })) {
        foreach ($config in (Get-ChildItem -LiteralPath $source.Path -Directory -ErrorAction SilentlyContinue)) {
            if ($config.Name -notmatch '^(Debug|DebugGame|Development|Shipping|Test|Unknown)$') { continue }
            foreach ($file in (Get-ChildItem -LiteralPath $config.FullName -Filter $source.Filter -File)) {
                if ($file.BaseName -notmatch $namePattern) { continue }
                $key = $config.Name + '/' + $file.BaseName
                if (!$records.ContainsKey($key)) {
                    $started = [datetime]::ParseExact($file.BaseName.Substring(0,15), 'yyyyMMdd_HHmmss', [cultureinfo]::InvariantCulture)
                    if ($file.BaseName.Length -gt 16) { $started = $started.AddTicks([Convert]::ToInt64($file.BaseName.Substring(16),16)) }
                    $records[$key] = @{ Key = $key; Start = $started; Configuration = $config.Name; Trace = $null; Summary = $null }
                }
                if ($source.Filter -eq '*.utrace') { $records[$key].Trace = $file.FullName } else { $records[$key].Summary = $file.FullName }
            }
        }
    }
    $result = [ordered]@{ Status = 'NoSample'; Configuration = ''; SampleTime = ''; Modules = @{}; DisabledPlugins = @()
        PreviousSampleTime = ''; PreviousConfiguration = ''; PreviousModules = @{} }
    $latest = $null
    $complete = $null
    $sawNewerLog = $false
    foreach ($entry in ($records.Values | Sort-Object { $_.Start } -Descending)) {
        $tracePath = Join-Path $root ($entry.Key + '.utrace')
        if ($entry.Summary) {
            $summary = [IO.File]::ReadAllText($entry.Summary) | ConvertFrom-Json
        } else {
            $modules = @{}
            $info = [Diagnostics.ProcessStartInfo]::new()
            $info.FileName = Join-Path $PSScriptRoot 'QuickBuildTrace.exe'
            $info.Arguments = '"' + $entry.Trace + '"'
            $info.UseShellExecute = $false
            $info.CreateNoWindow = $true
            $info.RedirectStandardOutput = $true
            $info.StandardOutputEncoding = [Text.Encoding]::UTF8
            $bin = Join-Path $Environment.EngineRoot 'Engine/Binaries'
            $info.EnvironmentVariables['PATH'] = "$bin/Win64;$bin/ThirdParty/Windows/WinPixEventRuntime/x64;" + $info.EnvironmentVariables['PATH']
            $reader = [Diagnostics.Process]::Start($info)
            try {
                while ($null -ne ($line = $reader.StandardOutput.ReadLine())) {
                    $parts = $line.Split([char]9)
                    if ($parts.Length -eq 2) { $modules[$parts[0]] = [double]::Parse($parts[1], [cultureinfo]::InvariantCulture) }
                }
                $reader.WaitForExit()
                $status = switch ($reader.ExitCode) { 0 { 'Complete' }; 2 { 'Running' }; 3 { 'Incomplete' }; default { 'Unavailable' } }
            } finally { $reader.Dispose() }
            $disabled = @()
            # 只有当 UE 使用的名单仍与启动时一致才取其内容，避免把后续岗位选择误当成历史记录。
            if ($lastLog -and $lastLog.Trace -eq $tracePath) {
                $commands = $lastLog.Arguments
                if ($commands -match '(?i)-CmdLineFile=(?:"([^"]+)"|([^\s"]+))') {
                    $argsFile = $Matches[1] + $Matches[2]
                    if (![IO.Path]::IsPathRooted($argsFile)) { $argsFile = Join-Path $Environment.ProjectDir $argsFile }
                    if ([IO.File]::Exists($argsFile) -and [IO.File]::GetLastWriteTime($argsFile) -le $entry.Start) {
                        $commands += ' ' + [IO.File]::ReadAllText($argsFile)
                    }
                }
                if ($commands -match '(?i)-DisablePlugins=(?:"([^"]+)"|([^\s"]+))') {
                    $listFile = $Matches[1] + $Matches[2]
                    if (![IO.Path]::IsPathRooted($listFile)) { $listFile = Join-Path $Environment.ProjectDir $listFile }
                    if ([IO.File]::Exists($listFile) -and [IO.File]::GetLastWriteTime($listFile) -le $entry.Start) {
                        $disabled = @([IO.File]::ReadAllLines($listFile) | ForEach-Object { $_.Trim() } | Where-Object { $_ })
                    }
                }
            }
            $summary = [pscustomobject]@{ Status = $status; Modules = $modules; DisabledPlugins = $disabled }
            if ($status -in @('Complete','Incomplete')) {
                $summaryPath = Join-Path $cache ($entry.Key + '.json')
                Write-QBProfileFile $summaryPath (ConvertTo-Json $summary -Depth 4 -Compress)
            }
        }
        if (!$latest) {
            $latest = $entry
            # 日志可能比 Trace 晚一秒打开；直接用日志中的 Trace 路径识别同一进程，普通 IDE 启动则单独显示。
            $sawNewerLog = $lastLog -and $lastLog.Trace -ne $tracePath -and $lastLog.Start -gt $entry.Start
            if (!$sawNewerLog) {
                $result.Status = $summary.Status
                $result.Configuration = $entry.Configuration
                $result.SampleTime = $entry.Start.ToString('yyyy-MM-dd HH:mm:ss')
                $result.Modules = $summary.Modules
                $result.DisabledPlugins = @($summary.DisabledPlugins)
            }
        }
        if (!$complete -and $summary.Status -eq 'Complete') {
            $complete = $entry
            if ($result.Status -ne 'Complete') {
                $result.PreviousSampleTime = $entry.Start.ToString('yyyy-MM-dd HH:mm:ss')
                $result.PreviousConfiguration = $entry.Configuration
                $result.PreviousModules = $summary.Modules
            }
        }
        # 新旧状态只需最近一次有效采样；历史二进制录制仍可在 Insights 中复核。
        if ($complete) { break }
    }
    if ($lastLog -and (!$latest -or $sawNewerLog)) {
        $result.SampleTime = $lastLog.Start.ToString('yyyy-MM-dd HH:mm:ss')
        $ended = $false
        $initialized = $false
        $stream = [IO.FileStream]::new($lastLog.Path, 'Open', 'Read', ([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
        $reader = [IO.StreamReader]::new($stream)
        try {
            while ($null -ne ($line = $reader.ReadLine())) {
                if ($line -match 'LogUnrealEdMisc:.*Total Editor Startup Time') { $initialized = $true; break }
                if ($line -match 'Log file closed|Fatal error:|LogPluginManager: Error: Unable to load') { $ended = $true; break }
            }
        } finally { $reader.Dispose() }
        if ($ended -and !$initialized) { $result.Status = 'Incomplete' }
    }
    [pscustomobject]$result
}
