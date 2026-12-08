# 仅改 Rider 已经保存的本地编辑器参数。编辑配置中的其他启动方式和工作区中的调试状态要按原文保留。
function Merge-QBRiderArguments([string]$Mandatory, [string]$Custom, [string]$DisableFile, [string]$ModulesFile, [string]$Configuration) {
    $texts = @($Mandatory, $Custom)
    $plugins = [Collections.Generic.List[string]]::new()
    $switches = [Collections.Generic.List[object]]::new()
    $hasModules = $false
    for ($part = 0; $part -lt $texts.Count; $part++) {
        # Rider 支持 -Key="含空格的值" 以及用双引号包住完整参数，两者都要识别，同时保留其他参数的原始写法。
        foreach ($token in [regex]::Matches($texts[$part], '(?:[^\s"]+|"(?:\\.|[^"\\])*")+')) {
            $arg = $token.Value
            if ($arg.StartsWith('"') -and $arg.EndsWith('"')) { $arg = $arg.Substring(1, $arg.Length - 2) }
            if ($arg -match '^-DisablePlugins=(.*)$') {
                $value = $Matches[1].Trim('"')
                foreach ($item in ($value -split ',')) {
                    if ($item -and $item -notin $plugins) { $plugins.Add($item) }
                }
                $switches.Add([pscustomobject]@{ Part = $part; Token = $token })
            } elseif ($arg -match '^-CmdLineFile=(.*)$' -and $Matches[1].Trim('"').Replace('/', '\') -eq $ModulesFile.Replace('/', '\')) {
                $hasModules = $true
            }
        }
    }
    if (-not ($plugins | Where-Object { $_.Replace('/', '\') -eq $DisableFile.Replace('/', '\') })) { $plugins.Add($DisableFile) }
    $value = $plugins -join ','
    if ($value -match '\s') { $value = '"' + $value + '"' }
    $disable = '-DisablePlugins=' + $value
    if ($switches.Count) {
        # FParse 只读第一个同名键。把已有列表合并到最先出现的位置，避免覆盖用户的禁用项。
        for ($i = $switches.Count - 1; $i -ge 0; $i--) {
            $hit = $switches[$i]
            $replacement = if ($i -eq 0) { $disable } else { '' }
            $texts[$hit.Part] = $texts[$hit.Part].Remove($hit.Token.Index, $hit.Token.Length).Insert($hit.Token.Index, $replacement)
        }
    } else {
        $texts[1] = ($texts[1] + ' ' + $disable).TrimStart()
    }
    if (!$hasModules) {
        $moduleValue = if ($ModulesFile -match '\s') { '"' + $ModulesFile + '"' } else { $ModulesFile }
        $texts[1] = ($texts[1] + ' -CmdLineFile=' + $moduleValue).TrimStart()
    }
    $tokens = @(for ($part = 0; $part -lt $texts.Count; $part++) {
        foreach ($token in [regex]::Matches($texts[$part], '(?:[^\s"]+|"(?:\\.|[^"\\])*")+')) { [pscustomobject]@{ Part = $part; Match = $token } }
    })
    $timing = Get-QBIdeTimingChange $Configuration @($tokens | ForEach-Object { $_.Match.Value })
    if ($timing.Start -lt 0) {
        if ($timing.Arguments.Count) { $texts[1] = ($texts[1] + ' ' + ($timing.Arguments -join ' ')).TrimStart() }
    } elseif ($timing.Arguments.Count) {
        $path = $tokens[$timing.Start+1]
        $texts[$path.Part] = $texts[$path.Part].Remove($path.Match.Index, $path.Match.Length).Insert($path.Match.Index, $timing.Arguments[1])
    } else {
        for ($i = $timing.Start + 3; $i -ge $timing.Start; $i--) {
            $owned = $tokens[$i]
            $start = $owned.Match.Index; $length = $owned.Match.Length
            if ($start -gt 0 -and $texts[$owned.Part][$start-1] -eq ' ') { $start--; $length++ }
            $texts[$owned.Part] = $texts[$owned.Part].Remove($start, $length)
        }
    }
    $texts
}

function Update-QBRiderProfiles {
    param([Parameter(Mandatory)][string]$ProjectFile, [Parameter(Mandatory)][string]$DisablePluginsFile, [switch]$PassThru)

    Add-Type -AssemblyName System.Xml.Linq
    $project = [IO.Path]::GetFullPath($ProjectFile)
    $projectDir = [IO.Path]::GetDirectoryName($project)
    $disable = [IO.Path]::GetFullPath($DisablePluginsFile)
    $modulesFile = Join-Path $projectDir 'Saved\UEEditorQuickBuild\EditorModules.txt'
    $idea = Join-Path $projectDir '.idea'
    $run = Join-Path $projectDir '.run'
    $files = @(if ([IO.Directory]::Exists($idea)) {
        Get-ChildItem -LiteralPath $idea -Recurse -File -Filter '*.xml' | Where-Object { $_.Name -eq 'workspace.xml' -or $_.Directory.Name -eq 'runConfigurations' }
    }; if ([IO.Directory]::Exists($run)) { Get-ChildItem -LiteralPath $run -Recurse -File -Filter '*.run.xml' })
    $inspected = 0
    $matched = 0
    $changed = 0
    $fileErrors = [Collections.Generic.List[string]]::new()
    foreach ($file in $files) { try {
        $original = [IO.File]::ReadAllBytes($file.FullName)
        $reader = [IO.StreamReader]::new([IO.MemoryStream]::new($original), [Text.UTF8Encoding]::new($false, $true), $true)
        try { $text = $reader.ReadToEnd(); $encoding = $reader.CurrentEncoding } finally { $reader.Dispose() }
        $xml = [Xml.Linq.XDocument]::Parse($text, [Xml.Linq.LoadOptions]::SetLineInfo)
        $xpath = '//component[@name="RunManager" or @name="ProjectRunConfigurationManager"]/configuration[@type="Uproject" or @type="CppProject"]' +
                 '/*[starts-with(local-name(),"configuration_")][option[@name="PLATFORM" and (@value="Win64" or @value="x64")]]' +
                 '[option[@name="CURRENT_LAUNCH_PROFILE" and @value="Local"]][option[@name="CONFIGURATION" and contains(@value,"Editor")]]'
        $changes = [Collections.Generic.List[object]]::new()
        $changedSlots = 0
        foreach ($slot in [Xml.XPath.Extensions]::XPathSelectElements($xml, $xpath)) {
            $options = @{}
            foreach ($option in $slot.Elements('option')) { $options[[string]$option.Attribute('name').Value] = $option }
            $exe = $options['EXECUTABLE_PATH']
            if ($options.CONFIGURATION.Attribute('value').Value -notmatch '(?:^|\s)Editor$' -or !$exe -or $exe.Attribute('value').Value -match '-Cmd\.exe$' -or
                $exe.Attribute('value').Value -notmatch '(?i)(?:^|[/\\])[^/\\]*Editor(?:-Win64-[\w-]+)?\.exe$') { continue }
            # 统计本机 Win64 Editor 候选槽位，Rider 为引擎工具自动生成的大量 Program 配置不计入检查数。
            $inspected++
            $owner = $options['PROJECT_FILE_PATH']
            if (!$owner) { $owner = [Xml.XPath.Extensions]::XPathSelectElement($slot.Parent, 'option[@name="PROJECT_FILE_PATH" or @name="DEFAULT_PROJECT_PATH"]') }
            $mandatory = $options['MANDATORY_PROGRAM_PARAMETERS']
            $custom = $options['CUSTOM_PROGRAM_PARAMETERS']
            $mandatoryValue = if ($mandatory) { [string]$mandatory.Attribute('value').Value } else { '' }
            $customValue = if ($custom) { [string]$custom.Attribute('value').Value } else { '' }
            $tokens = [regex]::Matches(($mandatoryValue + ' ' + $customValue), '(?:[^\s"]+|"(?:\\.|[^"\\])*")+')
            if ($tokens | Where-Object { $_.Value.Trim('"') -match '^-(?:game$|server$|run=)' } | Select-Object -First 1) { continue }
            $ownerPath = if ($owner) { $owner.Attribute('value').Value.Replace('$PROJECT_DIR$', $projectDir) } else { '' }
            $argProject = $tokens | ForEach-Object { $_.Value.Trim('"') } | Where-Object { $_ -match '\.uproject$' -and $_ -notmatch '^-' } | Select-Object -First 1
            if ($argProject) { $argProject = $argProject.Replace('$PROJECT_DIR$', $projectDir) }
            if ($argProject -and [IO.Path]::IsPathRooted($argProject) -and [IO.Path]::GetFullPath($argProject) -ne $project) { continue }
            $uproject = if ($ownerPath -match '\.uproject$') { $ownerPath } else { $argProject }
            if (!$uproject -or ![IO.Path]::IsPathRooted($uproject) -or [IO.Path]::GetFullPath($uproject) -ne $project) { continue }
            $matched++
            $configuration = ($options.CONFIGURATION.Attribute('value').Value -split '\s+')[0]
            $new = @(Merge-QBRiderArguments $mandatoryValue $customValue $disable $modulesFile $configuration)
            $priorCount = $changes.Count
            for ($i = 0; $i -lt 2; $i++) {
                $node = @($mandatory, $custom)[$i]
                $old = @($mandatoryValue, $customValue)[$i]
                if ($old -ceq $new[$i]) { continue }
                $value = [Security.SecurityElement]::Escape($new[$i]).Replace("`r",'&#13;').Replace("`n",'&#10;').Replace("`t",'&#9;')
                if ($node -and $node.Attribute('value')) {
                    $where = [Xml.IXmlLineInfo]$node.Attribute('value')
                    $changes.Add([pscustomobject]@{ Line = $where.LineNumber; Column = $where.LinePosition; Value = $value; Kind = 'Value' })
                } elseif ($node) {
                    $where = [Xml.IXmlLineInfo]$node
                    $changes.Add([pscustomobject]@{ Line = $where.LineNumber; Column = $where.LinePosition + $node.Name.LocalName.Length; Value = $value; Kind = 'Attribute' })
                } elseif (!$node -and $i -eq 1) {
                    # 只有真正存在的配置才补上参数字段，保持最前面 option 元素的原有缩进。
                    $where = [Xml.IXmlLineInfo]($slot.Elements('option') | Select-Object -First 1)
                    $changes.Add([pscustomobject]@{ Line = $where.LineNumber; Column = $where.LinePosition - 1; Value = $value; Kind = 'Field' })
                }
            }
            if ($changes.Count -gt $priorCount) { $changedSlots++ }
        }
        if (!$changes.Count) { continue }
        $offsets = [Collections.Generic.List[int]]::new()
        $offsets.Add(0)
        foreach ($lineBreak in [regex]::Matches($text, '\r\n?|\n')) { $offsets.Add($lineBreak.Index + $lineBreak.Length) }
        $attr = [regex]'(?s)\Gvalue\s*=\s*(?<q>["''])(?<s>.*?)\k<q>'
        $builder = [Text.StringBuilder]::new($text)
        foreach ($edit in ($changes | Sort-Object Line, Column -Descending)) {
            $lineStart = $offsets[$edit.Line - 1]
            $start = $lineStart + $edit.Column - 1
            if ($edit.Kind -eq 'Field') {
                $prefix = $text.Substring($lineStart, $start - $lineStart)
                $separator = ''
                if ($prefix -match '^\s*$' -and $lineStart -gt 0) {
                    $break = if ($lineStart -ge 2 -and $text.Substring($lineStart - 2, 2) -eq "`r`n") { "`r`n" } else { [string]$text[$lineStart - 1] }
                    $separator = $break + $prefix
                }
                [void]$builder.Insert($start, '<option name="CUSTOM_PROGRAM_PARAMETERS" value="' + $edit.Value + '" />' + $separator)
            } elseif ($edit.Kind -eq 'Attribute') {
                [void]$builder.Insert($start, ' value="' + $edit.Value + '"')
            } else {
                $match = $attr.Match($text, $start)
                if (!$match.Success) { throw "无法定位 Rider 参数字段，已保留原配置：$($file.FullName)（第 $($edit.Line) 行）。" }
                $v = $match.Groups['s']
                [void]$builder.Remove($v.Index, $v.Length).Insert($v.Index, $edit.Value)
            }
        }
        # Rider 可能在保存工程状态。对当前快照加写入互斥并核对摘要，再用同目录文件替换，保持原始编码和行尾。
        $guard = [IO.File]::Open($file.FullName, [IO.FileMode]::Open, [IO.FileAccess]::Read, ([IO.FileShare]::Read -bor [IO.FileShare]::Delete))
        try {
            $hash = [Security.Cryptography.SHA256]::Create()
            try { $same = [Convert]::ToBase64String($hash.ComputeHash($original)) -ceq [Convert]::ToBase64String($hash.ComputeHash($guard)) } finally { $hash.Dispose() }
            if (!$same) { throw "Rider 正在更新 $($file.FullName)，请重新执行启动配置同步。" }
            $pending = "$($file.FullName).$([Guid]::NewGuid().ToString('N')).tmp"
            [IO.File]::WriteAllText($pending, $builder.ToString(), $encoding)
            [IO.File]::Replace($pending, $file.FullName, [System.Management.Automation.Language.NullString]::Value)
        } finally { $guard.Dispose() }
        $changed += $changedSlots
    } catch {
        if (!$PassThru) { throw }
        $fileErrors.Add("$($file.FullName)：$($_.Exception.GetBaseException().Message)")
    }
    }
    if ($PassThru) {
        return [pscustomobject]@{ IDE = 'Rider'; Files = $files.Count; Inspected = $inspected; Matched = $matched; Updated = $changed
            Skipped = $inspected - $matched; Error = $fileErrors -join [Environment]::NewLine }
    }
    return $changed
}
