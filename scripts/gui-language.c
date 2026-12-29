/* Disconnected GUI fixture. Exercise only the process started here. */
#include <windows.h>
#include <stdio.h>
#include <wchar.h>

static int owned(HWND w, DWORD pid) {
    DWORD actual = 0;
    return GetWindowThreadProcessId(w, &actual) && actual == pid;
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
    if (!owned(w,p->dwProcessId) || !PostMessageW(w,WM_CLOSE,0,0)) return 9;
    if (WaitForSingleObject(p->hProcess, 8000) != WAIT_OBJECT_0) return 10;
    DWORD status;
    return GetExitCodeProcess(p->hProcess,&status) && !status ? 0 : 11;
}

int main(void) {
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
