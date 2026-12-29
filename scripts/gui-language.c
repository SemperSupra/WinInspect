/* Read-only GUI test on the disposable desktop. */
#include <windows.h>
#include <stdio.h>
#include <commctrl.h>
#include <wchar.h>

static int owned(HWND w, DWORD pid) {
    DWORD actual = 0;
    return GetWindowThreadProcessId(w, &actual) && actual == pid;
}

static HWND tree, grid;
static BOOL CALLBACK controls(HWND h, LPARAM unused) {
    (void)unused;
    WCHAR name[64] = {0};
    GetClassNameW(h,name,64);
    if (GetDlgCtrlID(h)==101 && !wcscmp(name,L"SysTreeView32")) tree=h;
    if (GetDlgCtrlID(h)==102 && !wcscmp(name,L"SysListView32")) grid=h;
    return TRUE;
}

static int matches(HWND w, DWORD pid, int rows, int details) {
    for (int i=0;i<60;++i) {
        MSG m;
        while (PeekMessageW(&m,NULL,0,0,PM_REMOVE)) DispatchMessageW(&m);
        Sleep(100);
        DWORD_PTR a=0,b=0;
        if (!owned(w,pid) || !owned(tree,pid) || !owned(grid,pid)) return 0;
        if (!FindWindowExW(w,NULL,L"Static",L"Local observation received") || !IsWindowEnabled(tree)) continue;
        if (!SendMessageTimeoutW(tree,TVM_GETCOUNT,0,0,SMTO_ABORTIFHUNG,2000,&a) ||
            !SendMessageTimeoutW(grid,LVM_GETITEMCOUNT,0,0,SMTO_ABORTIFHUNG,2000,&b)) return 0;
        if ((rows<0 ? a>0 : a==(DWORD_PTR)rows) && (details ? b>0 : b==0)) return 1;
    }
    return 0;
}

static int exercise(PROCESS_INFORMATION *p) {
    HWND w = NULL;
    for (int i = 0; i < 200; ++i) {
        if (WaitForSingleObject(p->hProcess, 100) != WAIT_TIMEOUT) return 2;
        w = FindWindowW(L"WinInspectGUI", NULL);
        if (owned(w, p->dwProcessId) && IsWindowVisible(w)) break;
    }
    if (!owned(w, p->dwProcessId) || !IsWindowVisible(w)) return 3;
    HWND button = GetDlgItem(w, 601), edit = GetDlgItem(w, 602);
    if (!owned(button,p->dwProcessId) || !owned(edit,p->dwProcessId)) return 4;
    const wchar_t *names[] = {L"&Connect", L"&Verbinden", L"เชื่อมต่อ (&C)", L"&Connect"};
    const int ids[] = {711, 712, 713, 711};
    for (int i = 0; i < 4; ++i) {
        DWORD_PTR ret;
        wchar_t label[128] = {0};
        if (!owned(w,p->dwProcessId) || !SendMessageTimeoutW(w, WM_COMMAND, ids[i], 0,
            SMTO_ABORTIFHUNG, 3000, &ret)) return 5;
        if (GetDlgItem(w,601) != button || GetDlgItem(w,602) != edit) return 6;
        if (!IsWindowVisible(button) || !IsWindowVisible(edit) ||
            !(GetWindowLongW(button,GWL_STYLE) & WS_TABSTOP) ||
            !(GetWindowLongW(edit,GWL_STYLE) & WS_TABSTOP)) return 7;
        if (!SendMessageTimeoutW(button, WM_GETTEXT, 128, (LPARAM)label,
            SMTO_ABORTIFHUNG, 3000, &ret) || wcscmp(label,names[i])) return 8;
        printf("PASS caption and retained tab controls for menu %d\n", ids[i]);
        fflush(stdout);
    }
    DWORD pid=p->dwProcessId;
    DWORD_PTR ret=0, row=0;
    EnumChildWindows(w,controls,0);
    if (!owned(w,pid) || !SendMessageTimeoutW(w,WM_COMMAND,601,0,SMTO_ABORTIFHUNG,3000,&ret)) return 12;
    if (!matches(w,pid,-1,0)) return 13;
    puts("PASS connected refresh");
    if (!owned(edit,pid) || !SendMessageTimeoutW(edit,WM_SETTEXT,0,(LPARAM)L"WinInspect sample 73",SMTO_ABORTIFHUNG,3000,&ret) || !ret) return 14;
    if (!matches(w,pid,1,0)) return 15;
    puts("PASS Find one owned sample");
    if (!SendMessageTimeoutW(tree,TVM_GETNEXTITEM,TVGN_ROOT,0,SMTO_ABORTIFHUNG,3000,&row) || !row ||
        !SendMessageTimeoutW(tree,TVM_SELECTITEM,TVGN_CARET,(LPARAM)row,SMTO_ABORTIFHUNG,3000,&ret) || !ret) return 16;
    if (!matches(w,pid,1,1)) return 17;
    puts("PASS selection populated properties");
    if (!owned(edit,pid) || !SendMessageTimeoutW(edit,WM_SETTEXT,0,(LPARAM)L"absent-sample-e64a86",SMTO_ABORTIFHUNG,3000,&ret) || !ret) return 18;
    if (!matches(w,pid,0,0)) return 19;
    puts("PASS empty search cleared properties while connected");
    if (!owned(w,p->dwProcessId) || !PostMessageW(w,WM_CLOSE,0,0)) return 9;
    if (WaitForSingleObject(p->hProcess, 8000) != WAIT_OBJECT_0) return 10;
    DWORD status;
    return GetExitCodeProcess(p->hProcess,&status) && !status ? 0 : 11;
}

static int app(void) {
    STARTUPINFOW si = {0};
    PROCESS_INFORMATION p = {0};
    si.cb = sizeof(si);
    if (!CreateProcessW(L".\\wininspect-gui.exe",NULL,NULL,NULL,FALSE,0,NULL,NULL,&si,&p)) return 1;
    int code = exercise(&p);
    if (code) fprintf(stderr,"GUI fixture failed at step %d\n",code);
    CloseHandle(p.hThread);
    CloseHandle(p.hProcess);
    return code;
}


int main(void) {
    STARTUPINFOW si={0};
    PROCESS_INFORMATION daemon={0};
    si.cb=sizeof(si);
    WCHAR args[]=L"wininspectd.exe --no-config --headless --read-only --no-clipboard --no-discovery --no-mdns --bind 127.0.0.1 --ipv4 --port 0";
    HWND sample=CreateWindowExW(0,L"STATIC",L"WinInspect sample 73",WS_OVERLAPPEDWINDOW|WS_VISIBLE,
        60,60,320,140,NULL,NULL,GetModuleHandleW(NULL),NULL);
    if (!sample || !IsWindowVisible(sample)) return 20;
    if (!CreateProcessW(L".\\wininspectd.exe",args,NULL,NULL,FALSE,CREATE_NO_WINDOW,NULL,NULL,&si,&daemon)) return 21;
    int code=22;
    if (WaitForSingleObject(daemon.hProcess,2000)==WAIT_TIMEOUT) code=app();
    if (WaitForSingleObject(daemon.hProcess,0)!=WAIT_TIMEOUT) code=23;
    else if (!TerminateProcess(daemon.hProcess,0) || WaitForSingleObject(daemon.hProcess,5000)!=WAIT_OBJECT_0) code=24;
    CloseHandle(daemon.hThread);
    CloseHandle(daemon.hProcess);
    DestroyWindow(sample);
    return code;
}
