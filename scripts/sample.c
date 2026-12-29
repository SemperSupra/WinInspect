/* Synthetic top-level window for a disposable desktop. */
#include <windows.h>
#include <stdio.h>

int main(void) {
    WNDCLASSW cls = {0};
    cls.lpfnWndProc = DefWindowProcW;
    cls.lpszClassName = L"OwnedSample73";
    cls.hInstance = GetModuleHandleW(NULL);
    if (!RegisterClassW(&cls)) return 5;
    HWND h = CreateWindowExW(0, cls.lpszClassName, L"WinInspect sample 73",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE, 60, 60, 320, 140,
        NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!h) return 1;
    UpdateWindow(h);
    if (!IsWindowVisible(h) || GetAncestor(h, GA_ROOT) != h) return 6;
    FILE *f = NULL;
    if (fopen_s(&f, "owner.tmp", "w") != 0) return 2;
    fprintf(f, "%llu %lu\n", (unsigned long long)(UINT_PTR)h, GetCurrentProcessId());
    if (fclose(f) != 0 || !MoveFileW(L"owner.tmp", L"owner.txt")) return 3;
    if (!SetTimer(h, 1, 90000, NULL)) return 4;
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (msg.hwnd == h && msg.message == WM_TIMER && msg.wParam == 1) break;
        if (!IsWindow(h)) return 7;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    DestroyWindow(h);
    return 0;
}
