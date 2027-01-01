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
Write-Host "Desktop session $([Diagnostics.Process]::GetCurrentProcess().SessionId)"
$tool = Join-Path $env:RUNNER_TEMP 'native-uia.exe'
$source = Join-Path $env:RUNNER_TEMP 'native-uia.cpp'
@'
#include <windows.h>
#include <uiautomation.h>
#include <stdio.h>
#include <stdlib.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;

int wmain(int argc, wchar_t **argv) {
  if((argc != 5 && argc != 6) || FAILED(CoInitializeEx(nullptr,COINIT_MULTITHREADED))) return 10;
  const bool metadata = argc == 6 && !wcscmp(argv[5],L"metadata");
  if(argc == 6 && !metadata) return 10;
  HWND h = (HWND)_wcstoui64(argv[1],nullptr,10);
  DWORD pid = 0;
  if (!GetWindowThreadProcessId(h,&pid) || pid != wcstoul(argv[2],nullptr,10)) return 11;
  ComPtr<IUIAutomation> client;
  if(FAILED(CoCreateInstance(CLSID_CUIAutomation,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&client)))) return 12;
  ComPtr<IUIAutomationElement> item;
  if(FAILED(client->ElementFromHandle(h,&item))) return 13;
  if (!wcscmp(argv[3],L"journey")) {
    HWND tree = nullptr;
    EnumChildWindows(h,[](HWND child, LPARAM data)->BOOL {
      wchar_t cls[64]{};
      GetClassNameW(child,cls,64);
      if (GetDlgCtrlID(child)==101 && !wcscmp(cls,L"SysTreeView32")) {
        *reinterpret_cast<HWND*>(data)=child;
        return FALSE;
      }
      return TRUE;
    },reinterpret_cast<LPARAM>(&tree));
    HWND indicator=FindWindowExW(h,nullptr,L"Static",_wtoi(argv[4]) ? L"Local observation received" : L"No verified connection");
    DWORD owner=0;
    if(!indicator || !tree || !IsWindowEnabled(tree) || !GetWindowThreadProcessId(tree,&owner) || owner!=pid) return 20;
    ComPtr<IUIAutomationElement> root;
    ComPtr<IUIAutomationCondition> any;
    ComPtr<IUIAutomationElementArray> rows;
    if(FAILED(client->ElementFromHandle(tree,&root)) || FAILED(client->CreateTrueCondition(&any)) ||
       FAILED(root->FindAll(TreeScope_Descendants,any.Get(),&rows)) || !rows) return 21;
    int count=0, matches=0;
    if(FAILED(rows->get_Length(&count))) return 22;
    for(int i=0;i<count;++i) {
      ComPtr<IUIAutomationElement> row;
      BSTR label=nullptr;
      if(FAILED(rows->GetElement(i,&row)) || FAILED(row->get_CurrentName(&label))) return 23;
      if(label && wcsstr(label,L"WinInspect sample 73")) ++matches;
      SysFreeString(label);
    }
    return matches==_wtoi(argv[4]) ? 0 : 24;
  }
  CONTROLTYPEID type = 0;
  BOOL enabled = FALSE, keyboard = FALSE, off = TRUE, focus = FALSE;
  BSTR name = nullptr;
  if(FAILED(item->get_CurrentControlType(&type)) || FAILED(item->get_CurrentIsEnabled(&enabled)) ||
     FAILED(item->get_CurrentIsKeyboardFocusable(&keyboard)) || FAILED(item->get_CurrentIsOffscreen(&off)) ||
     FAILED(item->get_CurrentName(&name))) return 14;
  bool named = name && wcsstr(name,argv[3]);
  SysFreeString(name);
  printf("Native type=%d enabled=%d keyboard=%d offscreen=%d label=%d\n",type,enabled,keyboard,off,named);
  if(type != _wtoi(argv[4]) || !enabled || !keyboard || off || !named) return 15;
  if(metadata) return 0;
  if(type == UIA_ButtonControlTypeId && FAILED(item->SetFocus())) return 16;
  for (int i=0;i<30;i++) {
    if(SUCCEEDED(item->get_CurrentHasKeyboardFocus(&focus)) && focus) return 0;
    Sleep(100);
  }
  DWORD targetPid=0, fgPid=0;
  DWORD thread=GetWindowThreadProcessId(h,&targetPid);
  HWND foreground=GetForegroundWindow();
  if(foreground) GetWindowThreadProcessId(foreground,&fgPid);
  GUITHREADINFO info{};
  info.cbSize=sizeof(info);
  const BOOL threadRead=GetGUIThreadInfo(thread,&info);
  printf("Focus diagnostic targetForeground=%d targetGuiFocus=%d threadRead=%d\n",
      fgPid==pid, threadRead && info.hwndFocus==h, threadRead!=FALSE);
  return 17;
}
'@ | Set-Content $source -Encoding ascii
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$vcvars = Join-Path $vs 'VC/Auxiliary/Build/vcvars64.bat'
cmd.exe /c "call `"$vcvars`" && cl.exe /nologo /EHsc `"$source`" /Fe:`"$tool`" user32.lib ole32.lib oleaut32.lib uiautomationcore.lib"
if ($LASTEXITCODE) { throw 'Native probe build' }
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
    & $tool ($h.ToInt64()) $refProc.Id 'Reference' 50000 metadata
    if ($LASTEXITCODE) { throw "Reference native metadata failed: $LASTEXITCODE" }
    & $tool ($h.ToInt64()) $refProc.Id 'Reference' 50000
    $referenceFocus = $LASTEXITCODE
    Write-Host "Reference native focus result $referenceFocus"
    if ($referenceFocus -notin @(0,17)) { throw "Unexpected reference focus result: $referenceFocus" }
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
        & $tool ($connect.ToInt64()) $app.Id $row[1] 50000 metadata
        if ($LASTEXITCODE) { throw "Connect UIA metadata failed: $LASTEXITCODE" }
        & $tool ($find.ToInt64()) $app.Id $row[2] 50004 metadata
        if ($LASTEXITCODE) { throw "Find UIA metadata failed: $LASTEXITCODE" }
        Write-Host "PASS accessible metadata for menu $($row[0])"
        & $tool ($connect.ToInt64()) $app.Id $row[1] 50000
        $connectFocus = $LASTEXITCODE
        if ($referenceFocus -eq 17) {
            if ($connectFocus -notin @(0,17)) { throw "Unexpected product focus result: $connectFocus" }
            Write-Host "NOT_QUALIFIED focus and Tab: reference=$referenceFocus product=$connectFocus menu=$($row[0])"
        } else {
            if ($connectFocus -ne 0) { throw "Connect UIA focus failed against passing reference: $connectFocus" }
            if (![OwnedGui]::PostMessageW($connect,256,9,1)) { throw 'Cannot post Tab to fixture' }
            & $tool ($find.ToInt64()) $app.Id $row[2] 50004
            if ($LASTEXITCODE) { throw "Find UIA focus check failed: $LASTEXITCODE" }
            Write-Host "PASS accessible controls and Tab from Connect to Find for menu $($row[0])"
        }
    }
    function Assert-Journey([int]$Expected) {
        [void](Read-Control $main)
        $result = [IntPtr]::Zero
        if (![OwnedGui]::SendMessageTimeoutW($main,273,[IntPtr]601,0,2,3000,[ref]$result)) { throw 'Connect timeout' }
        for ($i=0; $i -lt 30; $i++) {
            Start-Sleep -Milliseconds 300
            & $tool ($main.ToInt64()) $app.Id journey $Expected
            if ($LASTEXITCODE -eq 0) { return }
        }
        throw "Indicator or owned tree mismatch: $LASTEXITCODE"
    }
    function Start-Fixture {
        $p = Start-Process -FilePath (Resolve-Path stage/wininspectd.exe).Path -WorkingDirectory (Resolve-Path stage).Path -ArgumentList '--no-config --headless --read-only --no-clipboard --no-discovery --no-mdns --bind 127.0.0.1 --ipv4 --port 0' -NoNewWindow -RedirectStandardOutput "$env:RUNNER_TEMP/fixture-out" -RedirectStandardError "$env:RUNNER_TEMP/fixture-err" -PassThru
        Start-Sleep -Seconds 2
        if ($p.HasExited) { throw "Daemon exited $($p.ExitCode)" }
        return $p
    }
    cmd.exe /c "call `"$vcvars`" && cl.exe /nologo /MT scripts\sample.c /Fe:stage\sample.exe user32.lib"
    if ($LASTEXITCODE) { throw 'Sample build failed' }
    $sample = Start-Process -FilePath (Resolve-Path stage/sample.exe).Path -WorkingDirectory (Resolve-Path stage).Path -PassThru
    $daemon = $null
    try {
        $daemon = Start-Fixture
        if ($sample.HasExited -or !(Test-Path stage/owner.txt)) { throw 'Missing sample' }
        Assert-Journey 1
        Write-Host 'PASS Connect shows the owned sample'
        $daemon.Kill()
        if (!$daemon.WaitForExit(5000)) { throw 'Stop failed' }
        Assert-Journey 0
        Write-Host 'PASS refresh clears stale sample and shows disconnection'
        $daemon = Start-Fixture
        Assert-Journey 1
        if ($sample.HasExited -or $daemon.HasExited) { throw 'Unexpected exit' }
        Write-Host 'PASS reconnect restores owned sample'
    } finally {
        foreach ($p in @($daemon,$sample)) {
            if ($p -and !$p.HasExited) { $p.Kill(); [void]$p.WaitForExit(5000) }
        }
    }
    if (!$app.CloseMainWindow() -or !$app.WaitForExit(8000) -or $app.ExitCode -ne 0) { throw 'GUI did not close normally' }
    Write-Host 'PASS clean exit'
} finally {
    if (!$app.HasExited) { $app.Kill() }
    $app.Dispose()
}
