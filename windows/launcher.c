/* HamClock.exe: starts the HamClock engine without a console, shows it in its own window and sits in the
 * notification area so it can be opened again, changed or quit.
 *
 * the engine is the ordinary web-only HamClock, engine\usr\bin\hamclock-web-<size>.exe, run as a copy named
 * hamclock-web.exe so Windows Firewall asks about it just once, not for each size. its window is
 * live.html shown by Edge or Chrome as an app, ie, without tabs or an address bar, else in the usual browser.
 *
 * the launcher window chooses the size and the backend, starts and stops HamClock, shows what it writes in its
 * log, and opens HamClock's own pages for uploading a log or hunted parks. while it is open, HamClock stopping or
 * its window closing leaves the launcher open; without it, HamClock.exe works as before.
 *
 *   HamClock.exe              start, or show the window if already running
 *   HamClock.exe --launcher   open the launcher without starting HamClock, or bring it to the front
 *   HamClock.exe --settings   the same, for shortcuts from before there was a launcher
 *   HamClock.exe --quit       stop the one that is running, if any, and wait for it (used by the installer)
 */

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <appmodel.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <commctrl.h>
#include <commdlg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "resource.h"

#define APP         L"HamClock"
#define WCLASS      L"HamClockTray"
#define MUTEX       L"HamClock.OneCopy"
#define RUN_KEY     L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define WM_TRAY     (WM_APP+1)          // from our notification area icon
#define WM_COMMAND2 (WM_APP+2)          // do IDM_x in wParam
#define DEF_BACKEND L"ohb.hamclock.app:80"
#define DEF_SIZE    L"1600x960"
#define START_TO    60000               // give up if engine is not ready after this long, ms
#define VIEW_MIN    3000                // window that ends sooner than this was not closed by the user, ms
#define OUT_MAX     1000000             // most characters kept in the launcher's output
#define TAIL_BACK   65536               // how much of the log to show when the launcher opens on a running HamClock
#define REPO        L"https://github.com/openhamclock/hamclock"
#define GUIDE_URL   REPO L"/releases/latest/download/HamClockUserGuide.pdf"
#define README_URL  REPO L"/blob/main/windows/README.md"
#define BE_OTHER    2                   // place of "Another server" in the launcher's list, after backends[]

static const struct { const wchar_t *size, *label; } sizes[] = {
    {L"800x480",   L"800 x 480"},
    {L"1600x960",  L"1600 x 960 (recommended)"},
    {L"2400x1440", L"2400 x 1440"},
    {L"3200x1920", L"3200 x 1920"},
};
#define N_SIZES ((int)(sizeof(sizes)/sizeof(sizes[0])))
static const wchar_t *backends[] = { DEF_BACKEND, L"hamclock.com:80" };

// how another copy of us asks the one already running to do something
enum { ASK_OPEN, ASK_LAUNCHER, ASK_QUIT, N_ASK };
static const wchar_t *ask_names[N_ASK] = { L"HamClock.Open", L"HamClock.Settings", L"HamClock.Quit" };
static HANDLE asks[N_ASK];

static HINSTANCE inst;
static HWND main_w, start_w, launcher_w;
static UINT taskbar_msg;                // Explorer sends this when it restarts
static wchar_t prog_dir[MAX_PATH], data_dir[MAX_PATH], ini[MAX_PATH];
static BOOL packaged;                   // installed from the Microsoft Store package: its folder is read-only
static wchar_t cfg_size[32], cfg_backend[128], cfg_custom[128];
static BOOL cfg_keep, cfg_awake;
static HANDLE job;                      // holds the engine and anything it starts, NULL when not running
static HANDLE engine;                   // the engine itself but only if it could not be put in job
static ULONGLONG engine_t0;             // when started
static BOOL engine_ready;               // whether its web page has answered
static int rest_port, live_port, ro_port;
static HANDLE view;                     // process showing our window, NULL if none or not known
static DWORD view_pid;
static ULONGLONG view_t0;
static BOOL told_keep;
static BOOL want_view;                  // open the window as soon as we can
static BOOL awake_on;                   // keeping the screen on now
static wchar_t stop_msg[200];           // why it is not running, for the launcher's status line
static int last_state = -1;             // 0 stopped, 1 starting, 2 running, as last shown

// following HamClock's log for the launcher's output
static BOOL tail_active;                // set up, by tailFresh() or tailAttach()
static BOOL tail_known;                 // the log being followed is known by these:
static DWORD tail_vol, tail_hi, tail_lo;
static LONGLONG tail_off;               // how much of it has been shown
static BOOL tail_skip;                  // started part way through a line, so skip to the next one

// laying out the launcher when it changes size: the client area and controls as first made
static BOOL lay_ok;
static RECT lay_client, lay_rc[4];
static const int lay_ids[4] = { IDC_STATUS, IDC_OUTGROUP, IDC_OUTPUT, IDC_SAVE };
static int min_w, min_h;
static HFONT out_font;

static int say (UINT flags, const wchar_t *fmt, ...)
{
    wchar_t m[1024];
    va_list ap;
    va_start (ap, fmt);
    vswprintf (m, 1024, fmt, ap);
    va_end (ap);
    return (MessageBoxW (launcher_w, m, APP, flags|MB_SETFOREGROUND));
}

/***** settings *****/

static void loadSettings (void)
{
    GetPrivateProfileStringW (APP, L"Size", DEF_SIZE, cfg_size, 32, ini);
    GetPrivateProfileStringW (APP, L"Backend", DEF_BACKEND, cfg_backend, 128, ini);
    GetPrivateProfileStringW (APP, L"Custom", L"", cfg_custom, 128, ini);
    cfg_keep = GetPrivateProfileIntW (APP, L"KeepRunning", 0, ini) != 0;
    cfg_awake = GetPrivateProfileIntW (APP, L"KeepScreenOn", 0, ini) != 0;
    int i;
    for (i = 0; i < N_SIZES && wcscmp (cfg_size, sizes[i].size); i++)
        continue;
    if (i == N_SIZES)
        wcscpy (cfg_size, DEF_SIZE);
    if (!cfg_custom[0] && wcscmp (cfg_backend, backends[0]) && wcscmp (cfg_backend, backends[1]))
        wcscpy (cfg_custom, cfg_backend);           // one typed in Settings, before there was a launcher
}

static void saveSettings (void)
{
    WritePrivateProfileStringW (APP, L"Size", cfg_size, ini);
    WritePrivateProfileStringW (APP, L"Backend", cfg_backend, ini);
    WritePrivateProfileStringW (APP, L"Custom", cfg_custom, ini);
    WritePrivateProfileStringW (APP, L"KeepRunning", cfg_keep ? L"1" : L"0", ini);
    WritePrivateProfileStringW (APP, L"KeepScreenOn", cfg_awake ? L"1" : L"0", ini);
}

static BOOL getAutostart (void)
{
    wchar_t v[MAX_PATH+20];
    DWORD n = sizeof(v);
    return (RegGetValueW (HKEY_CURRENT_USER, RUN_KEY, APP, RRF_RT_REG_SZ, NULL, v, &n) == ERROR_SUCCESS);
}

static void setAutostart (BOOL on)
{
    if (on) {
        wchar_t v[MAX_PATH+20];
        swprintf (v, MAX_PATH+20, L"\"%ls\\HamClock.exe\"", prog_dir);
        RegSetKeyValueW (HKEY_CURRENT_USER, RUN_KEY, APP, REG_SZ, v, (DWORD)((wcslen(v)+1)*sizeof(wchar_t)));
    } else
        RegDeleteKeyValueW (HKEY_CURRENT_USER, RUN_KEY, APP);
}

/* tidy up a server the user typed: allow a pasted http://, add :80 if no port. return whether it can be used
 */
static BOOL fixBackend (wchar_t *s, int max)
{
    StrTrimW (s, L" \t\r\n/");
    if (!_wcsnicmp (s, L"http://", 7))
        memmove (s, s+7, (wcslen(s+7)+1)*sizeof(wchar_t));
    wchar_t *colon = wcschr (s, L':');
    if (!colon) {
        if ((int)wcslen(s) + 4 > max)
            return (FALSE);
        colon = s + wcslen(s);
        wcscat (s, L":80");
    }
    if (colon == s)
        return (FALSE);
    for (wchar_t *p = s; p < colon; p++)
        if (!((*p >= L'a' && *p <= L'z') || (*p >= L'A' && *p <= L'Z') || (*p >= L'0' && *p <= L'9')
                                        || *p == L'.' || *p == L'-' || *p == L'_'))
            return (FALSE);
    wchar_t *end;
    long port = wcstol (colon+1, &end, 10);
    return (colon[1] >= L'0' && colon[1] <= L'9' && *end == L'\0' && port >= 1 && port <= 65535);
}

/***** network *****/

/* return whether nothing else is using the given port
 */
static BOOL portFree (int port)
{
    SOCKET s = socket (AF_INET, SOCK_STREAM, 0);
    if (s == INVALID_SOCKET)
        return (FALSE);
    BOOL on = TRUE;
    setsockopt (s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (char*)&on, sizeof(on));
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons ((u_short)port);
    a.sin_addr.s_addr = htonl (INADDR_ANY);
    BOOL ok = bind (s, (struct sockaddr *)&a, sizeof(a)) == 0;
    closesocket (s);
    return (ok);
}

/* connect to a port on this PC without waiting long. return socket or INVALID_SOCKET
 */
static SOCKET dial (int port, int ms)
{
    SOCKET s = socket (AF_INET, SOCK_STREAM, 0);
    if (s == INVALID_SOCKET)
        return (s);
    u_long nb = 1;
    ioctlsocket (s, FIONBIO, &nb);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons ((u_short)port);
    a.sin_addr.s_addr = htonl (INADDR_LOOPBACK);
    if (connect (s, (struct sockaddr *)&a, sizeof(a)) != 0) {
        fd_set w, e;
        FD_ZERO (&w); FD_SET (s, &w);
        FD_ZERO (&e); FD_SET (s, &e);
        struct timeval tv = { ms/1000, (ms%1000)*1000 };
        if (WSAGetLastError() != WSAEWOULDBLOCK || select (0, NULL, &w, &e, &tv) <= 0 || !FD_ISSET (s, &w)) {
            closesocket (s);
            return (INVALID_SOCKET);
        }
    }
    nb = 0;
    ioctlsocket (s, FIONBIO, &nb);
    DWORD to = 1000;
    setsockopt (s, SOL_SOCKET, SO_RCVTIMEO, (char*)&to, sizeof(to));
    setsockopt (s, SOL_SOCKET, SO_SNDTIMEO, (char*)&to, sizeof(to));
    return (s);
}

/* return whether a web page of the engine answers. put start of the reply in buf unless NULL
 */
static BOOL ask (int port, const char *page, int ms)
{
    SOCKET s = dial (port, ms);
    if (s == INVALID_SOCKET)
        return (FALSE);
    char req[200], buf[64];
    int n = snprintf (req, sizeof(req), "GET /%s HTTP/1.0\r\nHost: 127.0.0.1\r\n\r\n", page);
    BOOL ok = send (s, req, n, 0) == n && recv (s, buf, sizeof(buf), 0) > 8;
    closesocket (s);
    return (ok);
}

/* find the address other devices can use to reach this PC, "" if none
 */
static void lanAddress (wchar_t *out, int max)
{
    out[0] = L'\0';
    SOCKET s = socket (AF_INET, SOCK_DGRAM, 0);
    if (s == INVALID_SOCKET)
        return;
    struct sockaddr_in a = {0};             // nothing is sent, this just asks which way out would be used
    a.sin_family = AF_INET;
    a.sin_port = htons (9);
    a.sin_addr.s_addr = htonl (0x08080808);
    int len = sizeof(a);
    if (connect (s, (struct sockaddr *)&a, sizeof(a)) == 0 && getsockname (s, (struct sockaddr *)&a, &len) == 0
                                        && a.sin_addr.s_addr != htonl (INADDR_LOOPBACK)) {
        u_long ip = ntohl (a.sin_addr.s_addr);
        swprintf (out, max, L"%lu.%lu.%lu.%lu", ip>>24, (ip>>16)&255, (ip>>8)&255, ip&255);
    }
    closesocket (s);
}

/***** engine *****/

/* return whether the engine, or a copy it restarted itself as, is still running
 */
static BOOL engineAlive (void)
{
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info;
    if (engine)
        return (WaitForSingleObject (engine, 0) == WAIT_TIMEOUT);
    return (job && QueryInformationJobObject (job, JobObjectBasicAccountingInformation, &info, sizeof(info), NULL)
                && info.ActiveProcesses > 0);
}

/* C:\Users\me -> /c/Users/me
 */
static void unixPath (const wchar_t *win, wchar_t *out, int max)
{
    if (win[0] && win[1] == L':')
        swprintf (out, max, L"/%lc%ls", towlower(win[0]), win+2);
    else
        swprintf (out, max, L"%ls", win);
    for (; *out; out++)
        if (*out == L'\\')
            *out = L'/';
}

/***** launcher output *****/

/* add text, with \r\n line ends, to the end of the launcher's output, dropping the oldest if there is too much
 */
static void appendOutput (const wchar_t *s)
{
    if (!launcher_w)
        return;
    HWND e = GetDlgItem (launcher_w, IDC_OUTPUT);
    int len = GetWindowTextLengthW (e);
    if (len > OUT_MAX) {
        LRESULT line = SendMessageW (e, EM_LINEFROMCHAR, len/2, 0);
        LRESULT cut = SendMessageW (e, EM_LINEINDEX, line+1, 0);
        if (cut > 0) {
            SendMessageW (e, EM_SETSEL, 0, cut);
            SendMessageW (e, EM_REPLACESEL, FALSE, (LPARAM) L"");
            len = GetWindowTextLengthW (e);
        }
    }
    SendMessageW (e, EM_SETSEL, len, len);
    SendMessageW (e, EM_REPLACESEL, FALSE, (LPARAM) s);
}

/* add len bytes of UTF-8 with \n line ends
 */
static void addOutputA (const char *s, int len)
{
    int wn = MultiByteToWideChar (CP_UTF8, 0, s, len, NULL, 0);
    if (wn <= 0)
        return;
    wchar_t *w = (wchar_t *) malloc ((wn+1)*sizeof(wchar_t));
    wchar_t *o = (wchar_t *) malloc ((2*wn+1)*sizeof(wchar_t));
    if (w && o) {
        MultiByteToWideChar (CP_UTF8, 0, s, len, w, wn);
        int k = 0;
        for (int i = 0; i < wn; i++) {
            if (w[i] == L'\r' || w[i] == L'\0')
                continue;
            if (w[i] == L'\n')
                o[k++] = L'\r';
            o[k++] = w[i];
        }
        o[k] = L'\0';
        appendOutput (o);
    }
    free (w);
    free (o);
}

/* a line from the launcher itself
 */
static void note (const wchar_t *fmt, ...)
{
    if (!launcher_w)
        return;
    wchar_t m[1100] = L"-- ";
    va_list ap;
    va_start (ap, fmt);
    vswprintf (m+3, 1024, fmt, ap);
    va_end (ap);
    wcscat (m, L"\r\n");
    appendOutput (m);
}

/* show what is in a small file, eg, what the engine printed before its own log started
 */
static void showFile (const wchar_t *path)
{
    HANDLE h = CreateFileW (path, GENERIC_READ, FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE, NULL,
                                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return;
    static char buf[16384];
    DWORD got = 0;
    if (ReadFile (h, buf, sizeof(buf), &got, NULL) && got > 0)
        addOutputA (buf, (int)got);
    CloseHandle (h);
}

/* open HamClock's log for reading without getting in its way. return NULL if it is not there
 */
static HANDLE openLog (BY_HANDLE_FILE_INFORMATION *bi, LONGLONG *size)
{
    wchar_t path[MAX_PATH];
    swprintf (path, MAX_PATH, L"%ls\\data\\diagnostic-log.txt", data_dir);
    HANDLE h = CreateFileW (path, GENERIC_READ, FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE, NULL,
                                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return (NULL);
    if (!GetFileInformationByHandle (h, bi)) {
        CloseHandle (h);
        return (NULL);
    }
    *size = ((LONGLONG)bi->nFileSizeHigh << 32) | bi->nFileSizeLow;
    return (h);
}

/* follow this log from off. a log is known by its file ID, which stays the same when HamClock renames it to
 * diagnostic-log-0.txt as it starts, unlike its name, size or even creation time
 */
static void tailSet (const BY_HANDLE_FILE_INFORMATION *bi, LONGLONG off)
{
    tail_known = TRUE;
    tail_vol = bi->dwVolumeSerialNumber;
    tail_hi = bi->nFileIndexHigh;
    tail_lo = bi->nFileIndexLow;
    tail_off = off;
}

/* the engine is about to start: the log there now is from last time, so count it as shown and wait for the new one
 */
static void tailFresh (void)
{
    BY_HANDLE_FILE_INFORMATION bi;
    LONGLONG size;
    HANDLE h = openLog (&bi, &size);
    tail_known = tail_skip = FALSE;
    tail_off = 0;
    if (h) {
        tailSet (&bi, size);
        CloseHandle (h);
    }
    tail_active = TRUE;
}

/* the launcher opened while the engine runs: show the end of what it has written so far
 */
static void tailAttach (void)
{
    BY_HANDLE_FILE_INFORMATION bi;
    LONGLONG size;
    HANDLE h = openLog (&bi, &size);
    tail_known = tail_skip = FALSE;
    tail_off = 0;
    if (h) {
        tailSet (&bi, size > TAIL_BACK ? size - TAIL_BACK : 0);
        tail_skip = tail_off > 0;
        CloseHandle (h);
    }
    tail_active = TRUE;
}

/* show whatever whole lines have been added to the log since last time
 */
static void tailRead (void)
{
    if (!launcher_w || !tail_active)
        return;
    BY_HANDLE_FILE_INFORMATION bi;
    LONGLONG size;
    HANDLE h = openLog (&bi, &size);
    if (!h)
        return;
    if (!tail_known || bi.dwVolumeSerialNumber != tail_vol || bi.nFileIndexHigh != tail_hi
                                        || bi.nFileIndexLow != tail_lo) {
        tailSet (&bi, 0);                               // a new log, eg, HamClock restarted itself
        tail_skip = FALSE;
    }
    if (size < tail_off)
        tail_off = 0;

    static char buf[32768];
    for (int round = 0; round < 16 && size > tail_off; round++) {
        LARGE_INTEGER at;
        at.QuadPart = tail_off;
        DWORD want = size - tail_off < (LONGLONG)sizeof(buf) ? (DWORD)(size - tail_off) : (DWORD)sizeof(buf);
        DWORD got = 0;
        if (!SetFilePointerEx (h, at, NULL, FILE_BEGIN) || !ReadFile (h, buf, want, &got, NULL) || got == 0)
            break;
        DWORD n = got;
        while (n > 0 && buf[n-1] != '\n')
            n--;
        if (n == 0) {
            if (got < sizeof(buf))
                break;                                  // the rest of this line is still to come
            n = got;                                    // a very long line: show it in pieces
        }
        tail_off += n;
        char *p = buf;
        DWORD k = n;
        if (tail_skip) {
            char *nl = (char *) memchr (buf, '\n', n);
            tail_skip = FALSE;
            if (!nl)
                continue;
            p = nl + 1;
            k = n - (DWORD)(p - buf);
        }
        if (k > 0)
            addOutputA (p, (int)k);
    }
    CloseHandle (h);
}

/***** engine, continued *****/

static BOOL startEngine (void)
{
    // the launcher follows the new log from the start, not the one from last time
    tailFresh();

    // use the usual ports unless something else on this PC already does.
    // allow a moment in case it is just us still letting go of them after a restart
    int base;
    for (int i = 0; i < 6 && !(portFree (8080) && portFree (8081) && portFree (8082)); i++)
        Sleep (250);
    for (base = 8080; base < 9080; base += 10)
        if (portFree (base) && portFree (base+1) && portFree (base+2))
            break;
    rest_port = base;
    live_port = base+1;
    ro_port = base+2;

    wchar_t exe[MAX_PATH], sized[MAX_PATH], data[MAX_PATH], udata[MAX_PATH], log[MAX_PATH], cmd[2048], path[2048];
    swprintf (sized, MAX_PATH, L"%ls\\engine\\usr\\bin\\hamclock-web-%ls.exe", prog_dir, cfg_size);
    swprintf (exe, MAX_PATH, L"%ls\\engine\\usr\\bin\\hamclock-web.exe", prog_dir);
    // shortcut: a package's folder is read-only, so there it runs each size as it is and Windows Firewall asks
    // about each one. Declare desktop2:FirewallRules in AppxManifest.xml if people find that a bother
    BOOL copied = !packaged && CopyFileW (sized, exe, FALSE);
    for (int i = 0; i < 10 && !copied && !packaged; i++) {      // the last one might still be letting go of it
        Sleep (200);
        copied = CopyFileW (sized, exe, FALSE);
    }
    if (!copied)
        wcscpy (exe, sized);
    swprintf (data, MAX_PATH, L"%ls\\data", data_dir);
    CreateDirectoryW (data, NULL);
    unixPath (data, udata, MAX_PATH);
    swprintf (cmd, 2048, L"\"%ls\" -b %ls -d \"%ls\" -e %d -w %d -r %d", exe, cfg_backend, udata,
                                        rest_port, live_port, ro_port);

    // it needs its own sh first, then curl.exe which comes with Windows
    wchar_t sys[MAX_PATH], win[MAX_PATH];
    GetSystemDirectoryW (sys, MAX_PATH);
    GetWindowsDirectoryW (win, MAX_PATH);
    swprintf (path, 2048, L"%ls\\engine\\usr\\bin;%ls;%ls", prog_dir, sys, win);
    SetEnvironmentVariableW (L"PATH", path);
    SetEnvironmentVariableW (L"HOME", data_dir);
    SetEnvironmentVariableW (L"LANG", L"C.UTF-8");
    SetEnvironmentVariableW (L"LC_ALL", NULL);
    SetEnvironmentVariableW (L"MSYSTEM", NULL);
    SetEnvironmentVariableW (L"MSYS", NULL);
    SetEnvironmentVariableW (L"CYGWIN", NULL);

    // anything it prints before it opens its own log
    swprintf (log, MAX_PATH, L"%ls\\start-log.txt", data_dir);
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE out = CreateFileW (log, GENERIC_WRITE, FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE, &sa,
                                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    HANDLE in = CreateFileW (L"NUL", GENERIC_READ, FILE_SHARE_READ|FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
    STARTUPINFOW si;
    ZeroMemory (&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in;
    si.hStdOutput = si.hStdError = out;

    // the job makes sure nothing is left running after we are gone, no matter how
    job = CreateJobObjectW (NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim = {0};
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject (job, JobObjectExtendedLimitInformation, &lim, sizeof(lim));

    PROCESS_INFORMATION pi = {0};
    BOOL ok = CreateProcessW (exe, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW|CREATE_SUSPENDED, NULL, data_dir, &si, &pi);
    DWORD err = GetLastError();
    if (ok) {
        BOOL in_job = AssignProcessToJobObject (job, pi.hProcess);
        ResumeThread (pi.hThread);
        CloseHandle (pi.hThread);
        if (in_job)
            CloseHandle (pi.hProcess);
        else
            engine = pi.hProcess;
    }
    CloseHandle (out);
    CloseHandle (in);
    engine_ready = FALSE;
    want_view = TRUE;
    engine_t0 = GetTickCount64();
    if (!ok) {
        CloseHandle (job);
        job = NULL;
        say (MB_ICONERROR, L"HamClock's engine could not be started (error %lu):\n\n%ls\n\n"
                           L"If a virus scanner removed that file, allow it there and install HamClock again.", err, exe);
    }
    return (ok);
}

static void stopEngine (BOOL nicely)
{
    if (!job)
        return;
    if (nicely && engineAlive() && ask (rest_port, "exit", 500))
        for (int i = 0; i < 30 && engineAlive(); i++)
            Sleep (100);
    TerminateJobObject (job, 0);
    CloseHandle (job);
    job = NULL;
    if (engine) {
        TerminateProcess (engine, 0);
        CloseHandle (engine);
        engine = NULL;
    }
    engine_ready = FALSE;
}

/***** window *****/

static void viewProfile (wchar_t *prof)
{
    swprintf (prof, MAX_PATH, L"%ls\\window", data_dir);
}

/* Edge can hand our window to another copy of itself and end the one we started, so if that is gone look for
 * whichever one now has our profile. Edge and Chrome name a hidden window after it.
 */
static BOOL viewAlive (void)
{
    if (view && WaitForSingleObject (view, 0) == WAIT_TIMEOUT)
        return (TRUE);

    wchar_t prof[MAX_PATH];
    viewProfile (prof);
    DWORD pid = 0;
    HWND w = FindWindowExW (HWND_MESSAGE, NULL, L"Chrome_MessageWindow", prof);
    if (w)
        GetWindowThreadProcessId (w, &pid);
    HANDLE p = pid ? OpenProcess (SYNCHRONIZE|PROCESS_TERMINATE, FALSE, pid) : NULL;
    if (!p)
        return (FALSE);
    if (view)
        CloseHandle (view);
    view = p;
    view_pid = pid;
    return (TRUE);
}

/* call with each visible top level window that belongs to our view: lParam 0 to bring to front, 1 to close
 */
static BOOL CALLBACK eachView (HWND w, LPARAM closing)
{
    DWORD pid = 0;
    GetWindowThreadProcessId (w, &pid);
    if (pid != view_pid || !IsWindowVisible (w) || GetWindow (w, GW_OWNER) || GetWindowTextLengthW (w) == 0)
        return (TRUE);
    if (closing)
        PostMessageW (w, WM_CLOSE, 0, 0);
    else {
        if (IsIconic (w))
            ShowWindow (w, SW_RESTORE);
        SetForegroundWindow (w);
    }
    return (TRUE);
}

static void closeView (void)
{
    if (viewAlive()) {
        EnumWindows (eachView, 1);
        if (WaitForSingleObject (view, 4000) == WAIT_TIMEOUT)
            TerminateProcess (view, 0);
    }
    if (view)
        CloseHandle (view);
    view = NULL;
}

/* find a program from its registered App Path. return whether found
 */
static BOOL appPath (const wchar_t *exe, wchar_t *out, int max)
{
    static const HKEY roots[] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE, HKEY_LOCAL_MACHINE };
    static const DWORD wow[] = { 0, RRF_SUBKEY_WOW6464KEY, RRF_SUBKEY_WOW6432KEY };
    wchar_t key[200];
    swprintf (key, 200, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\%ls", exe);
    for (int i = 0; i < 3; i++) {
        DWORD n = max*sizeof(wchar_t);
        if (RegGetValueW (roots[i], key, NULL, RRF_RT_REG_SZ|wow[i], NULL, out, &n) == ERROR_SUCCESS) {
            PathUnquoteSpacesW (out);
            if (PathFileExistsW (out))
                return (TRUE);
        }
    }
    return (FALSE);
}

static BOOL findBrowser (wchar_t *out, int max)
{
    if (appPath (L"msedge.exe", out, max))
        return (TRUE);
    static const wchar_t *const usual[] = {
        L"%ProgramFiles(x86)%\\Microsoft\\Edge\\Application\\msedge.exe",
        L"%ProgramFiles%\\Microsoft\\Edge\\Application\\msedge.exe",
    };
    for (int i = 0; i < 2; i++)
        if (ExpandEnvironmentStringsW (usual[i], out, max) && PathFileExistsW (out))
            return (TRUE);
    return (appPath (L"chrome.exe", out, max));
}

static void openView (void)
{
    // already open?
    if (viewAlive()) {
        EnumWindows (eachView, 0);
        return;
    }
    if (view)
        CloseHandle (view);
    view = NULL;

    wchar_t url[100], browser[MAX_PATH];
    swprintf (url, 100, L"http://127.0.0.1:%d/live.html", live_port);
    if (findBrowser (browser, MAX_PATH)) {

        // give it a profile of its own so it is separate from normal browsing and we can tell when it closes.
        // the first time also set a size, after that it remembers where the user left it.
        wchar_t prof[MAX_PATH], sz[100] = L"", cmd[2048];
        viewProfile (prof);
        if (!PathFileExistsW (prof)) {
            RECT wa;
            SystemParametersInfoW (SPI_GETWORKAREA, 0, &wa, 0);
            HDC dc = GetDC (NULL);
            double scale = GetDeviceCaps (dc, LOGPIXELSX)/96.0;
            ReleaseDC (NULL, dc);
            int ww = (int)((wa.right-wa.left)/scale), wh = (int)((wa.bottom-wa.top)/scale);
            int w = _wtoi(cfg_size), h;
            if (w > ww*9/10) w = ww*9/10;
            h = w*3/5 + 40;                             // room for title bar
            if (h > wh*95/100) { h = wh*95/100; w = (h-40)*5/3; }
            swprintf (sz, 100, L" --window-size=%d,%d --window-position=%d,%d", w, h, (ww-w)/2, (wh-h)/2);
        }
        swprintf (cmd, 2048, L"\"%ls\" --app=%ls --user-data-dir=\"%ls\" --no-first-run --no-default-browser-check"
                    L" --disable-background-mode --disable-sync --disable-features=Translate%ls", browser, url, prof, sz);
        STARTUPINFOW si;
        ZeroMemory (&si, sizeof(si));
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi = {0};
        if (CreateProcessW (browser, cmd, NULL, NULL, FALSE, 0, NULL, data_dir, &si, &pi)) {
            CloseHandle (pi.hThread);
            view = pi.hProcess;
            view_pid = pi.dwProcessId;
            view_t0 = GetTickCount64();
            AllowSetForegroundWindow (view_pid);
            return;
        }
    }

    // no luck so use whatever browser the user likes
    ShellExecuteW (NULL, L"open", url, NULL, NULL, SW_SHOWNORMAL);
}

/***** notification area *****/

static void tray (DWORD what, const wchar_t *info)
{
    NOTIFYICONDATAW n = {0};
    n.cbSize = sizeof(n);
    n.hWnd = main_w;
    n.uID = 1;
    n.uFlags = NIF_ICON|NIF_MESSAGE|NIF_TIP;
    n.uCallbackMessage = WM_TRAY;
    n.hIcon = (HICON) LoadImageW (inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                        GetSystemMetrics(SM_CYSMICON), LR_SHARED);
    wcscpy (n.szTip, APP);
    if (info) {
        n.uFlags |= NIF_INFO;
        wcscpy (n.szInfoTitle, APP);
        lstrcpynW (n.szInfo, info, 256);
        n.dwInfoFlags = NIIF_INFO;
    }
    Shell_NotifyIconW (what, &n);
}

static void trayMenu (void)
{
    HMENU m = CreatePopupMenu();
    AppendMenuW (m, MF_STRING, IDM_OPEN, L"&Open HamClock");
    AppendMenuW (m, MF_STRING, IDM_LAUNCHER, L"&Launcher...");
    AppendMenuW (m, MF_SEPARATOR, 0, NULL);
    AppendMenuW (m, MF_STRING, IDM_QUIT, L"&Quit HamClock");
    SetMenuDefaultItem (m, IDM_OPEN, FALSE);
    POINT p;
    GetCursorPos (&p);
    SetForegroundWindow (main_w);
    TrackPopupMenu (m, TPM_RIGHTBUTTON, p.x, p.y, 0, main_w, NULL);
    PostMessageW (main_w, WM_NULL, 0, 0);
    DestroyMenu (m);
}

static INT_PTR CALLBACK startingProc (HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)w; (void)wp; (void)lp;
    return (msg == WM_INITDIALOG);
}

static void showStarting (BOOL on)
{
    if (on && !start_w)
        start_w = CreateDialogParamW (inst, MAKEINTRESOURCEW(IDD_STARTING), NULL, startingProc, 0);
    else if (!on && start_w) {
        DestroyWindow (start_w);
        start_w = NULL;
    }
}

/* keep the screen and the PC awake, or let them sleep again
 */
static void setAwake (BOOL on)
{
    if (on == awake_on)
        return;
    SetThreadExecutionState (on ? ES_CONTINUOUS|ES_DISPLAY_REQUIRED|ES_SYSTEM_REQUIRED : ES_CONTINUOUS);
    awake_on = on;
}

static void quit (void)
{
    tray (NIM_DELETE, NULL);
    showStarting (FALSE);
    closeView();
    stopEngine (TRUE);
    setAwake (FALSE);
    if (launcher_w)
        DestroyWindow (launcher_w);
    DestroyWindow (main_w);
}

/***** launcher window *****/

static void showStatus (void)
{
    if (!launcher_w)
        return;
    wchar_t t[600];
    if (!job)
        swprintf (t, 600, L"Status: %ls", stop_msg[0] ? stop_msg : L"Stopped");
    else if (!engine_ready)
        swprintf (t, 600, L"Status: Starting HamClock %ls, data from %ls...", cfg_size, cfg_backend);
    else {
        wchar_t ip[40];
        lanAddress (ip, 40);
        int n = swprintf (t, 600, L"Status: Running %ls, data from %ls\nIts window: http://127.0.0.1:%d/live.html"
                                  L"     RESTful API: http://127.0.0.1:%d/", cfg_size, cfg_backend, live_port, rest_port);
        if (ip[0] && n > 0)
            swprintf (t+n, 600-n, L"\nOther devices on your network: http://%ls:%d/live.html", ip, live_port);
    }
    SetDlgItemTextW (launcher_w, IDC_STATUS, t);
}

/* size and server can only change while stopped. also shows the status
 */
static void updateControls (void)
{
    if (!launcher_w)
        return;
    BOOL idle = job == NULL;
    EnableWindow (GetDlgItem (launcher_w, IDC_SCREEN), idle);
    EnableWindow (GetDlgItem (launcher_w, IDC_BACKEND), idle);
    EnableWindow (GetDlgItem (launcher_w, IDC_CUSTOM),
                                        idle && SendDlgItemMessageW (launcher_w, IDC_BACKEND, CB_GETCURSEL, 0, 0) == BE_OTHER);
    EnableWindow (GetDlgItem (launcher_w, IDC_START), idle);
    EnableWindow (GetDlgItem (launcher_w, IDC_STOP), !idle);
    EnableWindow (GetDlgItem (launcher_w, IDC_SHOW), engine_ready);
    showStatus();

    // don't leave the keyboard on a button that just went grey
    HWND f = GetFocus();
    if (f && GetParent (f) == launcher_w && !IsWindowEnabled (f))
        SendMessageW (launcher_w, WM_NEXTDLGCTL, (WPARAM) GetDlgItem (launcher_w, idle ? IDC_START : IDC_STOP), TRUE);
}

static void fillLauncher (void)
{
    SendDlgItemMessageW (launcher_w, IDC_SCREEN, CB_RESETCONTENT, 0, 0);
    for (int i = 0; i < N_SIZES; i++) {
        SendDlgItemMessageW (launcher_w, IDC_SCREEN, CB_ADDSTRING, 0, (LPARAM) sizes[i].label);
        if (!wcscmp (cfg_size, sizes[i].size))
            SendDlgItemMessageW (launcher_w, IDC_SCREEN, CB_SETCURSEL, i, 0);
    }
    wchar_t name[160];
    SendDlgItemMessageW (launcher_w, IDC_BACKEND, CB_RESETCONTENT, 0, 0);
    swprintf (name, 160, L"Open HamClock Backend (%ls)", backends[0]);
    SendDlgItemMessageW (launcher_w, IDC_BACKEND, CB_ADDSTRING, 0, (LPARAM) name);
    swprintf (name, 160, L"hamclock.com (%ls)", backends[1]);
    SendDlgItemMessageW (launcher_w, IDC_BACKEND, CB_ADDSTRING, 0, (LPARAM) name);
    SendDlgItemMessageW (launcher_w, IDC_BACKEND, CB_ADDSTRING, 0, (LPARAM) L"Another server:");
    int be = !wcscmp (cfg_backend, backends[0]) ? 0 : !wcscmp (cfg_backend, backends[1]) ? 1 : BE_OTHER;
    SendDlgItemMessageW (launcher_w, IDC_BACKEND, CB_SETCURSEL, be, 0);
    SetDlgItemTextW (launcher_w, IDC_CUSTOM, cfg_custom);
    if (packaged) {                                     // a package can't use the Run key: AppxManifest.xml's StartupTask
        SetDlgItemTextW (launcher_w, IDC_AUTOSTART, L"Start at sign-in: in Windows Settings > Apps > Startup");
        EnableWindow (GetDlgItem (launcher_w, IDC_AUTOSTART), FALSE);
    } else
        CheckDlgButton (launcher_w, IDC_AUTOSTART, getAutostart() ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton (launcher_w, IDC_KEEP, cfg_keep ? BST_CHECKED : BST_UNCHECKED);
}

/* take the size and server from the launcher and save them. if validate, say so and return FALSE if the server
 * typed in can't be used, else just keep the one from before
 */
static BOOL readLauncher (BOOL validate)
{
    if (!launcher_w)
        return (FALSE);
    LRESULT size = SendDlgItemMessageW (launcher_w, IDC_SCREEN, CB_GETCURSEL, 0, 0);
    if (size >= 0 && size < N_SIZES)
        wcscpy (cfg_size, sizes[size].size);
    wchar_t be[128];
    GetDlgItemTextW (launcher_w, IDC_CUSTOM, be, 128);
    StrTrimW (be, L" \t");
    wcscpy (cfg_custom, be);
    LRESULT pick = SendDlgItemMessageW (launcher_w, IDC_BACKEND, CB_GETCURSEL, 0, 0);
    if (pick == 0 || pick == 1)
        wcscpy (cfg_backend, backends[pick]);
    else if (fixBackend (be, 128)) {
        wcscpy (cfg_backend, be);
        wcscpy (cfg_custom, be);
        SetDlgItemTextW (launcher_w, IDC_CUSTOM, be);
    } else if (validate) {
        say (MB_ICONWARNING, L"Please enter the server as name:port, for example %ls", DEF_BACKEND);
        SendMessageW (launcher_w, WM_NEXTDLGCTL, (WPARAM) GetDlgItem (launcher_w, IDC_CUSTOM), TRUE);
        return (FALSE);
    }
    saveSettings();
    return (TRUE);
}

static void launcherStart (void)
{
    if (job || !readLauncher (TRUE))
        return;
    stop_msg[0] = L'\0';
    note (L"Starting HamClock %ls with data from %ls", cfg_size, cfg_backend);
    if (startEngine())
        note (L"Using ports %d (RESTful API), %d (its window) and %d (read-only)", rest_port, live_port, ro_port);
    else
        wcscpy (stop_msg, L"HamClock could not be started");
    updateControls();
}

static void launcherStop (void)
{
    if (!job)
        return;
    note (L"Stopping HamClock");
    closeView();
    stopEngine (TRUE);
    tailRead();                                         // what it said as it stopped
    wcscpy (stop_msg, L"Stopped");
    note (L"Stopped");
    updateControls();
}

/* one of HamClock's own pages, in the usual browser
 */
static void openPage (const wchar_t *page, int port)
{
    if (!engine_ready)
        return;
    wchar_t url[200];
    swprintf (url, 200, L"http://127.0.0.1:%d/%ls", port, page);
    ShellExecuteW (NULL, L"open", url, NULL, NULL, SW_SHOWNORMAL);
    note (L"Opened %ls in your browser", url);
}

static void copyText (const wchar_t *s)
{
    if (!OpenClipboard (launcher_w))
        return;
    EmptyClipboard();
    size_t n = (wcslen (s) + 1) * sizeof(wchar_t);
    HGLOBAL g = GlobalAlloc (GMEM_MOVEABLE, n);
    void *p = g ? GlobalLock (g) : NULL;
    if (p) {
        memcpy (p, s, n);
        GlobalUnlock (g);
        if (!SetClipboardData (CF_UNICODETEXT, g))
            GlobalFree (g);
    } else if (g)
        GlobalFree (g);
    CloseClipboard();
    note (L"Copied %ls", s);
}

static void saveOutput (void)
{
    SYSTEMTIME st;
    GetLocalTime (&st);
    wchar_t fn[MAX_PATH];
    swprintf (fn, MAX_PATH, L"hamclock-output-%04d%02d%02d-%02d%02d.txt", st.wYear, st.wMonth, st.wDay,
                                        st.wHour, st.wMinute);
    OPENFILENAMEW o;
    ZeroMemory (&o, sizeof(o));
    o.lStructSize = sizeof(o);
    o.hwndOwner = launcher_w;
    o.lpstrFilter = L"Text files (*.txt)\0*.txt\0All files\0*.*\0";
    o.lpstrFile = fn;
    o.nMaxFile = MAX_PATH;
    o.lpstrDefExt = L"txt";
    o.lpstrTitle = L"Save HamClock Output";
    o.Flags = OFN_EXPLORER|OFN_OVERWRITEPROMPT|OFN_PATHMUSTEXIST|OFN_HIDEREADONLY|OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW (&o))
        return;

    HWND e = GetDlgItem (launcher_w, IDC_OUTPUT);
    int n = GetWindowTextLengthW (e);
    wchar_t *w = (wchar_t *) malloc ((n+1)*sizeof(wchar_t));
    char *u = NULL;
    int m = 0;
    if (w) {
        GetWindowTextW (e, w, n+1);
        m = WideCharToMultiByte (CP_UTF8, 0, w, n, NULL, 0, NULL, NULL);
        u = (char *) malloc (m > 0 ? m : 1);
        if (u && m > 0)
            WideCharToMultiByte (CP_UTF8, 0, w, n, u, m, NULL, NULL);
    }
    BOOL ok = FALSE;
    HANDLE h = u ? CreateFileW (fn, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL)
                 : INVALID_HANDLE_VALUE;
    if (h != INVALID_HANDLE_VALUE) {
        DWORD put = 0;
        ok = m <= 0 || (WriteFile (h, u, (DWORD)m, &put, NULL) && put == (DWORD)m);
        CloseHandle (h);
    }
    free (w);
    free (u);
    if (ok)
        note (L"Saved the output in %ls", fn);
    else
        say (MB_ICONERROR, L"Could not save the output in\n%ls", fn);
}

static void about (void)
{
    wchar_t ver[40] = L"";
    LoadStringW (inst, IDS_VERSION, ver, 40);
    say (MB_ICONINFORMATION, L"HamClock %ls for Windows\n\n"
         L"HamClock was created by Elwood Downey, WB0OEW, who became a Silent Key in January 2026. "
         L"It lives on as Open HamClock, with the Open HamClock Backend.\n\n%ls", ver, REPO);
}

/* the output, and the status above it, take up whatever room the window is given
 */
static void layout (HWND w)
{
    if (!lay_ok || IsIconic (w))
        return;
    RECT c;
    GetClientRect (w, &c);
    int dx = c.right - lay_client.right, dy = c.bottom - lay_client.bottom;
    if (dx < 0) dx = 0;
    if (dy < 0) dy = 0;
    for (int i = 0; i < 4; i++) {
        RECT r = lay_rc[i];
        int x = r.left, y = r.top, wd = r.right - r.left, ht = r.bottom - r.top;
        if (lay_ids[i] == IDC_SAVE) {
            x += dx;
            y += dy;
        } else {
            wd += dx;
            if (lay_ids[i] != IDC_STATUS)
                ht += dy;
        }
        SetWindowPos (GetDlgItem (w, lay_ids[i]), NULL, x, y, wd, ht, SWP_NOZORDER|SWP_NOACTIVATE);
    }
    InvalidateRect (w, NULL, TRUE);
}

/* closing the launcher quits unless HamClock is running and the user would rather keep it
 */
static void closeLauncher (void)
{
    readLauncher (FALSE);
    if (!job) {
        quit();
        return;
    }
    int a = MessageBoxW (launcher_w, L"HamClock is still running. Stop it and quit?\n\n"
                         L"Yes: stop HamClock and quit.\n"
                         L"No: keep HamClock running. Its icon next to the clock brings this window back.",
                         APP, MB_YESNOCANCEL|MB_ICONQUESTION);
    if (a == IDYES)
        quit();
    else if (a == IDNO && launcher_w) {
        DestroyWindow (launcher_w);
        if (!view)
            tray (NIM_MODIFY, L"HamClock is still running. Double-click this icon to open it again.");
    }
}

static void launcherCommand (int id, int code)
{
    wchar_t s[200], ip[40];
    switch (id) {
    case IDC_BACKEND:
        if (code == CBN_SELCHANGE) {
            updateControls();
            if (SendDlgItemMessageW (launcher_w, IDC_BACKEND, CB_GETCURSEL, 0, 0) == BE_OTHER)
                SendMessageW (launcher_w, WM_NEXTDLGCTL, (WPARAM) GetDlgItem (launcher_w, IDC_CUSTOM), TRUE);
        }
        break;
    case IDC_AUTOSTART:
        if (!packaged)
            setAutostart (IsDlgButtonChecked (launcher_w, IDC_AUTOSTART) == BST_CHECKED);
        break;
    case IDC_KEEP:
        cfg_keep = IsDlgButtonChecked (launcher_w, IDC_KEEP) == BST_CHECKED;
        saveSettings();
        break;
    case IDC_START:
        launcherStart();
        break;
    case IDC_STOP:
        launcherStop();
        break;
    case IDC_SHOW:
        want_view = TRUE;                               // check() will do it
        break;
    case IDM_BROWSER:
        openPage (L"live.html", live_port);
        break;
    case IDC_CLEAR:
        SetDlgItemTextW (launcher_w, IDC_OUTPUT, L"");
        break;
    case IDC_SAVE:
        saveOutput();
        break;
    case IDM_ADIF:
        openPage (L"adif.html", rest_port);
        break;
    case IDM_PARKS:
        openPage (L"parks.html", rest_port);
        break;
    case IDM_ANTENNAS:
        openPage (L"antennas.html", rest_port);
        break;
    case IDM_COPYREST:
        swprintf (s, 200, L"http://127.0.0.1:%d/", rest_port);
        copyText (s);
        break;
    case IDM_COPYLAN:
        lanAddress (ip, 40);
        if (ip[0]) {
            swprintf (s, 200, L"http://%ls:%d/live.html", ip, live_port);
            copyText (s);
        } else
            say (MB_ICONINFORMATION, L"This PC doesn't seem to be on a network that other devices can reach.");
        break;
    case IDM_AWAKE:
        cfg_awake = !cfg_awake;                         // check() does it
        saveSettings();
        note (L"%ls", cfg_awake ? L"Keeping the screen on while HamClock runs" : L"Letting the screen sleep");
        break;
    case IDM_FOLDER:
        ShellExecuteW (NULL, L"open", data_dir, NULL, NULL, SW_SHOWNORMAL);
        break;
    case IDM_QUIT:
        quit();
        break;
    case IDM_GUIDE:
        ShellExecuteW (NULL, L"open", GUIDE_URL, NULL, NULL, SW_SHOWNORMAL);
        break;
    case IDM_README:
        ShellExecuteW (NULL, L"open", README_URL, NULL, NULL, SW_SHOWNORMAL);
        break;
    case IDM_ABOUT:
        about();
        break;
    }
}

static INT_PTR CALLBACK launcherProc (HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {

    case WM_INITDIALOG:
        launcher_w = w;
        SendMessageW (w, WM_SETICON, ICON_BIG, (LPARAM) LoadIconW (inst, MAKEINTRESOURCEW(IDI_APP)));
        SendMessageW (w, WM_SETICON, ICON_SMALL, (LPARAM) LoadImageW (inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));

        // the output in a fixed width font the same size as the rest, and as long as it likes
        if (!out_font) {
            LOGFONTW lf;
            HFONT df = (HFONT) SendMessageW (w, WM_GETFONT, 0, 0);
            if (df && GetObjectW (df, sizeof(lf), &lf)) {
                wcscpy (lf.lfFaceName, L"Consolas");
                lf.lfPitchAndFamily = FIXED_PITCH|FF_MODERN;
                out_font = CreateFontIndirectW (&lf);
            }
        }
        if (out_font)
            SendDlgItemMessageW (w, IDC_OUTPUT, WM_SETFONT, (WPARAM) out_font, FALSE);
        SendDlgItemMessageW (w, IDC_OUTPUT, EM_SETLIMITTEXT, 0, 0);
        SendDlgItemMessageW (w, IDC_CUSTOM, EM_SETCUEBANNER, TRUE, (LPARAM) L"for example myserver.example.com:80");
        SendDlgItemMessageW (w, IDC_CUSTOM, EM_SETLIMITTEXT, 120, 0);

        // where things are, for layout()
        GetClientRect (w, &lay_client);
        for (int i = 0; i < 4; i++) {
            GetWindowRect (GetDlgItem (w, lay_ids[i]), &lay_rc[i]);
            MapWindowPoints (NULL, w, (POINT *) &lay_rc[i], 2);
        }
        {
            RECT wr;
            GetWindowRect (w, &wr);
            min_w = wr.right - wr.left;
            min_h = wr.bottom - wr.top;
        }
        lay_ok = TRUE;

        fillLauncher();
        if (job) {
            tailAttach();
            note (L"HamClock is running. The end of its log so far:");
            tailRead();
        } else
            note (L"Choose a screen size and where to get data from, then Start HamClock.");
        updateControls();
        return (TRUE);

    case WM_CTLCOLORSTATIC:
        // the output is read-only, which Windows shows grey: make it white like an ordinary text box
        if ((HWND) lp == GetDlgItem (w, IDC_OUTPUT)) {
            HDC dc = (HDC) wp;
            SetTextColor (dc, GetSysColor (COLOR_WINDOWTEXT));
            SetBkColor (dc, GetSysColor (COLOR_WINDOW));
            return ((INT_PTR) GetSysColorBrush (COLOR_WINDOW));
        }
        return (FALSE);

    case WM_GETMINMAXINFO:
        if (min_w) {
            MINMAXINFO *mm = (MINMAXINFO *) lp;
            mm->ptMinTrackSize.x = min_w;
            mm->ptMinTrackSize.y = min_h;
        }
        return (TRUE);

    case WM_SIZE:
        layout (w);
        return (TRUE);

    case WM_INITMENUPOPUP: {
        HMENU m = (HMENU) wp;
        UINT on = MF_BYCOMMAND | (engine_ready ? MF_ENABLED : MF_GRAYED);
        static const UINT running_only[] = { IDM_BROWSER, IDM_ADIF, IDM_PARKS, IDM_ANTENNAS, IDM_COPYREST, IDM_COPYLAN };
        for (int i = 0; i < (int)(sizeof(running_only)/sizeof(running_only[0])); i++)
            EnableMenuItem (m, running_only[i], on);
        CheckMenuItem (m, IDM_AWAKE, MF_BYCOMMAND | (cfg_awake ? MF_CHECKED : MF_UNCHECKED));
        return (TRUE);
    }

    case WM_COMMAND:
        launcherCommand (LOWORD(wp), HIWORD(wp));       // ignores IDOK and IDCANCEL, ie, Enter and Esc
        return (TRUE);

    case WM_CLOSE:
        closeLauncher();
        return (TRUE);

    case WM_DESTROY:
        launcher_w = NULL;
        lay_ok = FALSE;
        tail_active = FALSE;
        return (FALSE);
    }
    return (FALSE);
}

static void openLauncher (void)
{
    if (!launcher_w)
        CreateDialogParamW (inst, MAKEINTRESOURCEW(IDD_LAUNCHER), NULL, launcherProc, 0);   // sets launcher_w
    if (!launcher_w)
        return;
    if (IsIconic (launcher_w))
        ShowWindow (launcher_w, SW_RESTORE);
    else
        ShowWindow (launcher_w, SW_SHOW);
    SetForegroundWindow (launcher_w);
}

/***** main window, never seen *****/

/* a few times a second, see what has changed
 */
static void check (void)
{
    ULONGLONG now = GetTickCount64();

    // asked to do something by another copy of us, eg, started again or being updated?
    if (WaitForSingleObject (asks[ASK_QUIT], 0) == WAIT_OBJECT_0) {
        quit();
        return;
    }
    if (WaitForSingleObject (asks[ASK_LAUNCHER], 0) == WAIT_OBJECT_0)
        PostMessageW (main_w, WM_COMMAND2, IDM_LAUNCHER, 0);
    if (WaitForSingleObject (asks[ASK_OPEN], 0) == WAIT_OBJECT_0)
        PostMessageW (main_w, WM_COMMAND2, IDM_OPEN, 0);

    // what HamClock has written since last time, if the launcher is open
    tailRead();

    // engine gone? HamClock has an Exit of its own so that is fine once it was up
    if (job && !engineAlive()) {
        BOOL was_ready = engine_ready;
        stopEngine (FALSE);
        showStarting (FALSE);
        if (launcher_w) {
            // the launcher stays, so it can be started again
            tailRead();
            closeView();                                // it can only say that HamClock has gone
            if (was_ready)
                wcscpy (stop_msg, L"HamClock stopped");
            else {
                wchar_t path[MAX_PATH];
                swprintf (path, MAX_PATH, L"%ls\\start-log.txt", data_dir);
                wcscpy (stop_msg, L"HamClock stopped before it finished starting; see its output below");
                note (L"What HamClock printed as it started, from %ls:", path);
                showFile (path);
            }
            note (L"%ls", stop_msg);
            updateControls();
            return;
        }
        if (!was_ready)
            say (MB_ICONERROR, L"HamClock stopped before it finished starting.\n\nDetails are in\n%ls\\start-log.txt\nand\n"
                               L"%ls\\data\\diagnostic-log.txt", data_dir, data_dir);
        quit();
        return;
    }

    // engine ready for the first time?
    if (job && !engine_ready) {
        if (ask (live_port, "live.html", 200)) {
            engine_ready = TRUE;
            showStarting (FALSE);
        } else if (now - engine_t0 > START_TO) {
            showStarting (FALSE);
            stopEngine (FALSE);
            if (launcher_w) {
                tailRead();
                wcscpy (stop_msg, L"HamClock took too long to start; see its output below");
                note (L"%ls", stop_msg);
                updateControls();
                return;
            }
            say (MB_ICONERROR, L"HamClock is taking too long to start.\n\nDetails are in\n%ls\\data\\diagnostic-log.txt", data_dir);
            quit();
            return;
        }
    }

    // show it
    if (want_view && engine_ready) {
        want_view = FALSE;
        openView();
    }

    // window closed? if it went right away then some other copy of the browser took it over, keep looking for that
    BOOL had_view = view != NULL;
    if (!viewAlive() && had_view) {
        BOOL closed = now - view_t0 > VIEW_MIN;
        CloseHandle (view);
        view = NULL;
        if (closed && launcher_w)
            note (L"HamClock's window was closed. HamClock is still running: Open HamClock shows it again.");
        else if (closed) {
            if (!cfg_keep)
                quit();
            else if (!told_keep) {
                told_keep = TRUE;
                tray (NIM_MODIFY, L"HamClock is still running. Double-click this icon to open it again.");
            }
        }
    }

    // keep the launcher, and whether the screen stays on, up to date
    int state = !job ? 0 : !engine_ready ? 1 : 2;
    if (state != last_state) {
        if (state == 2 && last_state == 1)
            note (L"HamClock is running");
        last_state = state;
        updateControls();
    }
    setAwake (job != NULL && cfg_awake);
}

static LRESULT CALLBACK mainProc (HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == taskbar_msg && taskbar_msg) {
        tray (NIM_ADD, NULL);
        return (0);
    }

    switch (msg) {
    case WM_TIMER:
        KillTimer (w, 1);                               // might stop to ask something
        check();
        if (IsWindow (w))
            SetTimer (w, 1, 300, NULL);
        return (0);

    case WM_TRAY:
        if (lp == WM_LBUTTONDBLCLK || lp == WM_LBUTTONUP)
            PostMessageW (w, WM_COMMAND2, IDM_OPEN, 0);
        else if (lp == WM_RBUTTONUP)
            trayMenu();
        return (0);

    case WM_COMMAND:
    case WM_COMMAND2:
        switch (LOWORD(wp)) {
        case IDM_OPEN:
            if (job)
                want_view = TRUE;                       // check() will do it
            else
                openLauncher();                         // nothing to show yet
            break;
        case IDM_LAUNCHER:
            openLauncher();
            break;
        case IDM_QUIT:
            quit();
            break;
        }
        return (0);

    case WM_ENDSESSION:
        if (wp)
            stopEngine (FALSE);
        return (0);

    case WM_DESTROY:
        KillTimer (w, 1);
        tray (NIM_DELETE, NULL);
        PostQuitMessage (0);
        return (0);
    }
    return (DefWindowProcW (w, msg, wp, lp));
}

int WINAPI wWinMain (HINSTANCE h, HINSTANCE prev, LPWSTR args, int show)
{
    (void)prev; (void)show;
    inst = h;
    BOOL want_quit = wcsstr (args, L"--quit") != NULL;
    BOOL want_launcher = wcsstr (args, L"--launcher") != NULL || wcsstr (args, L"--settings") != NULL;

    // pass request along if already running
    for (int i = 0; i < N_ASK; i++)
        asks[i] = CreateEventW (NULL, FALSE, FALSE, ask_names[i]);
    HANDLE mutex = CreateMutexW (NULL, TRUE, MUTEX);
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        AllowSetForegroundWindow (ASFW_ANY);
        SetEvent (asks[want_quit ? ASK_QUIT : want_launcher ? ASK_LAUNCHER : ASK_OPEN]);
        if (want_quit)
            WaitForSingleObject (mutex, 20000);
        return (0);
    }
    if (want_quit)
        return (0);

    // where things are
    UINT32 name_len = 0;
    packaged = GetCurrentPackageFullName (&name_len, NULL) != APPMODEL_ERROR_NO_PACKAGE;
    GetModuleFileNameW (NULL, prog_dir, MAX_PATH);
    PathRemoveFileSpecW (prog_dir);
    wchar_t *local = NULL;
    if (SHGetKnownFolderPath (&FOLDERID_LocalAppData, KF_FLAG_CREATE, NULL, &local) != S_OK) {
        say (MB_ICONERROR, L"Can not find your AppData folder.");
        return (1);
    }
    swprintf (data_dir, MAX_PATH, L"%ls\\HamClock", local);
    CoTaskMemFree (local);
    SHCreateDirectoryExW (NULL, data_dir, NULL);
    swprintf (ini, MAX_PATH, L"%ls\\HamClock.ini", data_dir);

    WSADATA wsa;
    WSAStartup (MAKEWORD(2,2), &wsa);
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_STANDARD_CLASSES };
    InitCommonControlsEx (&icc);
    loadSettings();

    WNDCLASSW wc = {0};
    wc.lpfnWndProc = mainProc;
    wc.hInstance = inst;
    wc.lpszClassName = WCLASS;
    wc.hIcon = LoadIconW (inst, MAKEINTRESOURCEW(IDI_APP));
    RegisterClassW (&wc);
    taskbar_msg = RegisterWindowMessageW (L"TaskbarCreated");
    main_w = CreateWindowExW (0, WCLASS, APP, WS_OVERLAPPED, 0, 0, 0, 0, NULL, NULL, inst, NULL);

    tray (NIM_ADD, NULL);
    closeView();                                        // in case one was left from before
    SetTimer (main_w, 1, 300, NULL);
    if (want_launcher)
        openLauncher();                                 // the user starts it from there
    else {
        showStarting (TRUE);
        if (!startEngine())
            quit();
    }

    MSG m;
    while (GetMessageW (&m, NULL, 0, 0) > 0) {
        if (launcher_w && IsDialogMessageW (launcher_w, &m))
            continue;                                   // Tab, Alt+letter and so on in the launcher
        TranslateMessage (&m);
        DispatchMessageW (&m);
    }

    WSACleanup();
    ReleaseMutex (mutex);
    CloseHandle (mutex);
    return (0);
}
