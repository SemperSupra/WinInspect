#Requires -Version 5.1
if ($PSVersionTable.PSEdition -eq 'Core') {
    # Use the Windows Desktop UI Automation client and its Win32 proxies.
    powershell.exe -NoProfile -NonInteractive -STA -Command '& ([scriptblock]::Create([IO.File]::ReadAllText((Resolve-Path scripts/gui-accessibility.ps1).Path)))'
    exit $LASTEXITCODE
}
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes,UIAutomationClientsideProviders
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class OwnedGui {
    [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr h, int id);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint msg, IntPtr key, IntPtr arg);
    [DllImport("user32.dll")] public static extern IntPtr SendMessageTimeoutW(IntPtr h, uint msg, IntPtr key, IntPtr arg, uint flags, uint ms, out IntPtr result);
}
'@
[Windows.Automation.ClientSettings]::RegisterClientSideProviderAssembly(
    (New-Object System.Reflection.AssemblyName('UIAutomationClientsideProviders, Version=4.0.0.0, Culture=neutral, PublicKeyToken=31bf3856ad364e35')))
Write-Host "Desktop session $([Diagnostics.Process]::GetCurrentProcess().SessionId)"
$reference = @'
Add-Type @"
using System;
using System.Runtime.InteropServices;
public class ReferenceWindow {
 [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern IntPtr CreateWindowEx(int ex,string c,string t,int style,int x,int y,int w,int h,IntPtr parent,IntPtr id,IntPtr i,IntPtr p);
 [DllImport("user32.dll")] static extern int GetMessage(IntPtr m,IntPtr w,int a,int b);
 [DllImport("user32.dll")] static extern IntPtr DispatchMessage(IntPtr m);
 public static void Run() {
   var z = IntPtr.Zero;
   var top = CreateWindowEx(0,"STATIC","Fixture",0x10cf0000,30,30,320,140,z,z,z,z);
   var btn = CreateWindowEx(0,"BUTTON","Reference",0x50010000,10,10,120,40,top,(IntPtr)601,z,z);
   var msg = Marshal.AllocHGlobal(128);
   while(GetMessage(msg,z,0,0)>0) DispatchMessage(msg);
 }
}
"@
[ReferenceWindow]::Run()
'@
$refPath = Join-Path $env:RUNNER_TEMP 'native-control-reference.ps1'
Set-Content $refPath $reference -Encoding ascii
$refProc = Start-Process powershell.exe -ArgumentList "-NoProfile -NonInteractive -File `"$refPath`"" -PassThru -NoNewWindow
try {
    for ($i=0; $i -lt 100; $i++) {
        $refProc.Refresh()
        if ($refProc.MainWindowHandle -ne 0) { break }
        Start-Sleep -Milliseconds 100
    }
    $h = [OwnedGui]::GetDlgItem($refProc.MainWindowHandle,601)
    if ($h -eq 0) { throw 'Reference window missing' }
    $r = [Windows.Automation.AutomationElement]::FromHandle($h).Current
    Write-Host "Reference $($r.ClassName) type=$($r.ControlType.ProgrammaticName) keyboard=$($r.IsKeyboardFocusable)"
} finally {
    if (!$refProc.HasExited) { $refProc.Kill() }
    $refProc.Dispose()
}
function Read-Control([IntPtr] $Handle) {
    $ownerId = [uint32]0
    [void][OwnedGui]::GetWindowThreadProcessId($Handle, [ref]$ownerId)
    if ($app.HasExited -or $ownerId -ne $app.Id) { throw 'Fixture owner changed' }
    return [Windows.Automation.AutomationElement]::FromHandle($Handle)
}
function Wait-Focus([IntPtr] $Handle) {
    for ($i=0; $i -lt 40; $i++) {
        if ((Read-Control $Handle).Current.HasKeyboardFocus) { return }
        Start-Sleep -Milliseconds 100
    }
    throw 'Expected UIA keyboard focus was not observed'
}
$app = Start-Process -FilePath (Resolve-Path stage/wininspect-gui.exe).Path -WorkingDirectory (Resolve-Path stage).Path -PassThru
try {
    for ($i=0; $i -lt 100; $i++) {
        $app.Refresh()
        if ($app.MainWindowHandle -ne 0) { break }
        Start-Sleep -Milliseconds 100
    }
    $main = $app.MainWindowHandle
    if ((Read-Control $main).Current.ClassName -ne 'WinInspectGUI') { throw 'Unexpected GUI' }
    if (!$app.WaitForInputIdle(5000)) { throw 'GUI did not become idle' }
    $connect = [OwnedGui]::GetDlgItem($main,601)
    $find = [OwnedGui]::GetDlgItem($main,602)
    foreach ($row in @(@(711,'Connect','Find'),@(712,'Verbinden','Suchen'),@(713,'เชื่อมต่อ','ค้นหา'),@(711,'Connect','Find'))) {
        $result = [IntPtr]::Zero
        [void](Read-Control $main)
        if (![OwnedGui]::SendMessageTimeoutW($main,273,[IntPtr]($row[0]),0,2,3000,[ref]$result)) { throw 'Language change timed out' }
        $button = Read-Control $connect
        $edit = Read-Control $find
        foreach ($control in @($button,$edit)) {
            $state = $control.Current
            Write-Host "Control $($state.AutomationId) name=$($state.Name) class=$($state.ClassName) type=$($state.ControlType.ProgrammaticName) enabled=$($state.IsEnabled) keyboard=$($state.IsKeyboardFocusable) offscreen=$($state.IsOffscreen)"
        }
        foreach ($control in @($button,$edit)) {
            if (!$control.Current.IsEnabled -or !$control.Current.IsKeyboardFocusable -or $control.Current.IsOffscreen) {
                throw 'Expected visible, enabled and focusable controls'
            }
        }
        if ($button.Current.ControlType -ne [Windows.Automation.ControlType]::Button -or
            $edit.Current.ControlType -ne [Windows.Automation.ControlType]::Edit) { throw 'Unexpected control type' }
        if (!$button.Current.Name.Contains($row[1]) -or !$edit.Current.Name.Contains($row[2])) {
            throw "UIA label mismatch for menu $($row[0])"
        }
        Write-Host "PASS accessible controls for menu $($row[0])"
        $button.SetFocus()
        Wait-Focus $connect
        if (![OwnedGui]::PostMessageW($connect,256,9,1)) { throw 'Cannot post Tab to fixture' }
        Wait-Focus $find
        Write-Host "PASS Tab from Connect to Find for menu $($row[0])"
    }
    if (!$app.CloseMainWindow() -or !$app.WaitForExit(8000) -or $app.ExitCode -ne 0) { throw 'GUI did not close normally' }
    Write-Host 'PASS clean exit'
} finally {
    if (!$app.HasExited) { $app.Kill() }
    $app.Dispose()
}
