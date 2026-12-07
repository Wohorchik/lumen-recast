// Stand-in for lumen.exe in launcher tests: prints the working folder and every TOTK_* variable it sees to stdout (the
// launcher sends stdout to logs\play-*.log), waits a moment and exits with the code written in stub-exit.txt (default 0).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

int main(void) {
    char cwd[MAX_PATH];
    GetCurrentDirectoryA(MAX_PATH, cwd);
    printf("stub: cwd %s\n", cwd);
    int totk = 0;
    char *env = GetEnvironmentStringsA();
    for (char *p = env; *p; p += strlen(p) + 1)
        if (!_strnicmp(p, "TOTK_", 5)) {
            printf("stub: env %s\n", p);
            totk++;
        }
    FreeEnvironmentStringsA(env);
    printf("stub: TOTK_ variables %d\n", totk);
    // stub-restart.txt: behave like a restart from the F1 menu, which starts a new lumen.exe and exits at once. The
    // child waits 3 s and then writes stub-child-done.txt, so a launcher that stops waiting early is caught.
    if (getenv("STUB_CHILD")) {
        Sleep(3000);
        FILE *done = fopen("stub-child-done.txt", "w");
        if (done) fclose(done);
        printf("stub: child done\n");
        return 0;
    }
    FILE *restart = fopen("stub-restart.txt", "r");
    if (restart) {
        fclose(restart);
        char self[MAX_PATH];
        GetModuleFileNameA(NULL, self, MAX_PATH);
        SetEnvironmentVariableA("STUB_CHILD", "1");
        STARTUPINFOA si = {sizeof si};
        PROCESS_INFORMATION pi;
        if (CreateProcessA(self, NULL, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            printf("stub: restarted\n");
        }
        return 0;
    }
    int code = 0;
    FILE *f = fopen("stub-exit.txt", "r");
    if (f) {
        if (fscanf(f, "%d", &code) != 1) code = 0;
        fclose(f);
    }
    Sleep(1500);
    printf("stub: exit %d\n", code);
    return code;
}
