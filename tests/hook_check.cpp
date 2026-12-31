// Can a program that blocks add-ins (as Porthole does) still listen for the Windows key? Uses key 0xE8, which does
// nothing in Windows.
#include <windows.h>
#include <cstdio>
static int seen;

static LRESULT CALLBACK h(int c, WPARAM w, LPARAM l) {
    if (c == HC_ACTION && ((KBDLLHOOKSTRUCT*)l)->vkCode == 0xE8) {
        seen++;
        return 1;
    }
    return CallNextHookEx(nullptr, c, w, l);
}

int main() {
    PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY p{};
    p.DisableExtensionPoints = 1;
    bool set = SetProcessMitigationPolicy(ProcessExtensionPointDisablePolicy, &p, sizeof p);
    HHOOK k = SetWindowsHookExW(WH_KEYBOARD_LL, h, GetModuleHandleW(nullptr), 0);
    INPUT i[2]{};
    i[0].type = i[1].type = INPUT_KEYBOARD;
    i[0].ki.wVk = i[1].ki.wVk = 0xE8;
    i[1].ki.dwFlags = KEYEVENTF_KEYUP;
    if (k) SendInput(2, i, sizeof(INPUT));
    ULONGLONG t = GetTickCount64();
    MSG m;
    while (GetTickCount64() - t < 300) {
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
        Sleep(5);
    }
    if (k) UnhookWindowsHookEx(k);
    printf("policy %d, hook %d, keys seen %d of 2\n", set, k != nullptr, seen);
    return !(k && seen == 2);
}
