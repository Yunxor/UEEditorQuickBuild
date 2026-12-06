function Close-QBLogSource {
    if ($state.Log -and $state.Log.Reader) { $state.Log.Reader.Dispose() }
    $state.Log = $null
}

function Set-QBLogSource([string]$Path, [string]$Title) {
    Close-QBLogSource
    $state.Log = @{ Path = $Path; Reader = $null; Finished = $false; Buffer = [char[]]::new(32768) }
    $ui.LogTitle.Text = $Title
    $ui.LogButton.IsEnabled = $false
    if ($ui.LogText.Text.Length -and !$ui.LogText.Text.EndsWith([Environment]::NewLine[-1])) { $ui.LogText.AppendText([Environment]::NewLine) }
    $ui.LogText.AppendText("—— $Title ——" + [Environment]::NewLine)
}

function Read-QBLogTail([switch]$Final) {
    $log = $state.Log
    if (!$log -or $log.Finished) { return }
    if (!$log.Reader) {
        if (![IO.File]::Exists($log.Path)) { if ($Final) { $log.Finished = $true }; return }
        try {
            $stream = [IO.File]::Open($log.Path, 'Open', 'Read', [IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete)
            $log.Reader = [IO.StreamReader]::new($stream, [Text.UTF8Encoding]::new($false), $true)
        } catch [IO.IOException] { return }
        $ui.LogButton.IsEnabled = $true
    }
    # 日志突增时定位到最近的输出；完整记录仍在文件中。为 UTF-8 多字节内容保留解码器状态。
    $reader = $log.Reader
    if ($reader.BaseStream.Length - $reader.BaseStream.Position -gt 262144) {
        $reader.DiscardBufferedData()
        [void]$reader.BaseStream.Seek(-131072, [IO.SeekOrigin]::End)
        [void]$reader.ReadLine()
        $ui.LogText.AppendText("… 已跳至最近的输出 …" + [Environment]::NewLine)
    }
    $buffer = $log.Buffer
    do {
        $count = $reader.Read($buffer, 0, $buffer.Length)
        if ($count) { $ui.LogText.AppendText([string]::new($buffer,0,$count)) }
    } while ($Final -and $count -eq $buffer.Length)
    if ($count -or $Final) {
        if ($ui.LogText.Text.Length -gt 196608) { $ui.LogText.Text = $ui.LogText.Text.Substring($ui.LogText.Text.Length - 131072) }
        if ($ui.FollowLog.IsChecked) { $ui.LogText.ScrollToEnd() }
    }
    if ($Final) { $reader.Dispose(); $log.Reader = $null; $log.Finished = $true }
}
