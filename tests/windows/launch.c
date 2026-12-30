// Launch the same GUI binary the user extracts. Never select any other player's
// window, even if they already have a copy running.
#include "app.h"
#include <stdio.h>
#include <wchar.h>

static HWND find_player(DWORD pid)
{
    HWND w = NULL;
    while ((w = FindWindowExW(NULL,w,APP_CLASS,NULL))) {
        DWORD owner = 0;
        GetWindowThreadProcessId(w,&owner);
        if (pid == owner) return w;
    }
    return NULL;
}

static bool rendered(HWND owner)
{
    HWND child = NULL;
    while ((child = FindWindowExW(owner,child,L"TwitchMPVVideo",NULL)))
        if (GetWindowLongW(child,GWL_STYLE) & WS_VISIBLE) return true;
    return false;
}

int wmain(int argc, WCHAR **argv)
{
    bool live = argc == 3 && !wcscmp(argv[1],L"--live");
    if (argc != 1 && !live) return 2;
    STARTUPINFOW start = {.cb=sizeof(start),.dwFlags=STARTF_USESHOWWINDOW,.wShowWindow=SW_HIDE};
    PROCESS_INFORMATION process = {0};
    WCHAR command[] = L"build\\win\\twitch.mpv.exe --mute https://www.twitch.tv/videos/123";
    if (!CreateProcessW(NULL,command,NULL,NULL,FALSE,0,NULL,NULL,&start,&process)) {
        printf("could not launch twitch.mpv.exe, error %lu\n",GetLastError());
        return 2;
    }
    ULONGLONG begin=GetTickCount64();
    HWND window=NULL, field=NULL;
    WCHAR text[128]=L"";
    while (GetTickCount64()-begin<12000 && WaitForSingleObject(process.hProcess,25)==WAIT_TIMEOUT) {
        window = find_player(process.dwProcessId);
        if (!window || !(field=GetDlgItem(window,EDIT_ID))) continue;
        DWORD_PTR length=0;
        if (SendMessageTimeoutW(field,WM_GETTEXT,COUNT(text),(LPARAM)text,
                                SMTO_ABORTIFHUNG,500,&length) && length) break;
    }
    int failed = !field || wcscmp(text,L"https://www.twitch.tv/videos/123");
    if (!failed && live) {
        SendMessageTimeoutW(field,WM_SETTEXT,0,(LPARAM)argv[2],SMTO_ABORTIFHUNG,1000,NULL);
        PostMessageW(field,WM_KEYDOWN,VK_RETURN,0);
        while (!rendered(window) && GetTickCount64()-begin<40000 &&
               WaitForSingleObject(process.hProcess,50)==WAIT_TIMEOUT) {}
        failed += !rendered(window);
    }
    ULONGLONG close=GetTickCount64();
    if (window) PostMessageW(window,WM_CLOSE,0,0);
    DWORD code=1;
    if (WaitForSingleObject(process.hProcess,12000)==WAIT_OBJECT_0)
        GetExitCodeProcess(process.hProcess,&code);
    else TerminateProcess(process.hProcess,1);
    failed += code!=0;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    printf("twitch.mpv.exe %s in %llums, exit %lu in %llums, %d checks, %d failures\n",
           live ? "playback" : "input",close-begin,code,GetTickCount64()-close,live?3:2,failed);
    return failed?1:0;
}
