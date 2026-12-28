#Requires -Version 7.0
# Public-safe live IPC smoke for already-projected product source only.
# Disposable runner; loopback TCP and unique local pipe; read-only request.
[CmdletBinding()]
param(
    [string] $RepositoryRoot = (Resolve-Path '.').Path,
    [string] $BuildRoot = 'build'
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$root = (Resolve-Path -LiteralPath $RepositoryRoot).Path
$bin = @(Get-ChildItem -LiteralPath (Join-Path $root $BuildRoot) -File -Recurse -Filter 'wininspectd.exe')
if ($bin.Count -ne 1) { throw "Expected one projected daemon, got $($bin.Count)." }
$work = Join-Path ([IO.Path]::GetTempPath()) ('wi-public-pipe-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $work -Force | Out-Null
$proc = $null
$pipe = $null
$form = $null
try {
    $expected = Get-Content (Join-Path $BuildRoot 'SHA256SUMS.txt') | Where-Object { $_ -match '/wininspectd\.exe$' }
    $digest = (Get-FileHash $bin[0].FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    if (@($expected).Count -ne 1 -or $expected.Split(' ')[0] -cne $digest) { throw 'Daemon checksum mismatch' }
    Write-Host "Daemon SHA256 $digest"
    $formPath = Join-Path $work 'fixture.ps1'
    @'
Add-Type -AssemblyName PresentationFramework
$window = [Windows.Window]::new()
$window.Title = 'Synthetic editor'
$window.Width = 380
$window.Height = 180
$panel = [Windows.Controls.StackPanel]::new()
$editor = [Windows.Controls.TextBox]::new()
$editor.Text = 'Example'
$save = [Windows.Controls.Button]::new()
$save.Content = 'Save'
[Windows.Automation.AutomationProperties]::SetAutomationId($editor, 'editor')
[Windows.Automation.AutomationProperties]::SetAutomationId($save, 'save')
[void]$panel.Children.Add($editor)
[void]$panel.Children.Add($save)
$window.Content = $panel
$window.Add_ContentRendered({
    $handle = [Windows.Interop.WindowInteropHelper]::new($window).Handle
    [IO.File]::WriteAllText((Join-Path $PSScriptRoot 'ready'), ('0x{0:X}' -f $handle.ToInt64()))
})
[void]$window.ShowDialog()
'@ | Set-Content -LiteralPath $formPath -Encoding ascii
    $form = Start-Process powershell.exe -ArgumentList "-NoProfile -STA -File `"$formPath`"" -PassThru
    $ready = Join-Path $work 'ready'
    for ($i=0; $i -lt 100; $i++) {
        if ($form.HasExited) { throw 'Fixture exited early' }
        if (Test-Path $ready) { break }
        Start-Sleep -Milliseconds 150
    }
    $target = [IO.File]::ReadAllText($ready)
    $form.Refresh()
    if ($target -cne ('0x{0:X}' -f $form.MainWindowHandle.ToInt64()) -or $target -eq '0x0') {
        throw 'Fixture handle mismatch'
    }
    $pipeName = 'wi-public-smoke-' + [Guid]::NewGuid().ToString('N')
    $cfgPath = Join-Path $work 'readonly-config.json'
    # Restrict configuration to loopback, disable discovery/updates/HTTP.
    @{
        config_version = 1
        bind = @(@{ address = '127.0.0.1'; family = 'ipv4' })
        port = 0
        http_port = 0
        https_port = 0
        tls_port = 0
        rendezvous = @()
        enable_update_check = $false
        enable_mdns = $false
        enable_discovery = $false
    } | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $cfgPath -Encoding utf8NoBOM

    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $bin[0].FullName
    $info.WorkingDirectory = $work
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.Environment['APPDATA'] = $work
    $info.Environment['WININSPECT_BIND'] = '127.0.0.1'
    foreach ($arg in @('--config', $cfgPath, '--headless', '--read-only',
                        '--no-clipboard', '--no-discovery', '--no-mdns',
                        '--bind', '127.0.0.1', '--ipv4',
                        '--port', '0', '--pipe-name', $pipeName)) {
        [void]$info.ArgumentList.Add($arg)
    }
    $proc = [Diagnostics.Process]::Start($info)
    if ($null -eq $proc) { throw 'Cannot launch projected daemon.' }

    # Only local named-pipe IPC; retry briefly while process initializes.
    $connected = $false
    for ($i = 0; $i -lt 25; $i++) {
        if ($proc.HasExited) { throw "Projected daemon exited before pipe readiness: $($proc.ExitCode)." }
        $pipe = [IO.Pipes.NamedPipeClientStream]::new(
            '.', $pipeName, [IO.Pipes.PipeDirection]::InOut,
            [IO.Pipes.PipeOptions]::Asynchronous)
        try {
            $pipe.Connect(300)
            $connected = $true
            break
        } catch [TimeoutException] {
            $pipe.Dispose()
            $pipe = $null
            Start-Sleep -Milliseconds 150
        }
    }
    if (-not $connected) { throw 'Projected daemon did not accept local named pipe within bounded readiness interval.' }
    $request = @{id='owned-form'; method='ui.inspect'; params=@{hwnd=$target; protocol_version='0.4.0'}} | ConvertTo-Json -Compress
    $payload = [Text.Encoding]::UTF8.GetBytes($request)
    if ($payload.Length -gt 4096) { throw 'Public fixture exceeded request cap.' }
    $header = [BitConverter]::GetBytes([uint32]$payload.Length)
    if (-not [BitConverter]::IsLittleEndian) { [Array]::Reverse($header) }
    $writeBudget = [Threading.CancellationTokenSource]::new(5000)
    try {
        $pipe.WriteAsync($header, 0, 4, $writeBudget.Token).GetAwaiter().GetResult()
        $pipe.WriteAsync($payload, 0, $payload.Length, $writeBudget.Token).GetAwaiter().GetResult()
        $pipe.FlushAsync($writeBudget.Token).GetAwaiter().GetResult()
    } finally {
        $writeBudget.Dispose()
    }

    function Read-Exact {
        param([IO.Stream] $Stream, [int] $Length)
        $bytes = [byte[]]::new($Length)
        $offset = 0
        $readBudget = [Threading.CancellationTokenSource]::new(5000)
        try {
            while ($offset -lt $Length) {
                $count = $Stream.ReadAsync($bytes, $offset, $Length - $offset,
                                           $readBudget.Token).GetAwaiter().GetResult()
                if ($count -le 0) { throw 'Unexpected end of local named-pipe frame.' }
                $offset += $count
            }
        } finally {
            $readBudget.Dispose()
        }
        return ,$bytes
    }
    $replyHeader = Read-Exact -Stream $pipe -Length 4
    if (-not [BitConverter]::IsLittleEndian) { [Array]::Reverse($replyHeader) }
    $length = [BitConverter]::ToUInt32($replyHeader, 0)
    if ($length -lt 2 -or $length -gt 65536) { throw "Unsafe public response length $length." }
    $reply = [Text.Encoding]::UTF8.GetString((Read-Exact -Stream $pipe -Length ([int]$length))) | ConvertFrom-Json -ErrorAction Stop
    $idMatches = ($reply.id -ceq 'owned-form')
    $isSuccess = ($reply.ok -is [bool] -and $reply.ok -and $reply.result -is [PSCustomObject])
    if (-not $idMatches -or -not $isSuccess) {
        # Privacy-minimized native evidence: never emit response result, ID,
        # error message, paths, machine identity or environment metadata.
        Write-Host "OBSERVED: named-pipe frame decoded; id_matched=$($idMatches.ToString().ToLowerInvariant()); ok=$($isSuccess.ToString().ToLowerInvariant())"
        throw 'Read-only inspection correlation or success failed'
    }
    if ($reply.result.target_epoch -cnotmatch '^v1:.+' -or $reply.result.target_epoch.Length -gt 192) {
        throw 'Invalid target epoch'
    }
    function Get-FixtureSelectors($nodes) {
        foreach ($node in $nodes) {
            if ($node.automation_id -cin @('editor','save')) { $node.automation_id }
            if ($node.PSObject.Properties['children']) { Get-FixtureSelectors $node.children }
        }
    }
    $ids = @(Get-FixtureSelectors $reply.result.elements)
    if ($ids.Count -ne 2 -or 'editor' -cnotin $ids -or 'save' -cnotin $ids) {
        throw 'Missing or duplicate fixture selectors'
    }
    Write-Host 'PASS correlated ui.inspect with epoch and exactly one editor and one save'
} finally {
    if ($null -ne $form) {
        if (-not $form.HasExited) { $form.Kill($true) }
        if (-not $form.WaitForExit(5000)) { throw 'Fixture cleanup timeout' }
        $form.Dispose()
    }
    if ($null -ne $pipe) {
        try { $pipe.Dispose() } catch { }
    }
    if ($null -ne $proc) {
        try {
            if (-not $proc.HasExited) { $proc.Kill($true) }
            [void]$proc.WaitForExit(5000)
        } finally { $proc.Dispose() }
    }
    if (Test-Path -LiteralPath $work) {
        Remove-Item -LiteralPath $work -Force -Recurse -ErrorAction SilentlyContinue
    }
}