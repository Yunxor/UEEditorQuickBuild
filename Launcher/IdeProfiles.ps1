# JSONC 配置常含注释、尾逗号和 IDE 扩展字段。记录值在原文中的位置，只改匹配运行项的启动参数。
function Read-QBJsonNode($Cursor) {
    $token = $Cursor.Tokens[$Cursor.Index++]
    if (!$token) { throw 'JSONC 文件意外结束。' }
    $node = @{ Start = $token.Index; End = $token.Index + $token.Length }
    if ($token.Value -eq '{' -or $token.Value -eq '[') {
        $object = $token.Value -eq '{'
        $node.IsObject = $object
        $node.IsArray = !$object
        $close = if ($object) { '}' } else { ']' }
        $node.Fields = @{}
        $node.Items = [Collections.Generic.List[object]]::new()
        while ($Cursor.Tokens[$Cursor.Index].Value -ne $close) {
            $key = $null
            if ($object) {
                $fieldToken = $Cursor.Tokens[$Cursor.Index++]
                if (!$fieldToken -or !$fieldToken.Value.StartsWith('"') -or $Cursor.Tokens[$Cursor.Index++].Value -ne ':') { throw 'JSONC 属性无效。' }
                $key = ConvertFrom-Json -InputObject $fieldToken.Value
            }
            $child = Read-QBJsonNode $Cursor
            $node.Items.Add($child)
            if ($object) { $node.Fields[$key] = $child }
            if ($Cursor.Tokens[$Cursor.Index].Value -eq ',') { $child.Comma = $Cursor.Tokens[$Cursor.Index++].Index }
            elseif ($Cursor.Tokens[$Cursor.Index].Value -ne $close) { throw 'JSONC 缺少分隔符。' }
        }
        $node.End = $Cursor.Tokens[$Cursor.Index++].Index + 1
    } elseif ($token.Value.StartsWith('"')) { $node.Value = ConvertFrom-Json -InputObject $token.Value }
    elseif ($token.Value -cnotmatch '^(?:false|true|null|-?(?:0|[1-9]\d*)(?:\.\d+)?(?:[Ee][+-]?\d+)?)$') { throw 'JSONC 值无效。' }
    return $node
}

function Update-QBVSCodeFile([string]$File, [string]$ProjectFile, [string]$DisablePluginsFile, [string]$ModuleFile) {
    $original = [IO.File]::ReadAllBytes($File)
    $reader = [IO.StreamReader]::new([IO.MemoryStream]::new($original), [Text.UTF8Encoding]::new($false, $true), $true)
    try { $text = $reader.ReadToEnd(); $encoding = $reader.CurrentEncoding } finally { $reader.Dispose() }
    $tokens = @([regex]::Matches($text, '"(?:\\.|[^"\\])*"|//[^\r\n]*|/\*[\s\S]*?\*/|[{}\[\]:,]|[^\s{}\[\]:,]+') | Where-Object { !$_.Value.StartsWith('//') -and !$_.Value.StartsWith('/*') })
    $cursor = @{ Tokens = $tokens; Index = 0 }
    $root = Read-QBJsonNode $cursor
    if (!$root.IsObject -or $cursor.Index -ne $tokens.Count) { throw 'JSONC 顶层必须是单个对象。' }
    $workspace = $File.EndsWith('.code-workspace', [StringComparison]::OrdinalIgnoreCase)
    $launch = if ($workspace) { $root.Fields['launch'] } else { $root }
    $counts = [pscustomobject]@{ Inspected = 0; Matched = 0; Updated = 0 }
    if (!$launch -or !$launch.Fields -or !$launch.Fields['configurations']) { return $counts }
    if (!$launch.Fields['configurations'].IsArray) { throw 'launch.configurations 应为数组。' }
    $counts.Inspected = $launch.Fields['configurations'].Items.Count
    $projectDir = [IO.Path]::GetDirectoryName($ProjectFile)
    $fileDir = [IO.Path]::GetDirectoryName($File)
    $folders = @{}
    $defaultFolder = $projectDir
    if ($workspace) {
        $defaultFolder = $null
        foreach ($folder in $root.Fields['folders'].Items) {
            $folderPath = $folder.Fields['path'].Value
            if (!$folderPath -or $folderPath -match '\$\{') { continue }
            $absolute = [IO.Path]::GetFullPath([IO.Path]::Combine($fileDir,$folderPath)).TrimEnd('\','/')
            $folderName = $folder.Fields['name'].Value
            if (!$folderName) { $folderName = [IO.Path]::GetFileName($absolute) }
            $folders[$folderName] = $absolute
            if (!$defaultFolder) { $defaultFolder = $absolute }
        }
    }
    $edits = [Collections.Generic.List[object]]::new()
    foreach ($config in $launch.Fields['configurations'].Items) {
        $fields = $config.Fields
        if (!$fields -or $fields['request'].Value -ne 'launch' -or $fields['type'].Value -notin 'cppvsdbg','cppdbg','lldb') { continue }
        $overrides = $fields['windows']
        $program = $fields['program'].Value
        $argsNode = $fields['args']
        $cwd = $fields['cwd'].Value
        if ($overrides) {
            if ($overrides.Fields['program']) { $program = $overrides.Fields['program'].Value }
            if ($overrides.Fields['args']) { $argsNode = $overrides.Fields['args'] }
            if ($overrides.Fields['cwd']) { $cwd = $overrides.Fields['cwd'].Value }
        }
        if (!$argsNode.IsArray -or $program -notmatch '(?:^|[/\\])(?:UnrealEditor|UE4Editor)(?:-Win64-\w+)?\.exe$') { continue }
        $values = @($argsNode.Items | ForEach-Object { [string]$_.Value })
        if ($values -match '^-(?:game|server|run(?:=|$))$|^-run=') { continue }
        $projectArguments = @($values | Where-Object { $_ -match '\.uproject"?$' })
        if ($projectArguments.Count -ne 1) { continue }
        $arg = ($projectArguments[0] -replace '^-project=', '').Trim('"')
        foreach ($name in $folders.Keys) { $arg = $arg.Replace(('${workspaceFolder:' + $name + '}'),$folders[$name]) }
        if ($defaultFolder) { $arg = $arg.Replace('${workspaceFolder}',$defaultFolder).Replace('${workspaceRoot}',$defaultFolder) }
        if ($arg -match '\$\{') { continue }
        if (![IO.Path]::IsPathRooted($arg)) {
            $base = $defaultFolder
            if ($cwd) {
                $base = $cwd
                foreach ($name in $folders.Keys) { $base = $base.Replace(('${workspaceFolder:' + $name + '}'),$folders[$name]) }
                if ($defaultFolder) { $base = $base.Replace('${workspaceFolder}',$defaultFolder).Replace('${workspaceRoot}',$defaultFolder) }
            }
            if (!$base -or $base -match '\$\{' -or ![IO.Path]::IsPathRooted($base)) { continue }
            $arg = [IO.Path]::Combine($base,$arg)
        }
        $belongs = [IO.Path]::GetFullPath($arg) -eq $ProjectFile
        if (!$belongs) { continue }
        $counts.Matched++
        # 调试适配器可能给整个参数加引号，而 UE 要求引号在等号后。让 IDE 传无空格的工程相对响应文件，由 UE 展开绝对路径。
        $disable = @($argsNode.Items | Where-Object { $_.Value -match '^-DisablePlugins=' })
        $relative = 'Saved/UEEditorQuickBuild/ActiveEditor.txt'
        if ($disable.Count) {
            $entries = @(foreach ($item in $disable) { $item.Value.Substring('-DisablePlugins='.Length).Trim('"') -split ',' | Where-Object { $_ } })
            $combined = (@($entries | Where-Object { $_ -ne $DisablePluginsFile }) + $DisablePluginsFile) -join ','
            $key = Get-QBProfileHash ($entries -join ',')
            $relative = "Saved/UEEditorQuickBuild/IDE/VSCode-$key.txt"
            $filePath = Join-Path $projectDir $relative
            $content = '-DisablePlugins="' + $combined + '" -CmdLineFile="' + $ModuleFile + '"'
            if (![IO.File]::Exists($filePath) -or [IO.File]::ReadAllText($filePath) -cne $content) { Write-QBProfileFile $filePath $content }
        }
        $managed = $argsNode.Items | Where-Object { $_.Value -match '^-CmdLineFile=Saved/UEEditorQuickBuild/(?:ActiveEditor|IDE/VSCode-[0-9a-f]+)\.txt$' } | Select-Object -First 1
        $argument = '-CmdLineFile=' + $relative
        $quoted = ConvertTo-Json $argument -Compress
        $priorCount = $edits.Count
        $append = [Collections.Generic.List[string]]::new()
        if ($managed) {
            if ($managed.Value -cne $argument) { $edits.Add(@{ At = $managed.Start; Size = $managed.End - $managed.Start; Text = $quoted }) }
        } elseif ($disable.Count) {
            # FParse 采用第一次出现的名单。保留用户原参数，在它之前展开已合并的名单。
            $edits.Add(@{ At = $disable[0].Start; Size = 0; Text = $quoted + ', ' })
        } else {
            $append.Add($quoted)
        }
        $configuration = 'Development'
        if ($program -match '-Win64-(DebugGame|Debug|Development|Test|Shipping)\.exe$') { $configuration = $Matches[1] }
        elseif ($values -contains '-debug') { $configuration = 'DebugGame' }
        $timing = Get-QBIdeTimingChange $configuration $values
        if ($timing.Start -lt 0) {
            foreach ($arg in $timing.Arguments) { $append.Add((ConvertTo-Json $arg -Compress)) }
        } elseif ($timing.Arguments.Count) {
            $path = $argsNode.Items[$timing.Start+1]
            $edits.Add(@{ At = $path.Start; Size = $path.End - $path.Start; Text = (ConvertTo-Json $timing.Arguments[1] -Compress) })
        } else {
            $tail = $timing.Start + 4 -eq $argsNode.Items.Count
            for ($i = $timing.Start; $i -lt $timing.Start + 4; $i++) {
                $node = $argsNode.Items[$i]
                $edits.Add(@{ At = $node.Start; Size = $node.End - $node.Start; Text = '' })
                # 删除每项自己的分隔符，保留值之间用户添加的 JSONC 注释及原有尾逗号习惯。
                $separator = if ($tail) { $argsNode.Items[$i-1].Comma } else { $node.Comma }
                $edits.Add(@{ At = $separator; Size = 1; Text = '' })
            }
        }
        if ($append.Count) {
            $last = $argsNode.Items[$argsNode.Items.Count - 1]
            $edits.Add(@{ At = $last.End; Size = 0; Text = ', ' + ($append -join ', ') })
        }
        if ($edits.Count -gt $priorCount) { $counts.Updated++ }
    }
    if ($edits.Count) {
        $updated = $text
        foreach ($e in ($edits | Sort-Object { $_.At } -Descending)) { $updated = $updated.Remove($e.At,$e.Size).Insert($e.At,$e.Text) }
        $guard = [IO.File]::Open($File, 'Open', 'Read', [IO.FileShare]::Read -bor [IO.FileShare]::Delete)
        try {
            $hash = [Security.Cryptography.SHA256]::Create()
            try { $same = [Convert]::ToBase64String($hash.ComputeHash($original)) -ceq [Convert]::ToBase64String($hash.ComputeHash($guard)) } finally { $hash.Dispose() }
            if (!$same) { throw "配置刚被修改，请重新同步启动配置：$File" }
            $temp = "$File.$([guid]::NewGuid().ToString('N')).tmp"
            [IO.File]::WriteAllText($temp,$updated,$encoding)
            [IO.File]::Replace($temp,$File,[Management.Automation.Language.NullString]::Value)
        } finally { $guard.Dispose() }
    }
    return $counts
}

function Update-QBExistingIdeProfiles([string]$ProjectFile, [string]$DisablePluginsFile) {
    $ProjectFile = [IO.Path]::GetFullPath($ProjectFile)
    $dir = [IO.Path]::GetDirectoryName($ProjectFile)
    $modules = Join-Path $dir 'Saved\UEEditorQuickBuild\EditorModules.txt'
    try {
        . ([Management.Automation.WildcardPattern]::Escape((Join-Path $PSScriptRoot 'Rider.ps1')))
        Update-QBRiderProfiles -ProjectFile $ProjectFile -DisablePluginsFile $DisablePluginsFile -PassThru
    } catch {
        [pscustomobject]@{ IDE = 'Rider'; Files = 0; Inspected = 0; Matched = 0; Updated = 0; Skipped = 0; Error = $_.Exception.Message }
    }
    $result = [pscustomobject]@{ IDE = 'VS Code'; Files = 0; Inspected = 0; Matched = 0; Updated = 0; Skipped = 0; Error = '' }
    $errors = [Collections.Generic.List[string]]::new()
    $files = @((Join-Path $dir '.vscode\launch.json'))
    try { $files += [IO.Directory]::GetFiles($dir, '*.code-workspace') } catch { $errors.Add("$dir · $($_.Exception.Message)") }
    foreach ($file in $files) {
        if (![IO.File]::Exists($file)) { continue }
        $result.Files++
        try {
            $counts = Update-QBVSCodeFile $file $ProjectFile $DisablePluginsFile $modules
            $result.Inspected += $counts.Inspected
            $result.Matched += $counts.Matched
            $result.Updated += $counts.Updated
        } catch { $errors.Add("$file · $($_.Exception.Message)") }
    }
    $result.Skipped = $result.Inspected - $result.Matched
    $result.Error = $errors -join [Environment]::NewLine
    $result
}
