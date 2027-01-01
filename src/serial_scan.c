#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0601

#include <windows.h>
#include <commctrl.h>
#include <setupapi.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

// ---------------- 常量 / 控件 ID ----------------
#define IDC_PORT     1001
#define IDC_REFRESH  1002
#define IDC_BAUD     1003
#define IDC_FUNC     1004
#define IDC_FMT      1005
#define IDC_SLAVE    1006
#define IDC_ADDRFROM 1007
#define IDC_ADDRTO   1008
#define IDC_BAUDFROM 1009
#define IDC_BAUDTO   1010
#define IDC_BTN_BAUD 1011
#define IDC_BTN_ADDR 1012
#define IDC_BTN_FULL 1013
#define IDC_BTN_LIST 1014
#define IDC_BTN_STOP 1015
#define IDC_PROGRESS 1016
#define IDC_LIST     1017
#define IDC_OPEN     1018
#define IDC_SENDEDIT 1019
#define IDC_CRC      1020
#define IDC_SEND     1021
#define IDC_LOG      1022
#define IDC_STATUS   1023

#define WM_APP_LOG      (WM_APP + 1)
#define WM_APP_STATUS   (WM_APP + 2)
#define WM_APP_PROGRESS (WM_APP + 3)
#define WM_APP_ADDROW   (WM_APP + 4)
#define WM_APP_SCANDONE (WM_APP + 5)

static const GUID GUID_COMPORT =
    { 0x86e0d1e0, 0x8089, 0x11d0, { 0x9c, 0xe4, 0x08, 0x00, 0x3e, 0x30, 0x1f, 0x73 } };

static const int g_ladder[] = { 1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200 };
#define LADDER_N ((int)(sizeof(g_ladder) / sizeof(g_ladder[0])))
static const wchar_t *g_allFormats[] = { L"8N1", L"8O1", L"8E1", L"8O2", L"8E2", L"7N1", L"7O1", L"7E1", L"7N2", L"7O2", L"7E2" };
#define FORMAT_N ((int)(sizeof(g_allFormats) / sizeof(g_allFormats[0])))
static const wchar_t *g_fullFormats[] = { L"8N1", L"7N1", L"7N2" };
#define FULLFMT_N ((int)(sizeof(g_fullFormats) / sizeof(g_fullFormats[0])))

typedef struct {
    int dataBits;
    int parity;    // NOPARITY / ODDPARITY / EVENPARITY
    int stopBits;  // ONESTOPBIT / TWOSTOPBITS
    wchar_t text[8];
} Fmt;

typedef struct {
    wchar_t port[16], name[128], vendor[64], vid[8], pid[8];
} PortInfo;

typedef struct {
    int valid, crcOk;
    wchar_t note[300];
} ParseRes;

typedef struct {
    wchar_t type[16], fmt[8], baud[12], slave[8], hex[800], note[300];
} Row;

typedef struct {
    int mode;      // 0 baud scan, 1 addr scan, 2 full scan, 3 listen
    wchar_t port[16];
    int slave, func, baud, from, to;
    Fmt fmt;
    int bauds[20];
    int baudCount;
} Job;

// ---------------- 全局状态 ----------------
static HINSTANCE g_hInst;
static HWND g_hMain, g_hPort, g_hRefresh, g_hBaud, g_hFunc, g_hFmt, g_hSlave, g_hAddrFrom, g_hAddrTo;
static HWND g_hBaudFrom, g_hBaudTo;
static HWND g_hBtnBaud, g_hBtnAddr, g_hBtnFull, g_hBtnListen, g_hBtnStop, g_hProgress, g_hList;
static HWND g_hOpen, g_hSendEdit, g_hCrc, g_hBtnSend, g_hLog, g_hStatus;
static HFONT g_font, g_monoFont;
static PortInfo g_ports[64];
static int g_portCount = 0;
static volatile LONG g_cancel = 0;
static volatile LONG g_running = 0;
static volatile LONG g_manualOpen = 0;
static volatile LONG g_manualStop = 0;
static HANDLE g_manualPort = INVALID_HANDLE_VALUE;
static HANDLE g_rxThread = NULL;
static wchar_t g_logPath[MAX_PATH];

// ---------------- 小工具 ----------------
static void wcat(wchar_t *dst, size_t sz, const wchar_t *src)
{
    size_t l = wcslen(dst);
    if (l + 1 >= sz) return;
    wcsncpy(dst + l, src, sz - l - 1);
    dst[sz - 1] = 0;
}

static void wcat_int(wchar_t *dst, size_t sz, int v)
{
    wchar_t t[24];
    wsprintfW(t, L"%d", v);
    wcat(dst, sz, t);
}

static void wcat_hex2(wchar_t *dst, size_t sz, unsigned v)
{
    wchar_t t[8];
    wsprintfW(t, L"%02X", v & 0xFF);
    wcat(dst, sz, t);
}

static void hexstr(const unsigned char *d, int n, wchar_t *out, size_t outsz)
{
    int i;
    out[0] = 0;
    for (i = 0; i < n; i++) {
        if (i > 0) wcat(out, outsz, L" ");
        wcat_hex2(out, outsz, d[i]);
    }
}

static void ascstr(const unsigned char *d, int n, wchar_t *out, size_t outsz)
{
    int i;
    size_t l = 0;
    for (i = 0; i < n; i++) {
        if (l + 1 >= outsz) break;
        out[l++] = (d[i] >= 32 && d[i] <= 126) ? (wchar_t)d[i] : L'.';
    }
    out[l] = 0;
}

static int crc16(const unsigned char *d, int n)
{
    int crc = 0xFFFF, i, b;
    for (i = 0; i < n; i++) {
        crc ^= d[i];
        for (b = 0; b < 8; b++) {
            if (crc & 1) crc = (crc >> 1) ^ 0xA001;
            else crc >>= 1;
        }
    }
    return crc & 0xFFFF;
}

static void build_frame(int slave, int func, unsigned char out[8])
{
    int crc;
    out[0] = (unsigned char)slave;
    out[1] = (unsigned char)func;
    out[2] = 0; out[3] = 0; out[4] = 0; out[5] = 1;
    crc = crc16(out, 6);
    out[6] = (unsigned char)(crc & 0xFF);
    out[7] = (unsigned char)((crc >> 8) & 0xFF);
}

static int fmt_is_supported(const wchar_t *s)
{
    int i;
    for (i = 0; i < FORMAT_N; i++) {
        if (wcscmp(s, g_allFormats[i]) == 0) return 1;
    }
    return 0;
}

static int fmt_parse(const wchar_t *s, Fmt *f)
{
    wchar_t up[8];
    int i;
    if (!s) return 0;
    while (*s == L' ' || *s == L'\t') s++;
    for (i = 0; i < 7 && s[i]; i++) up[i] = (wchar_t)towupper(s[i]);
    up[i] = 0;
    if (!fmt_is_supported(up)) return 0;
    ZeroMemory(f, sizeof(*f));
    f->dataBits = up[0] - L'0';
    f->parity = (up[1] == L'E') ? EVENPARITY : (up[1] == L'O') ? ODDPARITY : NOPARITY;
    f->stopBits = (up[2] == L'2') ? TWOSTOPBITS : ONESTOPBIT;
    wcscpy(f->text, up);
    return 1;
}

static void fmt_time(wchar_t out[16])
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    wsprintfW(out, L"%02d:%02d:%02d.%03d", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
}

// ---------------- 日志文件 ----------------
static void file_log(const wchar_t *text)
{
    HANDLE h;
    SYSTEMTIME st;
    wchar_t head[64];
    char utf8[4096];
    DWORD written;
    int len;
    GetLocalTime(&st);
    wsprintfW(head, L"[%04d-%02d-%02d %02d:%02d:%02d] ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    {
        wchar_t line[1600];
        line[0] = 0;
        wcat(line, 1600, head);
        wcat(line, 1600, text);
        wcat(line, 1600, L"\r\n");
        len = WideCharToMultiByte(CP_UTF8, 0, line, -1, utf8, (int)sizeof(utf8) - 1, NULL, NULL);
    }
    if (len <= 0) return;
    h = CreateFileW(g_logPath, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    WriteFile(h, utf8, (DWORD)(len - 1), &written, NULL);
    CloseHandle(h);
}

// ---------------- 响应解析 ----------------
static void parse_resp(const unsigned char *d, int n, int slave, ParseRes *r)
{
    int crcCalc, crcRecv, fc;
    const wchar_t *crcTxt;
    unsigned char body[512];
    ZeroMemory(r, sizeof(*r));
    if (n < 4) { wcscpy(r->note, L"字节数不足"); return; }
    if (d[0] != slave) {
        wcscpy(r->note, L"地址不符（首字节 0x");
        wcat_hex2(r->note, 300, d[0]);
        wcat(r->note, 300, L"）");
        return;
    }
    memcpy(body, d, n - 2);
    crcCalc = crc16(body, n - 2);
    crcRecv = (int)d[n - 2] + ((int)d[n - 1] << 8);
    r->crcOk = (crcCalc == crcRecv) ? 1 : 0;
    crcTxt = r->crcOk ? L"正确" : L"错误";
    fc = d[1];
    r->valid = 1;
    if ((fc & 0x80) && n >= 5) {
        wcscpy(r->note, L"从站存在，返回异常码 0x");
        wcat_hex2(r->note, 300, d[2]);
        wcat(r->note, 300, L"  CRC ");
        wcat(r->note, 300, crcTxt);
        return;
    }
    if ((fc == 3 || fc == 4) && n >= 7 && d[2] >= 2) {
        int val = ((int)d[3] << 8) + (int)d[4];
        wsprintfW(r->note, L"寄存器 0000 = %d（0x%04X）  CRC ", val, val);
        wcat(r->note, 300, crcTxt);
        return;
    }
    if ((fc == 1 || fc == 2) && n >= 6) {
        wsprintfW(r->note, L"状态字节 = 0x%02X  CRC ", d[3]);
        wcat(r->note, 300, crcTxt);
        return;
    }
    wsprintfW(r->note, L"未知响应 功能码 0x%02X  CRC ", fc);
    wcat(r->note, 300, crcTxt);
}

// ---------------- 串口 ----------------
static HANDLE port_open(const wchar_t *port, int baud, const Fmt *f)
{
    wchar_t name[64];
    HANDLE h;
    DCB dcb;
    COMMTIMEOUTS to;
    wsprintfW(name, L"\\\\.\\%s", port);
    h = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return h;
    ZeroMemory(&dcb, sizeof(dcb));
    dcb.DCBlength = sizeof(dcb);
    if (!GetCommState(h, &dcb)) { CloseHandle(h); return INVALID_HANDLE_VALUE; }
    dcb.BaudRate = (DWORD)baud;
    dcb.ByteSize = (BYTE)f->dataBits;
    dcb.Parity = (BYTE)f->parity;
    dcb.StopBits = (BYTE)f->stopBits;
    dcb.fBinary = TRUE;
    dcb.fParity = (f->parity != NOPARITY) ? TRUE : FALSE;
    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fDtrControl = DTR_CONTROL_ENABLE;
    dcb.fDsrSensitivity = FALSE;
    dcb.fOutX = FALSE;
    dcb.fInX = FALSE;
    dcb.fRtsControl = RTS_CONTROL_ENABLE;
    dcb.fAbortOnError = FALSE;
    if (!SetCommState(h, &dcb)) { CloseHandle(h); return INVALID_HANDLE_VALUE; }
    ZeroMemory(&to, sizeof(to));
    to.ReadIntervalTimeout = 50;
    to.ReadTotalTimeoutMultiplier = 0;
    to.ReadTotalTimeoutConstant = 50;
    to.WriteTotalTimeoutMultiplier = 0;
    to.WriteTotalTimeoutConstant = 500;
    SetCommTimeouts(h, &to);
    return h;
}

static int port_read(HANDLE h, unsigned char *buf, int maxlen, int timeoutMs)
{
    int total = 0;
    ULONGLONG start = GetTickCount64(), last = 0, now;
    while ((int)(GetTickCount64() - start) < timeoutMs) {
        DWORD got = 0;
        if (ReadFile(h, buf + total, (DWORD)(maxlen - total), &got, NULL) && got > 0) {
            total += (int)got;
            last = GetTickCount64();
        }
        now = GetTickCount64();
        if (total > 0 && (int)(now - last) >= 40) break;
        if (total >= maxlen) break;
    }
    return total;
}

static int probe(const wchar_t *port, int baud, const Fmt *f, const unsigned char frame[8],
                 int timeoutMs, unsigned char *out, int maxout)
{
    HANDLE h = port_open(port, baud, f);
    DWORD w = 0;
    int n = 0;
    if (h == INVALID_HANDLE_VALUE) return 0;
    PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
    WriteFile(h, frame, 8, &w, NULL);
    n = port_read(h, out, maxout, timeoutMs);
    CloseHandle(h);
    return n;
}

// ---------------- 串口枚举 ----------------
static int parse_com_number(const wchar_t *s)
{
    const wchar_t *p = s;
    while ((p = wcsstr(p, L"COM")) != NULL) {
        if (p[3] >= L'0' && p[3] <= L'9') return _wtoi(p + 3);
        p += 3;
    }
    return -1;
}

static void sort_ports(void)
{
    int i, j;
    for (i = 1; i < g_portCount; i++) {
        PortInfo tmp = g_ports[i];
        j = i - 1;
        while (j >= 0 && parse_com_number(g_ports[j].port) > parse_com_number(tmp.port)) {
            g_ports[j + 1] = g_ports[j];
            j--;
        }
        g_ports[j + 1] = tmp;
    }
}

static void extract_vidpid(const wchar_t *s, wchar_t *vid, wchar_t *pid)
{
    const wchar_t *p;
    int i;
    vid[0] = 0; pid[0] = 0;
    p = wcsstr(s, L"VID_");
    if (p) { for (i = 0; i < 4 && p[4 + i]; i++) vid[i] = p[4 + i]; vid[i] = 0; }
    p = wcsstr(s, L"PID_");
    if (p) { for (i = 0; i < 4 && p[4 + i]; i++) pid[i] = p[4 + i]; pid[i] = 0; }
}

static void enum_ports(void)
{
    HDEVINFO hdi;
    g_portCount = 0;
    hdi = SetupDiGetClassDevsW(&GUID_COMPORT, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (hdi != INVALID_HANDLE_VALUE) {
        SP_DEVICE_INTERFACE_DATA did;
        DWORD idx = 0;
        ZeroMemory(&did, sizeof(did));
        did.cbSize = sizeof(did);
        while (g_portCount < 64 && SetupDiEnumDeviceInterfaces(hdi, NULL, &GUID_COMPORT, idx, &did)) {
            DWORD need = 0, type = 0, sz;
            SP_DEVINFO_DATA devInfo;
            wchar_t friendly[256], mfg[128], hwid[512];
            idx++;
            SetupDiGetDeviceInterfaceDetailW(hdi, &did, NULL, 0, &need, NULL);
            if (need == 0) continue;
            {
                SP_DEVICE_INTERFACE_DETAIL_DATA_W *pd = (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)malloc(need);
                ZeroMemory(&devInfo, sizeof(devInfo));
                devInfo.cbSize = sizeof(devInfo);
                pd->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
                friendly[0] = 0; mfg[0] = 0; hwid[0] = 0;
                if (SetupDiGetDeviceInterfaceDetailW(hdi, &did, pd, need, &need, &devInfo)) {
                    sz = sizeof(friendly);
                    SetupDiGetDeviceRegistryPropertyW(hdi, &devInfo, SPDRP_FRIENDLYNAME, &type, (PBYTE)friendly, sz, NULL);
                    sz = sizeof(mfg);
                    SetupDiGetDeviceRegistryPropertyW(hdi, &devInfo, SPDRP_MFG, &type, (PBYTE)mfg, sz, NULL);
                    sz = sizeof(hwid);
                    SetupDiGetDeviceRegistryPropertyW(hdi, &devInfo, SPDRP_HARDWAREID, &type, (PBYTE)hwid, sz, NULL);
                    if (friendly[0] && parse_com_number(friendly) > 0) {
                        PortInfo *pi = &g_ports[g_portCount];
                        const wchar_t *lp = wcsstr(friendly, L"(");
                        ZeroMemory(pi, sizeof(*pi));
                        wsprintfW(pi->port, L"COM%d", parse_com_number(friendly));
                        /* name = friendly 去掉 "(COMx)" */
                        {
                            int n = 0;
                            while (friendly[n] && &friendly[n] < lp) n++;
                            while (n > 0 && friendly[n - 1] == L' ') n--;
                            wcsncpy(pi->name, friendly, n < 127 ? n : 127);
                            pi->name[n < 127 ? n : 127] = 0;
                        }
                        wcsncpy(pi->vendor, mfg, 63);
                        extract_vidpid(hwid[0] ? hwid : pd->DevicePath, pi->vid, pi->pid);
                        g_portCount++;
                    }
                }
                free(pd);
            }
        }
        SetupDiDestroyDeviceInfoList(hdi);
    }
    if (g_portCount == 0) {
        int i;
        for (i = 1; i < 256 && g_portCount < 64; i++) {
            wchar_t name[32];
            HANDLE h;
            wsprintfW(name, L"\\\\.\\COM%d", i);
            h = CreateFileW(name, 0, 0, NULL, OPEN_EXISTING, 0, NULL);
            if (h != INVALID_HANDLE_VALUE) {
                PortInfo *pi = &g_ports[g_portCount++];
                ZeroMemory(pi, sizeof(*pi));
                wsprintfW(pi->port, L"COM%d", i);
                wcscpy(pi->name, pi->port);
                CloseHandle(h);
            }
        }
    }
    sort_ports();
}

static void fill_port_combo(void)
{
    int i;
    SendMessageW(g_hPort, CB_RESETCONTENT, 0, 0);
    for (i = 0; i < g_portCount; i++) {
        wchar_t disp[300];
        disp[0] = 0;
        wcat(disp, 300, g_ports[i].port);
        wcat(disp, 300, L"  ");
        wcat(disp, 300, g_ports[i].name);
        if (g_ports[i].vendor[0]) { wcat(disp, 300, L"  "); wcat(disp, 300, g_ports[i].vendor); }
        if (g_ports[i].vid[0] || g_ports[i].pid[0]) {
            wcat(disp, 300, L" [");
            wcat(disp, 300, g_ports[i].vid);
            wcat(disp, 300, L":");
            wcat(disp, 300, g_ports[i].pid);
            wcat(disp, 300, L"]");
        }
        SendMessageW(g_hPort, CB_ADDSTRING, 0, (LPARAM)disp);
    }
    if (g_portCount > 0) SendMessageW(g_hPort, CB_SETCURSEL, 0, 0);
}

static int get_selected_port(wchar_t *port, int portsz)
{
    int sel = (int)SendMessageW(g_hPort, CB_GETCURSEL, 0, 0);
    if (sel < 0 || sel >= g_portCount) return 0;
    wcsncpy(port, g_ports[sel].port, portsz - 1);
    port[portsz - 1] = 0;
    return 1;
}

static int get_text_trim(HWND h, wchar_t *buf, int sz)
{
    int n = GetWindowTextW(h, buf, sz);
    while (n > 0 && (buf[n - 1] == L' ' || buf[n - 1] == L'\r' || buf[n - 1] == L'\n' || buf[n - 1] == L'\t')) buf[--n] = 0;
    return n;
}

// ---------------- 线程安全的 UI 投递 ----------------
static void ui_log(const wchar_t *line)
{
    size_t l = wcslen(line);
    wchar_t *p = (wchar_t *)malloc((l + 2) * sizeof(wchar_t));
    if (!p) return;
    wcscpy(p, line);
    PostMessageW(g_hMain, WM_APP_LOG, (WPARAM)p, 0);
}

static void ui_status(const wchar_t *s)
{
    size_t l = wcslen(s);
    wchar_t *p = (wchar_t *)malloc((l + 2) * sizeof(wchar_t));
    if (!p) return;
    wcscpy(p, s);
    PostMessageW(g_hMain, WM_APP_STATUS, (WPARAM)p, 0);
}

static void ui_progress(int pct)
{
    PostMessageW(g_hMain, WM_APP_PROGRESS, (WPARAM)pct, 0);
}

static void ui_addrow(const wchar_t *type, const wchar_t *fmt, int baud, int slave, const wchar_t *hex, const wchar_t *note)
{
    Row *r = (Row *)malloc(sizeof(Row));
    if (!r) return;
    ZeroMemory(r, sizeof(*r));
    wcsncpy(r->type, type, 15);
    wcsncpy(r->fmt, fmt, 7);
    wsprintfW(r->baud, L"%d", baud);
    wsprintfW(r->slave, L"%d", slave);
    wcsncpy(r->hex, hex, 799);
    wcsncpy(r->note, note, 299);
    PostMessageW(g_hMain, WM_APP_ADDROW, (WPARAM)r, 0);
}

static void refresh_enabled(void)
{
    BOOL scanning = g_running != 0;
    BOOL man = g_manualOpen != 0;
    BOOL scanEnabled = (!scanning && !man);
    BOOL sendEnabled = (man && !scanning);
    EnableWindow(g_hBtnBaud, scanEnabled);
    EnableWindow(g_hBtnAddr, scanEnabled);
    EnableWindow(g_hBtnFull, scanEnabled);
    EnableWindow(g_hBtnListen, scanEnabled);
    EnableWindow(g_hRefresh, scanEnabled);
    EnableWindow(g_hPort, scanEnabled);
    EnableWindow(g_hBaud, scanEnabled);
    EnableWindow(g_hFunc, scanEnabled);
    EnableWindow(g_hFmt, scanEnabled);
    EnableWindow(g_hBaudFrom, scanEnabled);
    EnableWindow(g_hBaudTo, scanEnabled);
    EnableWindow(g_hSlave, scanEnabled);
    EnableWindow(g_hAddrFrom, scanEnabled);
    EnableWindow(g_hAddrTo, scanEnabled);
    EnableWindow(g_hBtnStop, scanning);
    EnableWindow(g_hOpen, !scanning);
    EnableWindow(g_hSendEdit, sendEnabled);
    EnableWindow(g_hCrc, sendEnabled);
    EnableWindow(g_hBtnSend, sendEnabled);
}

// ---------------- 扫描实现（工作线程内调用） ----------------
static void scan_baud(const Job *j)
{
    unsigned char frame[8], data[256];
    int i, n, hits = 0;
    wchar_t line[1024], hex[800], ts[16];
    wsprintfW(line, L"开始扫描 %s 的波特率（从站地址 %d，功能码 %d，帧格式 %s）", j->port, j->slave, j->func, j->fmt.text);
    ui_log(line);
    build_frame(j->slave, j->func, frame);
    for (i = 0; i < LADDER_N; i++) {
        if (g_cancel) { ui_log(L"已停止。"); ui_status(L"已停止。"); return; }
        ui_progress(100 * i / LADDER_N);
        wsprintfW(line, L"正在测试 %d bps / %s ...", g_ladder[i], j->fmt.text);
        ui_status(line);
        n = probe(j->port, g_ladder[i], &j->fmt, frame, 300, data, 256);
        if (n > 0) {
            ParseRes pr;
            hits++;
            parse_resp(data, n, j->slave, &pr);
            hexstr(data, n, hex, 800);
            line[0] = 0;
            wcat(line, 1024, L"    ");
            wcat_int(line, 1024, g_ladder[i]);
            wcat(line, 1024, L" bps / ");
            wcat(line, 1024, j->fmt.text);
            wcat(line, 1024, L"  有响应: ");
            wcat(line, 1024, hex);
            if (pr.valid) { wcat(line, 1024, L"  | "); wcat(line, 1024, pr.note); }
            ui_log(line);
            ui_addrow(L"波特率", j->fmt.text, g_ladder[i], j->slave, hex, pr.valid ? pr.note : L"有响应但解析失败");
            file_log(line);
        } else {
            line[0] = 0;
            wcat(line, 1024, L"    ");
            wcat_int(line, 1024, g_ladder[i]);
            wcat(line, 1024, L" bps / ");
            wcat(line, 1024, j->fmt.text);
            wcat(line, 1024, L"  无响应");
            ui_log(line);
        }
    }
    ui_progress(100);
    if (hits == 0) {
        ui_status(L"波特率扫描完成：无响应。");
        ui_log(L"未在任何常用波特率上收到响应，可能原因：");
        ui_log(L"  1) 从站地址不对    -> 用「扫描从站地址」或「全面扫描」");
        ui_log(L"  2) 功能码不支持    -> 换 04 / 01 再试");
        ui_log(L"  3) 485 A/B 反接、设备未上电、缺终端电阻");
        ui_log(L"  4) 非 Modbus 协议  -> 用「开始监听」看原始报文");
    } else {
        wsprintfW(line, L"波特率扫描完成，命中 %d 个。", hits);
        ui_status(line);
    }
    (void)ts;
}

static void scan_addr(const Job *j)
{
    unsigned char frame[8], data[256];
    HANDLE h;
    int a, n, hits = 0, total = j->to - j->from + 1;
    wchar_t line[1024], hex[800], tmp[300];
    wsprintfW(line, L"开始扫描 %s @ %d bps 的从站地址（%d ~ %d，功能码 %d，帧格式 %s）",
              j->port, j->baud, j->from, j->to, j->func, j->fmt.text);
    ui_log(line);
    h = port_open(j->port, j->baud, &j->fmt);
    if (h == INVALID_HANDLE_VALUE) {
        ui_log(L"无法打开端口。");
        ui_status(L"无法打开端口。");
        return;
    }
    for (a = j->from; a <= j->to; a++) {
        if (g_cancel) { ui_log(L"已停止。"); ui_status(L"已停止。"); break; }
        ui_progress(100 * (a - j->from) / (total > 0 ? total : 1));
        wsprintfW(line, L"正在探测地址 %d/%d（%d bps / %s）...", a, j->to, j->baud, j->fmt.text);
        ui_status(line);
        build_frame(a, j->func, frame);
        PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
        {
            DWORD w = 0;
            WriteFile(h, frame, 8, &w, NULL);
        }
        n = port_read(h, data, 256, 250);
        if (n > 0) {
            ParseRes pr;
            parse_resp(data, n, a, &pr);
            if (pr.valid) {
                hits++;
                hexstr(data, n, hex, 800);
                wsprintfW(line, L"  [命中] 从站地址 %d   [%s]   %s", a, hex, pr.note);
                ui_log(line);
                ui_addrow(L"从站地址", j->fmt.text, j->baud, a, hex, pr.note);
                file_log(line);
            }
        }
    }
    CloseHandle(h);
    if (!g_cancel) ui_progress(100);
    if (hits == 0) {
        if (g_cancel) ui_status(L"已停止。");
        else { ui_status(L"地址扫描完成：未发现从站。"); ui_log(L"未发现从站（该波特率 / 功能码下无响应）。"); }
    } else {
        wsprintfW(line, L"地址扫描完成，发现 %d 个从站。", hits);
        ui_status(line);
    }
    (void)tmp;
}

static void scan_full(const Job *j)
{
    int fi, bi, a;
    int hits = 0, done = 0;
    int total = FULLFMT_N * j->baudCount * (j->to - j->from + 1);
    wchar_t line[1024], hex[800], notes[400];
    int bi_, a_;
    (void)bi_; (void)a_;

    line[0] = 0;
    wcat(line, 1024, L"开始全面扫描 ");
    wcat(line, 1024, j->port);
    wcat(line, 1024, L"：帧格式 3 种（8N1/7N1/7N2）× 波特率 ");
    wcat_int(line, 1024, j->baudCount);
    wcat(line, 1024, L" 档（");
    for (bi = 0; bi < j->baudCount; bi++) {
        if (bi > 0) wcat(line, 1024, L",");
        wcat_int(line, 1024, j->bauds[bi]);
    }
    wcat(line, 1024, L"）× 地址 ");
    wcat_int(line, 1024, j->from);
    wcat(line, 1024, L"~");
    wcat_int(line, 1024, j->to);
    wcat(line, 1024, L"（功能码 ");
    wcat_int(line, 1024, j->func);
    wcat(line, 1024, L"）");
    ui_log(line);

    for (fi = 0; fi < FULLFMT_N; fi++) {
        Fmt ff;
        if (!fmt_parse(g_fullFormats[fi], &ff)) continue;
        if (g_cancel) { ui_log(L"已停止。"); ui_status(L"已停止。"); return; }
        wsprintfW(line, L"── [%d/%d] 帧格式 %s 开始（波特率 %d 档 × 地址 %d~%d）──",
                  fi + 1, FULLFMT_N, ff.text, j->baudCount, j->from, j->to);
        ui_log(line);
        for (bi = 0; bi < j->baudCount; bi++) {
            HANDLE h;
            int found = 0;
            if (g_cancel) { ui_log(L"已停止。"); ui_status(L"已停止。"); return; }
            h = port_open(j->port, j->bauds[bi], &ff);
            if (h == INVALID_HANDLE_VALUE) {
                ui_log(L"    无法打开端口 / 无法设置该波特率，跳过。");
                done += (j->to - j->from + 1);
                continue;
            }
            for (a = j->from; a <= j->to; a++) {
                unsigned char frame[8], data[256];
                int n;
                if (g_cancel) { CloseHandle(h); ui_log(L"已停止。"); ui_status(L"已停止。"); return; }
                ui_progress(100 * done / (total > 0 ? total : 1));
                wsprintfW(line, L"帧格式 %s（%d/%d），%d bps，地址 %d/%d ...",
                          ff.text, fi + 1, FULLFMT_N, j->bauds[bi], a, j->to);
                ui_status(line);
                done++;
                build_frame(a, j->func, frame);
                PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
                {
                    DWORD w = 0;
                    WriteFile(h, frame, 8, &w, NULL);
                }
                n = port_read(h, data, 256, 220);
                if (n > 0) {
                    ParseRes pr;
                    parse_resp(data, n, a, &pr);
                    if (pr.valid && pr.crcOk) wcsncpy(notes, pr.note, 399);
                    else if (pr.valid) { wcscpy(notes, L"有响应（CRC 不符）: "); wcat(notes, 400, pr.note); }
                    else { wcscpy(notes, L"有响应（"); wcat(notes, 400, pr.note); wcat(notes, 400, L"）"); }
                    hits++;
                    found++;
                    hexstr(data, n, hex, 800);
                    wsprintfW(line, L"  [命中] %d bps / %s 从站 %d   [%s]   %s", j->bauds[bi], ff.text, a, hex, notes);
                    ui_log(line);
                    ui_addrow(L"全面扫描", ff.text, j->bauds[bi], a, hex, notes);
                    file_log(line);
                }
            }
            CloseHandle(h);
            wsprintfW(line, L"  %7d bps / %s 完成：探测 %d 个地址，命中 %d", j->bauds[bi], ff.text, j->to - j->from + 1, found);
            ui_log(line);
        }
    }
    ui_progress(100);
    if (hits == 0) {
        ui_status(L"全面扫描完成：全部组合无有效响应。");
        ui_log(L"全部组合无有效响应。");
    } else {
        wsprintfW(line, L"全面扫描完成，共命中 %d 个组合。", hits);
        ui_status(line);
    }
}

static void scan_listen(const Job *j)
{
    HANDLE h;
    unsigned char buf[1024], pending[4096];
    int plen = 0;
    ULONGLONG start, last = 0, now;
    wchar_t line[1600], hex[800], asc[600], ts[16];
    wchar_t hdr[300];
    wsprintfW(hdr, L"开始监听 %s @ %d bps / %s ...", j->port, j->baud, j->fmt.text);
    ui_log(hdr);
    wsprintfW(hdr, L"正在监听 %s @ %d bps / %s（点「停止」结束）...", j->port, j->baud, j->fmt.text);
    ui_status(hdr);
    h = port_open(j->port, j->baud, &j->fmt);
    if (h == INVALID_HANDLE_VALUE) { ui_log(L"无法打开端口。"); ui_status(L"无法打开端口。"); return; }
    start = GetTickCount64();
    while (!g_cancel) {
        DWORD got = 0;
        if (ReadFile(h, buf, sizeof(buf), &got, NULL) && got > 0) {
            if (plen + (int)got > (int)sizeof(pending)) got = (DWORD)(sizeof(pending) - plen);
            if (got > 0) {
                memcpy(pending + plen, buf, got);
                plen += (int)got;
                last = GetTickCount64();
            }
        }
        now = GetTickCount64();
        if (plen > 0 && ((int)(now - last) >= 60 || g_cancel)) {
            fmt_time(ts);
            hexstr(pending, plen, hex, 800);
            ascstr(pending, plen, asc, 600);
            wsprintfW(line, L"[%s] %3d 字节  %s  |%s|", ts, plen, hex, asc);
            ui_log(line);
            plen = 0;
        }
    }
    if (plen > 0) {
        fmt_time(ts);
        hexstr(pending, plen, hex, 800);
        ascstr(pending, plen, asc, 600);
        wsprintfW(line, L"[%s] %3d 字节  %s  |%s|", ts, plen, hex, asc);
        ui_log(line);
    }
    CloseHandle(h);
    ui_status(L"监听结束。");
    ui_log(L"监听结束。");
    (void)start;
}

static DWORD WINAPI job_thread(LPVOID lp)
{
    Job *j = (Job *)lp;
    if (j->mode == 0) scan_baud(j);
    else if (j->mode == 1) scan_addr(j);
    else if (j->mode == 2) scan_full(j);
    else scan_listen(j);
    free(j);
    PostMessageW(g_hMain, WM_APP_SCANDONE, 0, 0);
    return 0;
}

// ---------------- 手动收发 ----------------
static DWORD WINAPI manual_rx_thread(LPVOID lp)
{
    HANDLE h = (HANDLE)lp;
    unsigned char buf[1024], pending[4096];
    int plen = 0;
    ULONGLONG last = 0, now;
    wchar_t line[1600], hex[800], asc[600], ts[16];
    while (!g_manualStop) {
        DWORD got = 0;
        if (ReadFile(h, buf, sizeof(buf), &got, NULL) && got > 0) {
            if (plen + (int)got > (int)sizeof(pending)) got = (DWORD)(sizeof(pending) - plen);
            if (got > 0) { memcpy(pending + plen, buf, got); plen += (int)got; last = GetTickCount64(); }
        }
        now = GetTickCount64();
        if (plen > 0 && ((int)(now - last) >= 60 || g_manualStop)) {
            fmt_time(ts);
            hexstr(pending, plen, hex, 800);
            ascstr(pending, plen, asc, 600);
            wsprintfW(line, L"[RX %s] %s  |%s|  (%d 字节)", ts, hex, asc, plen);
            ui_log(line);
            plen = 0;
        }
    }
    return 0;
}

static int parse_hex_input(const wchar_t *s, unsigned char *out, int maxout)
{
    int hi = -1, n = 0;
    for (; *s; s++) {
        wchar_t c = *s;
        int v = -1;
        if (c >= L'0' && c <= L'9') v = c - L'0';
        else if (c >= L'a' && c <= L'f') v = c - L'a' + 10;
        else if (c >= L'A' && c <= L'F') v = c - L'A' + 10;
        else if (c == L' ' || c == L',' || c == L'-' || c == L'\t' || c == L'\r' || c == L'\n') continue;
        else return -1;
        if (hi < 0) hi = v;
        else {
            if (n >= maxout) return -2;
            out[n++] = (unsigned char)((hi << 4) | v);
            hi = -1;
        }
    }
    if (hi >= 0) return -1;
    return n;
}

static void close_manual(void)
{
    InterlockedExchange(&g_manualStop, 1);
    if (g_rxThread) {
        WaitForSingleObject(g_rxThread, 800);
        CloseHandle(g_rxThread);
        g_rxThread = NULL;
    }
    if (g_manualPort != INVALID_HANDLE_VALUE) {
        CloseHandle(g_manualPort);
        g_manualPort = INVALID_HANDLE_VALUE;
    }
    InterlockedExchange(&g_manualOpen, 0);
    SetWindowTextW(g_hOpen, L"打开串口");
    refresh_enabled();
    ui_status(L"串口已关闭。");
    ui_log(L"=== 串口已关闭 ===");
}

static void toggle_manual(void)
{
    wchar_t port[16], baudTxt[32], fmtTxt[32], line[600];
    int baud, i;
    Fmt f;
    HANDLE h;
    if (g_manualOpen) { close_manual(); return; }
    if (g_running) return;
    if (!get_selected_port(port, 16)) { MessageBoxW(g_hMain, L"没有可用串口，请插好设备后点「刷新」。", L"提示", MB_OK | MB_ICONINFORMATION); return; }
    get_text_trim(g_hBaud, baudTxt, 32);
    baud = _wtoi(baudTxt);
    if (baud <= 0) { MessageBoxW(g_hMain, L"波特率无效，请输入正整数（如 9600）。", L"提示", MB_OK | MB_ICONINFORMATION); return; }
    get_text_trim(g_hFmt, fmtTxt, 32);
    if (!fmt_parse(fmtTxt, &f)) { MessageBoxW(g_hMain, L"帧格式仅支持 8N1、8O1、8E1、8O2、8E2、7N1、7O1、7E1、7N2、7O2、7E2", L"提示", MB_OK | MB_ICONINFORMATION); return; }
    h = port_open(port, baud, &f);
    if (h == INVALID_HANDLE_VALUE) {
        wsprintfW(line, L"无法打开端口 %s，可能被占用或不存在。", port);
        MessageBoxW(g_hMain, line, L"错误", MB_OK | MB_ICONERROR);
        return;
    }
    g_manualPort = h;
    InterlockedExchange(&g_manualOpen, 1);
    InterlockedExchange(&g_manualStop, 0);
    refresh_enabled();
    SetWindowTextW(g_hOpen, L"关闭串口");
    wsprintfW(line, L"串口已打开：%s @ %d bps / %s", port, baud, f.text);
    ui_status(line);
    line[0] = 0;
    wcat(line, 600, L"=== 已打开 ");
    wcat(line, 600, port);
    wcat(line, 600, L" @ ");
    wcat_int(line, 600, baud);
    wcat(line, 600, L" bps / ");
    wcat(line, 600, f.text);
    wcat(line, 600, L"，可手动发送；接收数据实时显示 ===");
    ui_log(line);
    g_rxThread = CreateThread(NULL, 0, manual_rx_thread, h, 0, NULL);
    (void)i;
}

static void do_send(void)
{
    wchar_t txt[1024], hex[800], asc[600], ts[16], line[1600];
    unsigned char payload[512], frame[520];
    int n, i, flen, addCrc;
    DWORD w = 0;
    if (!g_manualOpen || g_manualPort == INVALID_HANDLE_VALUE) return;
    get_text_trim(g_hSendEdit, txt, 1024);
    n = parse_hex_input(txt, payload, 512);
    if (n == -1) { MessageBoxW(g_hMain, L"输入含非法字符：只接受 0-9、A-F（空格/逗号分隔可选）；HEX 长度必须是偶数", L"提示", MB_OK | MB_ICONINFORMATION); return; }
    if (n == 0) { MessageBoxW(g_hMain, L"请输入要发送的数据（HEX），例如：01 03 00 00 00 01", L"提示", MB_OK | MB_ICONINFORMATION); return; }
    if (n == -2) { MessageBoxW(g_hMain, L"发送数据过长（最多 512 字节）", L"提示", MB_OK | MB_ICONINFORMATION); return; }
    addCrc = (SendMessageW(g_hCrc, BM_GETCHECK, 0, 0) == BST_CHECKED);
    flen = n;
    memcpy(frame, payload, n);
    if (addCrc) {
        int crc = crc16(payload, n);
        frame[n] = (unsigned char)(crc & 0xFF);
        frame[n + 1] = (unsigned char)((crc >> 8) & 0xFF);
        flen = n + 2;
    }
    if (!WriteFile(g_manualPort, frame, (DWORD)flen, &w, NULL)) {
        ui_log(L"[TX 失败] 写入串口失败");
        return;
    }
    fmt_time(ts);
    hexstr(frame, flen, hex, 800);
    ascstr(frame, flen, asc, 600);
    wsprintfW(line, L"[TX %s] %s  |%s|  (%d 字节%s)", ts, hex, asc, flen, addCrc ? L"，已追加 CRC16" : L"");
    ui_log(line);
    (void)i;
}

// ---------------- 启动扫描 ----------------
static int parse_int_edit(HWND h, int defVal, int minv, int maxv)
{
    wchar_t t[32];
    int v;
    get_text_trim(h, t, 32);
    if (!t[0]) return defVal;
    v = _wtoi(t);
    if (v < minv || v > maxv) return defVal;
    return v;
}

static void clear_results_and_log(void)
{
    SendMessageW(g_hList, LVM_DELETEALLITEMS, 0, 0);
    SetWindowTextW(g_hLog, L"");
    SendMessageW(g_hProgress, PBM_SETPOS, 0, 0);
}

static void start_job(int mode)
{
    wchar_t port[16], baudTxt[32], fmtTxt[32], line[300];
    int slave, addrFrom, addrTo, func, baud, i, n;
    Fmt f;
    Job *j;
    HANDLE h;
    if (g_running) return;
    if (g_manualOpen) { MessageBoxW(g_hMain, L"请先点「关闭串口」退出手动模式，再开始扫描。", L"提示", MB_OK | MB_ICONINFORMATION); return; }
    if (!get_selected_port(port, 16)) { MessageBoxW(g_hMain, L"没有可用串口，请插好设备后点「刷新」。", L"提示", MB_OK | MB_ICONINFORMATION); return; }
    slave = parse_int_edit(g_hSlave, 1, 0, 255);
    addrFrom = parse_int_edit(g_hAddrFrom, 0, 0, 255);
    addrTo = parse_int_edit(g_hAddrTo, 255, 0, 255);
    n = (int)SendMessageW(g_hFunc, CB_GETCURSEL, 0, 0);
    func = (n == 1) ? 4 : (n == 2) ? 1 : (n == 3) ? 2 : 3;
    get_text_trim(g_hFmt, fmtTxt, 32);
    if (!fmt_parse(fmtTxt, &f)) { MessageBoxW(g_hMain, L"帧格式仅支持 8N1、8O1、8E1、8O2、8E2、7N1、7O1、7E1、7N2、7O2、7E2", L"提示", MB_OK | MB_ICONINFORMATION); return; }
    get_text_trim(g_hBaud, baudTxt, 32);
    baud = _wtoi(baudTxt);
    if (baud <= 0) { MessageBoxW(g_hMain, L"波特率无效，请输入正整数（如 9600）。", L"提示", MB_OK | MB_ICONINFORMATION); return; }
    if ((mode == 1 || mode == 2) && addrFrom > addrTo) { MessageBoxW(g_hMain, L"起始地址不能大于结束地址。", L"提示", MB_OK | MB_ICONINFORMATION); return; }

    j = (Job *)calloc(1, sizeof(Job));
    if (!j) return;
    j->mode = mode;
    wcsncpy(j->port, port, 15);
    j->slave = slave; j->func = func; j->baud = baud;
    j->from = addrFrom; j->to = addrTo;
    j->fmt = f;

    if (mode == 2) {
        int bfs = 0, bts = 0;
        wchar_t t1[32], t2[32];
        get_text_trim(g_hBaudFrom, t1, 32);
        get_text_trim(g_hBaudTo, t2, 32);
        bfs = _wtoi(t1); bts = _wtoi(t2);
        if (bfs <= 0 || bts <= 0) { free(j); MessageBoxW(g_hMain, L"全面扫描的起始/结束波特率无效，请输入正整数（如 1200 ~ 115200）。", L"提示", MB_OK | MB_ICONINFORMATION); return; }
        if (bfs > bts) { free(j); MessageBoxW(g_hMain, L"起始波特率不能大于结束波特率。", L"提示", MB_OK | MB_ICONINFORMATION); return; }
        j->baudCount = 0;
        for (i = 0; i < LADDER_N; i++) {
            if (g_ladder[i] >= bfs && g_ladder[i] <= bts) j->bauds[j->baudCount++] = g_ladder[i];
        }
        {
            int hasF = 0, hasT = 0;
            for (i = 0; i < j->baudCount; i++) { if (j->bauds[i] == bfs) hasF = 1; if (j->bauds[i] == bts) hasT = 1; }
            if (!hasF && j->baudCount < 19) j->bauds[j->baudCount++] = bfs;
            if (!hasT && j->baudCount < 19) j->bauds[j->baudCount++] = bts;
        }
        /* 简单排序 */
        for (i = 0; i < j->baudCount; i++) {
            int k;
            for (k = i + 1; k < j->baudCount; k++) {
                if (j->bauds[k] < j->bauds[i]) { int t = j->bauds[i]; j->bauds[i] = j->bauds[k]; j->bauds[k] = t; }
            }
        }
        /* 去重 */
        {
            int cnt = 0;
            for (i = 0; i < j->baudCount; i++) {
                if (cnt == 0 || j->bauds[cnt - 1] != j->bauds[i]) j->bauds[cnt++] = j->bauds[i];
            }
            j->baudCount = cnt;
        }
        if (j->baudCount <= 0) { free(j); MessageBoxW(g_hMain, L"波特率范围内没有可用的波特率。", L"提示", MB_OK | MB_ICONINFORMATION); return; }
        {
            int addrCount = addrTo - addrFrom + 1;
            if (addrCount > 32)
            {
                int probes = FULLFMT_N * j->baudCount * addrCount;
                int secs = probes * 250 / 1000;
                wchar_t qmsg[320];
                wsprintfW(qmsg, L"地址范围 %d~%d 共 %d 个地址：\n帧格式 3 种 × 波特率 %d 档 × 地址 %d 个 = %d 次探测，\n预计约 %d 秒（约 %d 分钟）。\n\n继续全面扫描吗？",
                          addrFrom, addrTo, addrCount, j->baudCount, addrCount, probes, secs, (secs + 59) / 60);
                if (MessageBoxW(g_hMain, qmsg, L"确认", MB_YESNO | MB_ICONQUESTION) != IDYES) { free(j); return; }
            }
        }
    }

    /* 预检端口可打开 */
    h = port_open(port, 9600, &(Fmt){8, NOPARITY, ONESTOPBIT, L"8N1"});
    if (h == INVALID_HANDLE_VALUE) {
        free(j);
        wsprintfW(line, L"无法打开端口 %s，可能被占用或不存在。", port);
        MessageBoxW(g_hMain, line, L"错误", MB_OK | MB_ICONERROR);
        return;
    }
    CloseHandle(h);

    if (mode != 3) clear_results_and_log();
    else { SetWindowTextW(g_hLog, L""); SendMessageW(g_hProgress, PBM_SETPOS, 0, 0); }

    InterlockedExchange(&g_cancel, 0);
    InterlockedExchange(&g_running, 1);
    refresh_enabled();
    CreateThread(NULL, 0, job_thread, j, 0, NULL);
}

// ---------------- 窗口过程 ----------------
static void append_log_ui(const wchar_t *line)
{
    int len = GetWindowTextLengthW(g_hLog);
    SendMessageW(g_hLog, EM_SETSEL, (WPARAM)len, (LPARAM)len);
    {
        wchar_t *buf = (wchar_t *)malloc((wcslen(line) + 3) * sizeof(wchar_t));
        if (!buf) return;
        wcscpy(buf, line);
        wcscat(buf, L"\r\n");
        SendMessageW(g_hLog, EM_REPLACESEL, FALSE, (LPARAM)buf);
        free(buf);
    }
}

static void add_row_ui(const Row *r)
{
    wchar_t *cols[6];
    LVITEMW it;
    int idx, i;
    cols[0] = (wchar_t *)r->type; cols[1] = (wchar_t *)r->fmt; cols[2] = (wchar_t *)r->baud;
    cols[3] = (wchar_t *)r->slave; cols[4] = (wchar_t *)r->hex; cols[5] = (wchar_t *)r->note;
    idx = (int)SendMessageW(g_hList, LVM_GETITEMCOUNT, 0, 0);
    ZeroMemory(&it, sizeof(it));
    it.mask = LVIF_TEXT;
    it.iItem = idx;
    it.iSubItem = 0;
    it.pszText = cols[0];
    idx = (int)SendMessageW(g_hList, LVM_INSERTITEMW, 0, (LPARAM)&it);
    for (i = 1; i < 6; i++) {
        it.iItem = idx;
        it.iSubItem = i;
        it.pszText = cols[i];
        SendMessageW(g_hList, LVM_SETITEMTEXTW, (WPARAM)idx, (LPARAM)&it);
    }
    SendMessageW(g_hList, LVM_ENSUREVISIBLE, (WPARAM)idx, FALSE);
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (HIWORD(wp) == BN_CLICKED) {
                switch (id) {
                    case IDC_REFRESH:
                        if (!g_running) {
                            wchar_t t[64];
                            enum_ports();
                            fill_port_combo();
                            if (g_portCount == 0) SetWindowTextW(g_hStatus, L"未发现串口设备。");
                            else { wsprintfW(t, L"发现 %d 个串口。", g_portCount); SetWindowTextW(g_hStatus, t); }
                        }
                        break;
                    case IDC_BTN_BAUD: start_job(0); break;
                    case IDC_BTN_ADDR: start_job(1); break;
                    case IDC_BTN_FULL: start_job(2); break;
                    case IDC_BTN_LIST: start_job(3); break;
                    case IDC_BTN_STOP:
                        InterlockedExchange(&g_cancel, 1);
                        SetWindowTextW(g_hStatus, L"正在停止...");
                        break;
                    case IDC_OPEN: toggle_manual(); break;
                    case IDC_SEND: do_send(); break;
                    default: break;
                }
            }
            return 0;
        }
        case WM_APP_LOG: {
            wchar_t *p = (wchar_t *)wp;
            if (p) { append_log_ui(p); free(p); }
            return 0;
        }
        case WM_APP_STATUS: {
            wchar_t *p = (wchar_t *)wp;
            if (p) { SetWindowTextW(g_hStatus, p); free(p); }
            return 0;
        }
        case WM_APP_PROGRESS: {
            int pct = (int)wp;
            if (pct < 0) pct = 0;
            if (pct > 100) pct = 100;
            SendMessageW(g_hProgress, PBM_SETPOS, (WPARAM)pct, 0);
            return 0;
        }
        case WM_APP_ADDROW: {
            Row *r = (Row *)wp;
            if (r) { add_row_ui(r); free(r); }
            return 0;
        }
        case WM_APP_SCANDONE: {
            InterlockedExchange(&g_running, 0);
            refresh_enabled();
            return 0;
        }
        case WM_SIZE: {
            int cw = LOWORD(lp), ch = HIWORD(lp);
            if (cw > 100 && ch > 100) {
                int logH = ch - 418 - 46;
                if (logH < 80) logH = 80;
                MoveWindow(g_hProgress, 12, 122, cw - 24, 18, TRUE);
                MoveWindow(g_hList, 12, 148, cw - 24, 226, TRUE);
                MoveWindow(g_hLog, 12, 418, cw - 24, logH, TRUE);
                MoveWindow(g_hStatus, 12, ch - 30, cw - 24, 22, TRUE);
            }
            return 0;
        }
        case WM_GETMINMAXINFO: {
            MINMAXINFO *mmi = (MINMAXINFO *)lp;
            mmi->ptMinTrackSize.x = 920;
            mmi->ptMinTrackSize.y = 700;
            return 0;
        }
        case WM_CLOSE:
            InterlockedExchange(&g_cancel, 1);
            InterlockedExchange(&g_manualStop, 1);
            if (g_manualPort != INVALID_HANDLE_VALUE) {
                CloseHandle(g_manualPort);
                g_manualPort = INVALID_HANDLE_VALUE;
            }
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------- 创建控件 ----------------
static HWND mk(const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int w, int h, int id)
{
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h,
                             g_hMain, (HMENU)(INT_PTR)id, g_hInst, NULL);
    if (c) SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
    return c;
}

static HWND mkbtn(const wchar_t *text, int x, int y, int w, int h, int id)
{
    return mk(L"BUTTON", text, BS_PUSHBUTTON | WS_TABSTOP, x, y, w, h, id);
}

static HWND mkedit(const wchar_t *text, DWORD extra, int x, int y, int w, int h, int id)
{
    return mk(L"EDIT", text, WS_BORDER | WS_TABSTOP | extra, x, y, w, h, id);
}

static HWND mkcombo(int x, int y, int w, int dropH, DWORD style, int id)
{
    HWND c = mk(L"COMBOBOX", L"", WS_VSCROLL | WS_TABSTOP | style, x, y, w, dropH, id);
    return c;
}

static void create_ui(void)
{
    int i;
    HDC hdc = GetDC(NULL);
    int dpi = GetDeviceCaps(hdc, LOGPIXELSY);
    ReleaseDC(NULL, hdc);
    g_font = CreateFontW(-MulDiv(9, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                         OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei");
    g_monoFont = CreateFontW(-MulDiv(9, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
    if (!g_font) g_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    if (!g_monoFont) g_monoFont = g_font;

    /* 第一行 */
    mk(L"STATIC", L"串口:", 0, 12, 16, 40, 20, -1);
    g_hPort = mkcombo(52, 12, 200, 300, CBS_DROPDOWNLIST, IDC_PORT);
    g_hRefresh = mkbtn(L"刷新", 258, 11, 55, 26, IDC_REFRESH);
    mk(L"STATIC", L"波特率:", 0, 326, 16, 52, 20, -1);
    g_hBaud = mkcombo(376, 12, 80, 260, CBS_DROPDOWN, IDC_BAUD);
    mk(L"STATIC", L"功能码:", 0, 470, 16, 56, 20, -1);
    g_hFunc = mkcombo(528, 12, 170, 200, CBS_DROPDOWNLIST, IDC_FUNC);
    mk(L"STATIC", L"帧格式:", 0, 706, 16, 52, 20, -1);
    g_hFmt = mkcombo(760, 12, 70, 300, CBS_DROPDOWN, IDC_FMT);

    /* 第二行 */
    mk(L"STATIC", L"从站地址（扫描波特率用）:", 0, 12, 50, 165, 20, -1);
    g_hSlave = mkedit(L"1", ES_NUMBER | ES_AUTOHSCROLL, 182, 46, 46, 24, IDC_SLAVE);
    mk(L"STATIC", L"地址范围:", 0, 246, 50, 60, 20, -1);
    g_hAddrFrom = mkedit(L"0", ES_NUMBER | ES_AUTOHSCROLL, 322, 46, 46, 24, IDC_ADDRFROM);
    mk(L"STATIC", L"~", 0, 378, 50, 10, 20, -1);
    g_hAddrTo = mkedit(L"255", ES_NUMBER | ES_AUTOHSCROLL, 396, 46, 46, 24, IDC_ADDRTO);
    mk(L"STATIC", L"波特率范围:", 0, 462, 50, 72, 20, -1);
    g_hBaudFrom = mkcombo(540, 46, 76, 200, CBS_DROPDOWN, IDC_BAUDFROM);
    mk(L"STATIC", L"~", 0, 622, 50, 10, 20, -1);
    g_hBaudTo = mkcombo(638, 46, 76, 200, CBS_DROPDOWN, IDC_BAUDTO);
    mk(L"STATIC", L"（全面扫描用）", 0, 722, 50, 120, 20, -1);

    /* 第三行按钮 */
    g_hBtnBaud = mkbtn(L"扫描波特率", 12, 84, 100, 30, IDC_BTN_BAUD);
    g_hBtnAddr = mkbtn(L"扫描从站地址", 118, 84, 114, 30, IDC_BTN_ADDR);
    g_hBtnFull = mkbtn(L"全面扫描", 238, 84, 88, 30, IDC_BTN_FULL);
    g_hBtnListen = mkbtn(L"开始监听", 332, 84, 88, 30, IDC_BTN_LIST);
    g_hBtnStop = mkbtn(L"停止", 426, 84, 70, 30, IDC_BTN_STOP);
    EnableWindow(g_hBtnStop, FALSE);

    /* 进度条 */
    g_hProgress = mk(PROGRESS_CLASSW, L"", 0, 12, 122, 876, 18, IDC_PROGRESS);
    SendMessageW(g_hProgress, PBM_SETRANGE32, 0, 100);

    /* 结果表 */
    g_hList = mk(WC_LISTVIEWW, L"", WS_BORDER | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 12, 148, 876, 226, IDC_LIST);
    SendMessageW(g_hList, LVM_SETEXTENDEDLISTVIEWSTYLE, 0, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);
    {
        static const struct { const wchar_t *t; int w; } cols[] = {
            { L"类型", 80 }, { L"帧格式", 58 }, { L"波特率", 60 }, { L"从站", 46 }, { L"响应（HEX）", 270 }, { L"解析", 330 }
        };
        for (i = 0; i < 6; i++) {
            LVCOLUMNW col;
            ZeroMemory(&col, sizeof(col));
            col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
            col.cx = cols[i].w;
            col.pszText = (LPWSTR)cols[i].t;
            col.iSubItem = i;
            SendMessageW(g_hList, LVM_INSERTCOLUMNW, i, (LPARAM)&col);
        }
    }

    /* 手动收发行 */
    g_hOpen = mkbtn(L"打开串口", 12, 382, 96, 28, IDC_OPEN);
    mk(L"STATIC", L"发送数据(HEX):", 0, 118, 388, 92, 20, -1);
    g_hSendEdit = mkedit(L"", ES_AUTOHSCROLL, 214, 384, 280, 24, IDC_SENDEDIT);
    SendMessageW(g_hSendEdit, WM_SETFONT, (WPARAM)g_monoFont, TRUE);
    g_hCrc = mk(L"BUTTON", L"发送时追加 CRC16 校验", BS_AUTOCHECKBOX | WS_TABSTOP, 504, 386, 190, 22, IDC_CRC);
    SendMessageW(g_hCrc, BM_SETCHECK, BST_CHECKED, 0);
    g_hBtnSend = mkbtn(L"发送", 716, 382, 80, 28, IDC_SEND);

    /* 日志 */
    g_hLog = mk(L"EDIT", L"", WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_BORDER, 12, 418, 876, 236, IDC_LOG);
    SendMessageW(g_hLog, WM_SETFONT, (WPARAM)g_monoFont, TRUE);
    SendMessageW(g_hLog, EM_SETLIMITTEXT, 0, 0);

    /* 状态栏 */
    g_hStatus = mk(L"STATIC", L"就绪", SS_SUNKEN, 12, 668, 876, 22, IDC_STATUS);

    /* 填充数据 */
    for (i = 0; i < LADDER_N; i++) {
        wchar_t t[16];
        wsprintfW(t, L"%d", g_ladder[i]);
        SendMessageW(g_hBaud, CB_ADDSTRING, 0, (LPARAM)t);
        SendMessageW(g_hBaudFrom, CB_ADDSTRING, 0, (LPARAM)t);
        SendMessageW(g_hBaudTo, CB_ADDSTRING, 0, (LPARAM)t);
    }
    SetWindowTextW(g_hBaud, L"9600");
    SetWindowTextW(g_hBaudFrom, L"1200");
    SetWindowTextW(g_hBaudTo, L"115200");
    SendMessageW(g_hFunc, CB_ADDSTRING, 0, (LPARAM)L"03 读保持寄存器");
    SendMessageW(g_hFunc, CB_ADDSTRING, 0, (LPARAM)L"04 读输入寄存器");
    SendMessageW(g_hFunc, CB_ADDSTRING, 0, (LPARAM)L"01 读线圈");
    SendMessageW(g_hFunc, CB_ADDSTRING, 0, (LPARAM)L"02 读离散输入");
    SendMessageW(g_hFunc, CB_SETCURSEL, 0, 0);
    for (i = 0; i < FORMAT_N; i++) SendMessageW(g_hFmt, CB_ADDSTRING, 0, (LPARAM)g_allFormats[i]);
    SetWindowTextW(g_hFmt, L"8N1");

    enum_ports();
    fill_port_combo();
    if (g_portCount == 0) SetWindowTextW(g_hStatus, L"未发现串口设备。");
    else { wchar_t t[64]; wsprintfW(t, L"发现 %d 个串口。", g_portCount); SetWindowTextW(g_hStatus, t); }
    refresh_enabled();
}

// ---------------- 入口 ----------------
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR lpCmdLine, int nShow)
{
    WNDCLASSW wc;
    HWND hwnd;
    MSG msg;
    RECT rc;
    INITCOMMONCONTROLSEX icc;
    wchar_t exePath[MAX_PATH];
    (void)hPrev;

    g_hInst = hInst;
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icc);

    GetModuleFileNameW(NULL, exePath, MAX_PATH);
    {
        wchar_t *p = wcsrchr(exePath, L'\\');
        if (p) *p = 0;
        wsprintfW(g_logPath, L"%s\\scan_log.txt", exePath);
    }

    ZeroMemory(&wc, sizeof(wc));
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(101));
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"LuQiSerialScanWnd";
    RegisterClassW(&wc);

    rc.left = 0; rc.top = 0; rc.right = 900; rc.bottom = 700;
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    hwnd = CreateWindowExW(0, L"LuQiSerialScanWnd", L"陆祺智控 - 串口通信扫描程序 v1.0",
                           WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                           CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top,
                           NULL, NULL, hInst, NULL);
    if (!hwnd) return 1;
    g_hMain = hwnd;
    create_ui();
    ShowWindow(hwnd, nShow);
    UpdateWindow(hwnd);
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    (void)lpCmdLine;
    return 0;
}
