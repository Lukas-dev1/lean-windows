// Spela: a small, quick media player for Windows. Window, control bar, keys, menus, playlist.
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <propkey.h>
#include <propvarutil.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <wincodec.h>
#include <mfmediaengine.h>
#include <objidl.h>
#include <gdiplus.h>
#include <mferror.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>
#include "logic.h"
#include "player.h"
#include "smtc.h"
#include "resource.h"

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "propsys.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

using Microsoft::WRL::ComPtr;

#define WM_APP_QUERY (WM_APP + 50)   // test/automation: returns a number about the player state

namespace {

const wchar_t* kRegKey = L"Software\\Spela";
const COLORREF kAccent = RGB(0xE1, 0x1D, 0x48);
const COLORREF kBarBg = RGB(0x1C, 0x1C, 0x1C);
const COLORREF kText = RGB(0xF2, 0xF2, 0xF2);
const COLORREF kDim = RGB(0x9A, 0x9A, 0x9A);
const double kRates[] = { 0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 1.75, 2.0 };

enum Timer { T_POS = 1, T_CLICK, T_HIDEBAR, T_FRAMECHECK };
enum BtnId { B_NONE = 0, B_OPEN, B_PREV, B_PLAY, B_NEXT, B_SPEED, B_SUBS, B_MUTE, B_FULL, B_SEEK, B_VOL };

struct Btn { int id; RECT rc; };

HINSTANCE g_inst;
HWND g_main, g_video, g_bar, g_tip, g_seekTip;
Player g_player;
bool g_playerOk = false;

std::vector<std::wstring> g_list;   // playlist (full paths)
int g_index = -1;
std::wstring g_path;
std::wstring g_title, g_artist, g_album;   // display info for the current file
bool g_isAudioFile = false;
std::vector<Cue> g_cues;
std::wstring g_subPath;
double g_pendingResume = 0;
bool g_metaSeen = false;
bool g_codecWarned = false;

double g_volume = 0.8;   // slider position 0..1
bool g_muted = false;
bool g_subsOn = true;
bool g_onTop = false;
double g_rate = 1.0;
bool g_full = false;
WINDOWPLACEMENT g_wpBeforeFull = { sizeof(WINDOWPLACEMENT) };
bool g_barShown = true;
bool g_fitDone = false;
bool g_testMode = false;
RECT g_testRect;

ResumeStore g_resume;
LARGE_INTEGER g_t0;
double g_phase[8];   // automation timings (ms since start): 0 player ready, 1 open start, 2 open returned, 3 metadata
void mark(int i) {
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    g_phase[i] = (t.QuadPart - g_t0.QuadPart) * 1000.0 / f.QuadPart;
}
bool g_resumeLoaded = false;

// control bar
UINT g_dpi = 96;
HFONT g_fontUi, g_fontTitle, g_fontIcon, g_fontIconBig, g_fontSpeed;
std::vector<Btn> g_btns;
RECT g_seekRc, g_seekHit, g_volRc, g_volHit, g_titleRc, g_curRc, g_durRc;
int g_hover = B_NONE, g_pressed = B_NONE;
bool g_seekDrag = false, g_volDrag = false;
double g_dragPos = -1;
bool g_tracking = false;

int S(double v) { return (int)std::lround(v * g_dpi / 96.0); }
int barHeight() { return S(80); }

std::wstring fileName(const std::wstring& p) { return PathFindFileNameW(p.c_str()); }

// ---------- settings ----------

DWORD regGet(const wchar_t* name, DWORD def) {
    DWORD v, sz = sizeof v;
    return RegGetValueW(HKEY_CURRENT_USER, kRegKey, name, RRF_RT_REG_DWORD, nullptr, &v, &sz) == ERROR_SUCCESS ? v : def;
}
void regSet(const wchar_t* name, DWORD v) {
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE*)&v, sizeof v);
        RegCloseKey(k);
    }
}
void saveSettings() {
    regSet(L"Volume", (DWORD)std::lround(g_volume * 100));
    regSet(L"Muted", g_muted);
    regSet(L"Subtitles", g_subsOn);
    regSet(L"OnTop", g_onTop);
    if (g_testMode) return;
    WINDOWPLACEMENT wp = g_full ? g_wpBeforeFull : WINDOWPLACEMENT{ sizeof wp };
    if (!g_full) GetWindowPlacement(g_main, &wp);
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(k, L"Placement", 0, REG_BINARY, (const BYTE*)&wp, sizeof wp);
        RegCloseKey(k);
    }
}

std::wstring resumePath() {
    wchar_t* base = nullptr;
    std::wstring p;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &base))) p = std::wstring(base) + L"\\Spela";
    CoTaskMemFree(base);
    return p;
}
void loadResume() {
    if (g_resumeLoaded) return;
    g_resumeLoaded = true;
    HANDLE f = CreateFileW((resumePath() + L"\\resume.txt").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER sz;
    if (GetFileSizeEx(f, &sz) && sz.QuadPart < (1 << 20)) {
        std::string b((size_t)sz.QuadPart, '\0');
        DWORD got = 0;
        if (ReadFile(f, b.data(), (DWORD)b.size(), &got, nullptr)) g_resume.parse(decodeText(b.substr(0, got)));
    }
    CloseHandle(f);
}
void saveResume() {
    if (!g_resumeLoaded) return;
    std::wstring dir = resumePath();
    if (dir.empty()) return;
    CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring w = g_resume.serialize();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string b(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), b.data(), n, nullptr, nullptr);
    std::wstring tmp = dir + L"\\resume.tmp", dst = dir + L"\\resume.txt";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD put = 0;
    BOOL ok = WriteFile(f, b.data(), (DWORD)b.size(), &put, nullptr) && put == b.size();
    CloseHandle(f);
    if (ok) MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING);
    else DeleteFileW(tmp.c_str());
}
// Remembers where the current file stopped.
void rememberPosition() {
    if (g_path.empty() || !g_metaSeen) return;
    loadResume();
    g_resume.set(g_path, g_player.ended() ? 0 : g_player.position(), g_player.duration());
    saveResume();
}

// ---------- fonts / dark mode ----------

void makeFonts() {
    for (HFONT f : { g_fontUi, g_fontTitle, g_fontIcon, g_fontIconBig, g_fontSpeed })
        if (f) DeleteObject(f);
    auto mk = [](int px, int weight, const wchar_t* face) {
        return CreateFontW(-S(px), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face);
    };
    g_fontUi = mk(12, FW_NORMAL, L"Segoe UI");
    g_fontTitle = mk(13, FW_SEMIBOLD, L"Segoe UI");
    g_fontSpeed = mk(12, FW_SEMIBOLD, L"Segoe UI");
    g_fontIcon = mk(16, FW_NORMAL, iconFontName());
    g_fontIconBig = mk(18, FW_NORMAL, iconFontName());
}

void allowDarkMenus() {
    // uxtheme's SetPreferredAppMode (ordinal 135) and FlushMenuThemes (136): dark context menus.
    HMODULE ux = GetModuleHandleW(L"uxtheme.dll");
    if (!ux) return;
    using SetMode = int(WINAPI*)(int);
    using Flush = void(WINAPI*)();
    auto set = (SetMode)GetProcAddress(ux, MAKEINTRESOURCEA(135));
    auto flush = (Flush)GetProcAddress(ux, MAKEINTRESOURCEA(136));
    if (set) set(2 /* ForceDark */);
    if (flush) flush();
}

// ---------- layout ----------

void layoutBar() {
    RECT rc;
    GetClientRect(g_bar, &rc);
    int w = rc.right;
    int seekY = S(16);
    int timeW = S(64);
    g_curRc = { 0, seekY - S(10), timeW, seekY + S(10) };
    g_durRc = { w - timeW, seekY - S(10), w, seekY + S(10) };
    g_seekRc = { timeW, seekY - S(2), std::max<int>(timeW + 10, w - timeW), seekY + S(2) };
    g_seekHit = { timeW - S(6), 0, g_seekRc.right + S(6), seekY + S(12) };
    int rowTop = S(30), rowH = S(46);
    int cy = rowTop + rowH / 2;
    auto box = [&](int x, int size) { return RECT{ x, cy - size / 2, x + size, cy + size / 2 }; };
    g_btns.clear();
    int bs = S(40);
    g_btns.push_back({ B_OPEN, box(S(8), bs) });
    int centre = w / 2;
    g_btns.push_back({ B_PLAY, box(centre - S(22), S(44)) });
    g_btns.push_back({ B_PREV, box(centre - S(22) - S(6) - bs, bs) });
    g_btns.push_back({ B_NEXT, box(centre + S(22) + S(6), bs) });
    int x = w - S(8) - bs;
    g_btns.push_back({ B_FULL, box(x, bs) });
    int volW = S(88);
    x -= S(6) + volW;
    g_volRc = { x + S(4), cy - S(2), x + volW - S(4), cy + S(2) };
    g_volHit = { x, cy - S(14), x + volW, cy + S(14) };
    x -= bs;
    g_btns.push_back({ B_MUTE, box(x, bs) });
    x -= S(2) + bs;
    g_btns.push_back({ B_SUBS, box(x, bs) });
    x -= S(2) + S(52);
    g_btns.push_back({ B_SPEED, box(x, S(52)) });
    g_btns.back().rc.top = cy - bs / 2;
    g_btns.back().rc.bottom = cy + bs / 2;
    g_titleRc = { S(8) + bs + S(10), rowTop, centre - S(22) - S(6) - bs - S(12), rowTop + rowH };
    // narrow window: the right-hand group would overlap the centre group, so drop the title first
    if (g_titleRc.right < g_titleRc.left) g_titleRc.right = g_titleRc.left;

    const wchar_t* tips[] = { L"", L"Open file (Ctrl+O)", L"Previous (PgUp)", L"Play / pause (Space)", L"Next (PgDn)",
                              L"Playback speed ([ and ])", L"Subtitles (C)", L"Mute (M)", L"Full screen (F)" };
    for (auto& b : g_btns) {
        TOOLINFOW ti = { sizeof ti };
        ti.uFlags = TTF_SUBCLASS;
        ti.hwnd = g_bar;
        ti.uId = b.id;
        ti.rect = b.rc;
        ti.lpszText = (LPWSTR)tips[b.id];
        if (!SendMessageW(g_tip, TTM_NEWTOOLRECTW, 0, (LPARAM)&ti)) SendMessageW(g_tip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
    }
}

void layout() {
    RECT rc;
    GetClientRect(g_main, &rc);
    int bh = barHeight();
    if (g_full) {
        SetWindowPos(g_video, nullptr, 0, 0, rc.right, rc.bottom, SWP_NOZORDER | SWP_NOACTIVATE);
        SetWindowPos(g_bar, HWND_TOP, 0, rc.bottom - bh, rc.right, bh, SWP_NOACTIVATE | (g_barShown ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    } else {
        SetWindowPos(g_video, nullptr, 0, 0, rc.right, std::max<int>(0, rc.bottom - bh), SWP_NOZORDER | SWP_NOACTIVATE);
        SetWindowPos(g_bar, HWND_TOP, 0, std::max<int>(0, rc.bottom - bh), rc.right, bh, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    layoutBar();
    InvalidateRect(g_bar, nullptr, FALSE);
}

// ---------- state helpers ----------

bool hasPrev() { return g_index > 0; }
bool hasNext() { return g_index >= 0 && g_index + 1 < (int)g_list.size(); }

void updateTitle() {
    std::wstring t = g_path.empty() ? L"Spela" : (g_title.empty() ? fileName(g_path) : g_title) + L" - Spela";
    SetWindowTextW(g_main, t.c_str());
}

void updateSmtc() {
    if (!smtc::ready()) return;
    smtc::setNav(hasPrev() || g_metaSeen, hasNext());
    if (g_path.empty() || g_player.errorCode()) {
        smtc::setStatus(smtc::Status::Closed);
        return;
    }
    smtc::setStatus(!g_metaSeen ? smtc::Status::Changing
                    : g_player.ended() ? smtc::Status::Stopped
                    : g_player.paused() ? smtc::Status::Paused : smtc::Status::Playing);
}

void startPosTimer() {
    if (!g_player.paused()) SetTimer(g_main, T_POS, 250, nullptr);
    else KillTimer(g_main, T_POS);
}

void showEmpty() {
    g_player.setMode(ViewMode::Message);
    g_player.setMessage(L"\xE714", L"Drop a video or music file here", L"or press Ctrl+O to open one");
}

// Album art from the shell (embedded cover or folder.jpg), converted for Direct2D.
ComPtr<IWICBitmap> coverFor(const std::wstring& path) {
    ComPtr<IWICBitmap> out;
    ComPtr<IShellItemImageFactory> f;
    if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&f)))) return out;
    HBITMAP hb = nullptr;
    if (FAILED(f->GetImage({ 600, 600 }, SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK, &hb)) || !hb) return out;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> raw;
    ComPtr<IWICFormatConverter> conv;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
        SUCCEEDED(wic->CreateBitmapFromHBITMAP(hb, nullptr, WICBitmapIgnoreAlpha, &raw)) &&
        SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(raw.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                   WICBitmapPaletteTypeCustom)))
        wic->CreateBitmapFromSource(conv.Get(), WICBitmapCacheOnLoad, &out);
    DeleteObject(hb);
    return out;
}

void readTags(const std::wstring& path) {
    g_title.clear();
    g_artist.clear();
    g_album.clear();
    ComPtr<IShellItem2> item;
    if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item)))) return;
    auto get = [&](REFPROPERTYKEY key) {
        std::wstring s;
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(item->GetProperty(key, &pv))) {
            PWSTR str = nullptr;
            if (pv.vt != VT_EMPTY && SUCCEEDED(PropVariantToStringAlloc(pv, &str)) && str) {
                s = str;
                CoTaskMemFree(str);
            }
        }
        PropVariantClear(&pv);
        return s;
    };
    g_title = get(PKEY_Title);
    g_artist = get(PKEY_Music_Artist);
    if (g_artist.empty()) g_artist = get(PKEY_Music_AlbumArtist);
    g_album = get(PKEY_Music_AlbumTitle);
}

void loadSubtitles(const std::wstring& path, bool announce) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER sz;
    std::string b;
    if (GetFileSizeEx(f, &sz) && sz.QuadPart < (32 << 20)) {
        b.resize((size_t)sz.QuadPart);
        DWORD got = 0;
        if (!ReadFile(f, b.data(), (DWORD)b.size(), &got, nullptr)) got = 0;
        b.resize(got);
    }
    CloseHandle(f);
    g_cues = parseSrt(decodeText(b));
    g_subPath = g_cues.empty() ? L"" : path;
    g_player.setSubtitles(g_cues);
    if (announce)
        g_player.showToast(g_cues.empty() ? L"No subtitles found in " + fileName(path) : L"Subtitles: " + fileName(path));
    InvalidateRect(g_bar, nullptr, FALSE);
}

// "film.srt", else "film.<lang>.srt" next to the video.
void autoSubtitles(const std::wstring& media) {
    std::wstring dir = media.substr(0, media.find_last_of(L'\\') + 1);
    std::wstring base = fileName(media);
    base = base.substr(0, base.find_last_of(L'.'));
    std::wstring exact = dir + base + L".srt";
    if (GetFileAttributesW(exact.c_str()) != INVALID_FILE_ATTRIBUTES) {
        loadSubtitles(exact, false);
        return;
    }
    std::vector<std::wstring> found;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((dir + base + L".*.srt").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (h != INVALID_HANDLE_VALUE) {
        do found.push_back(fd.cFileName);
        while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (found.empty()) return;
    sortLikeExplorer(found);
    loadSubtitles(dir + found[0], false);
}

std::vector<std::wstring> mediaInFolder(const std::wstring& dir) {
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((dir + L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h != INVALID_HANDLE_VALUE) {
        do
            if (!(fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN)) && isMediaFile(fd.cFileName))
                names.push_back(fd.cFileName);
        while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    sortLikeExplorer(names);
    for (auto& n : names) n = dir + n;
    return names;
}

void playIndex(int i);

void openList(std::vector<std::wstring> list, int index) {
    rememberPosition();
    g_list = std::move(list);
    playIndex(index);
}

// Opens one file and makes its folder the playlist.
void openFile(const std::wstring& path) {
    if (isSubtitleFile(path)) {
        if (!g_path.empty()) loadSubtitles(path, true);
        return;
    }
    wchar_t full[MAX_PATH * 4];
    std::wstring p = GetFullPathNameW(path.c_str(), ARRAYSIZE(full), full, nullptr) ? full : path;
    std::wstring dir = p.substr(0, p.find_last_of(L'\\') + 1);
    std::vector<std::wstring> list = mediaInFolder(dir);
    int idx = -1;
    for (int i = 0; i < (int)list.size(); i++)
        if (CompareStringOrdinal(list[i].c_str(), -1, p.c_str(), -1, TRUE) == CSTR_EQUAL) idx = i;
    if (idx < 0) {   // unknown extension or hidden file: play it on its own
        list = { p };
        idx = 0;
    }
    openList(std::move(list), idx);
}

void playIndex(int i) {
    if (i < 0 || i >= (int)g_list.size()) return;
    g_index = i;
    g_path = g_list[i];
    g_metaSeen = false;
    g_codecWarned = false;
    g_cues.clear();
    g_subPath.clear();
    g_isAudioFile = isAudioFile(g_path);
    readTags(g_path);
    loadResume();
    g_pendingResume = g_resume.get(g_path);
    KillTimer(g_main, T_FRAMECHECK);
    mark(1);
    bool opened = g_player.open(g_path);
    mark(2);
    if (!opened) {
        g_player.setMode(ViewMode::Message);
        g_player.setMessage(L"\xE7BA", L"Can't open " + fileName(g_path), L"The file is missing or can't be read.");
    } else {
        g_player.setMode(ViewMode::Message);
        g_player.setMessage(L"", fileName(g_path), L"");
        autoSubtitles(g_path);
    }
    updateTitle();
    updateSmtc();
    InvalidateRect(g_bar, nullptr, FALSE);
}

void closeFile() {
    rememberPosition();
    g_player.unload();
    g_path.clear();
    g_list.clear();
    g_index = -1;
    g_metaSeen = false;
    g_cues.clear();
    g_title.clear();
    KillTimer(g_main, T_POS);
    showEmpty();
    updateTitle();
    updateSmtc();
    InvalidateRect(g_bar, nullptr, FALSE);
}

void fitWindowToVideo() {
    unsigned vw, vh;
    double par;
    if (g_full || IsZoomed(g_main) || !g_player.videoSize(vw, vh, par)) return;
    HMONITOR mon = MonitorFromWindow(g_main, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = { sizeof mi };
    GetMonitorInfoW(mon, &mi);
    RECT wa = mi.rcWork;
    double dispW = vw * par, dispH = vh;
    double maxW = (wa.right - wa.left) * 0.8, maxH = (wa.bottom - wa.top) * 0.8 - barHeight();
    double k = std::min({ 1.0, maxW / dispW, maxH / dispH });
    int cw = std::max<int>(S(480), (int)std::lround(dispW * k));
    int ch = (int)std::lround(dispH * k) + barHeight();
    RECT r = { 0, 0, cw, ch };
    AdjustWindowRectExForDpi(&r, (DWORD)GetWindowLongPtrW(g_main, GWL_STYLE), FALSE, 0, g_dpi);
    RECT cur;
    GetWindowRect(g_main, &cur);
    int w = r.right - r.left, h = r.bottom - r.top;
    // keep the window's centre where it was, but inside the work area
    int x = (cur.left + cur.right) / 2 - w / 2, y = (cur.top + cur.bottom) / 2 - h / 2;
    if (!g_testMode) {
        x = std::clamp<int>(x, wa.left, std::max<int>(wa.left, wa.right - w));
        y = std::clamp<int>(y, wa.top, std::max<int>(wa.top, wa.bottom - h));
    }
    SetWindowPos(g_main, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

std::wstring errorText(unsigned short code, long hr, std::wstring& detail) {
    std::wstring ext = PathFindExtensionW(g_path.c_str());
    for (auto& c : ext) c = (wchar_t)towlower(c);
    wchar_t code_[40];
    swprintf_s(code_, L" (error 0x%08lX)", (unsigned long)hr);
    if (code == MF_MEDIA_ENGINE_ERR_SRC_NOT_SUPPORTED || hr == MF_E_TOPO_CODEC_NOT_FOUND || hr == MF_E_UNSUPPORTED_BYTESTREAM_TYPE ||
        hr == MF_E_INVALIDMEDIATYPE) {
        detail = L"The file is damaged, or Windows on this PC has no decoder for its format.";
        if (ext == L".webm" || ext == L".mkv" || ext == L".mp4" || ext == L".mov" || ext == L".m4v" || ext == L".ts")
            detail += L" HEVC (H.265) video needs \x201CHEVC Video Extensions\x201D, AV1 needs \x201C" L"AV1 Video Extension\x201D and VP9 needs \x201CVP9 Video Extensions\x201D from the Microsoft Store.";
        else if (ext == L".ogg" || ext == L".oga" || ext == L".ogv" || ext == L".opus")
            detail += L" Ogg, Vorbis and Opus need \x201CWeb Media Extensions\x201D from the Microsoft Store.";
        detail += code_;
        return L"Can't play this file";
    }
    if (code == MF_MEDIA_ENGINE_ERR_DECODE) {
        detail = std::wstring(L"The file is damaged, or uses a codec Windows can't decode.") + code_;
        return L"Can't play this file";
    }
    if (code == MF_MEDIA_ENGINE_ERR_ENCRYPTED) {
        detail = L"The file is copy-protected (DRM) and can't be played here.";
        return L"Protected file";
    }
    detail = std::wstring(L"The file couldn't be read. It may have been moved or deleted.") + code_;
    return L"Can't open " + fileName(g_path);
}

// ---------- commands ----------

void setVolume(double v, bool toast = true) {
    g_volume = std::clamp(v, 0.0, 1.0);
    g_player.setVolume(g_volume);
    if (g_muted && v > 0) {
        g_muted = false;
        g_player.setMuted(false);
    }
    if (toast) g_player.showToast(L"Volume " + std::to_wstring((int)std::lround(g_volume * 100)) + L"%");
    InvalidateRect(g_bar, nullptr, FALSE);
}

void setRate(double r) {
    g_rate = r;
    g_player.setRate(r);
    wchar_t buf[32];
    swprintf_s(buf, L"Speed %g\x00D7", r);
    g_player.showToast(buf);
    InvalidateRect(g_bar, nullptr, FALSE);
}

void seekBy(double d) {
    if (!g_metaSeen) return;
    double t = std::clamp(g_player.position() + d, 0.0, std::max(0.0, g_player.duration() - 0.1));
    g_player.seek(t);
    g_player.showToast((d < 0 ? L"\x2212" : L"+") + std::to_wstring((int)std::fabs(d)) + L" s   " + formatTime(t));
    InvalidateRect(g_bar, nullptr, FALSE);
}

void setFullscreen(bool on) {
    if (on == g_full) return;
    g_full = on;
    DWORD style = (DWORD)GetWindowLongPtrW(g_main, GWL_STYLE);
    if (on) {
        GetWindowPlacement(g_main, &g_wpBeforeFull);
        MONITORINFO mi = { sizeof mi };
        GetMonitorInfoW(MonitorFromWindow(g_main, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowLongPtrW(g_main, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
        SetWindowPos(g_main, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        g_barShown = true;
        SetTimer(g_main, T_HIDEBAR, 2500, nullptr);
    } else {
        SetWindowLongPtrW(g_main, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(g_main, &g_wpBeforeFull);
        SetWindowPos(g_main, g_onTop ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        g_barShown = true;
        KillTimer(g_main, T_HIDEBAR);
        while (ShowCursor(TRUE) < 0) {}
    }
    layout();
}

void showBarFor(int ms) {
    if (!g_full) return;
    if (!g_barShown) {
        g_barShown = true;
        while (ShowCursor(TRUE) < 0) {}
        layout();
    }
    SetTimer(g_main, T_HIDEBAR, ms, nullptr);
}

void togglePlay() {
    if (g_path.empty()) return;
    if (g_player.ended()) {
        g_player.seek(0);
        g_player.play();
    } else if (g_player.paused()) g_player.play();
    else g_player.pause();
}

void openDialog(bool subtitles) {
    ComPtr<IFileOpenDialog> d;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return;
    COMDLG_FILTERSPEC media[] = {
        { L"Media files", L"*.mp4;*.m4v;*.mkv;*.webm;*.avi;*.wmv;*.mov;*.mpg;*.mpeg;*.m2ts;*.mts;*.ts;*.3gp;*.3g2;*.asf;*.ogv;*.vob;*.divx;"
                          L"*.mp3;*.m4a;*.aac;*.flac;*.wav;*.wma;*.ogg;*.oga;*.opus;*.alac;*.aif;*.aiff;*.ac3;*.ec3;*.amr;*.mka" },
        { L"All files", L"*.*" } };
    COMDLG_FILTERSPEC subs[] = { { L"SubRip subtitles", L"*.srt" }, { L"All files", L"*.*" } };
    if (subtitles) d->SetFileTypes(2, subs);
    else d->SetFileTypes(2, media);
    FILEOPENDIALOGOPTIONS o;
    d->GetOptions(&o);
    d->SetOptions(o | FOS_FILEMUSTEXIST | FOS_FORCEFILESYSTEM | (subtitles ? 0 : FOS_ALLOWMULTISELECT));
    if (FAILED(d->Show(g_main))) return;
    ComPtr<IShellItemArray> items;
    if (FAILED(d->GetResults(&items))) return;
    DWORD n = 0;
    items->GetCount(&n);
    std::vector<std::wstring> paths;
    for (DWORD i = 0; i < n; i++) {
        ComPtr<IShellItem> it;
        PWSTR p = nullptr;
        if (SUCCEEDED(items->GetItemAt(i, &it)) && SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
            paths.push_back(p);
            CoTaskMemFree(p);
        }
    }
    if (paths.empty()) return;
    if (subtitles) loadSubtitles(paths[0], true);
    else if (paths.size() == 1) openFile(paths[0]);
    else {
        sortLikeExplorer(paths);
        openList(paths, 0);
    }
}

void command(int id);

void contextMenu(POINT screen) {
    HMENU m = CreatePopupMenu();
    HMENU speed = CreatePopupMenu();
    for (int i = 0; i < 8; i++) {
        wchar_t buf[16];
        swprintf_s(buf, kRates[i] == 1.0 ? L"Normal" : L"%g\x00D7", kRates[i]);
        AppendMenuW(speed, MF_STRING | (std::fabs(kRates[i] - g_rate) < 1e-9 ? MF_CHECKED : 0), CMD_SPEED_BASE + i, buf);
    }
    HMENU list = CreatePopupMenu();
    if (!g_list.empty()) {
        int from = std::max(0, g_index - 15), to = std::min((int)g_list.size(), from + 30);
        for (int i = from; i < to; i++)
            AppendMenuW(list, MF_STRING | (i == g_index ? MF_CHECKED : 0), CMD_PLAYLIST_BASE + i, fileName(g_list[i]).c_str());
    }
    bool open = !g_path.empty();
    AppendMenuW(m, MF_STRING, CMD_OPEN, L"&Open file...\tCtrl+O");
    AppendMenuW(m, MF_STRING | (open ? 0 : MF_GRAYED), CMD_OPENSUB, L"Open &subtitles...");
    AppendMenuW(m, MF_STRING | (g_cues.empty() ? MF_GRAYED : 0) | (g_subsOn ? MF_CHECKED : 0), CMD_SUBS, L"Show subtitles\tC");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (open ? 0 : MF_GRAYED), CMD_PLAYPAUSE, g_player.paused() ? L"&Play\tSpace" : L"&Pause\tSpace");
    AppendMenuW(m, MF_STRING | (open ? 0 : MF_GRAYED), CMD_STOP, L"S&top\tCtrl+S");
    AppendMenuW(m, MF_STRING | (hasPrev() || open ? 0 : MF_GRAYED), CMD_PREV, L"P&revious\tPgUp");
    AppendMenuW(m, MF_STRING | (hasNext() ? 0 : MF_GRAYED), CMD_NEXT, L"&Next\tPgDn");
    AppendMenuW(m, MF_POPUP | (open ? 0 : MF_GRAYED), (UINT_PTR)speed, L"Spee&d");
    AppendMenuW(m, MF_POPUP | (g_list.size() > 1 ? 0 : MF_GRAYED), (UINT_PTR)list, L"P&laylist");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g_full ? MF_CHECKED : 0), CMD_FULLSCREEN, L"&Full screen\tF");
    AppendMenuW(m, MF_STRING | (g_player.hasVideo() && !g_full ? 0 : MF_GRAYED), CMD_FIT, L"Fit &window to video");
    AppendMenuW(m, MF_STRING | (g_onTop ? MF_CHECKED : 0), CMD_ONTOP, L"Always on &top");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (open ? 0 : MF_GRAYED), CMD_SHOWFOLDER, L"Show in &folder");
    AppendMenuW(m, MF_STRING | (open ? 0 : MF_GRAYED), CMD_CLOSE, L"&Close file\tCtrl+W");
    int id = TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, g_main, nullptr);
    DestroyMenu(m);   // also destroys the submenus
    if (id) command(id);
}

void command(int id) {
    if (id >= CMD_PLAYLIST_BASE && id < CMD_PLAYLIST_BASE + (int)g_list.size()) {
        rememberPosition();
        playIndex(id - CMD_PLAYLIST_BASE);
        return;
    }
    if (id >= CMD_SPEED_BASE && id < CMD_SPEED_BASE + 8) {
        setRate(kRates[id - CMD_SPEED_BASE]);
        return;
    }
    switch (id) {
    case CMD_OPEN: openDialog(false); break;
    case CMD_OPENSUB: if (!g_path.empty()) openDialog(true); break;
    case CMD_PLAYPAUSE: togglePlay(); break;
    case CMD_STOP:
        if (!g_path.empty()) {
            g_player.pause();
            g_player.seek(0);
            smtc::setStatus(smtc::Status::Stopped);
        }
        break;
    case CMD_PREV:
        if (g_metaSeen && g_player.position() > 3) g_player.seek(0);   // first press restarts, like a CD player
        else if (hasPrev()) {
            rememberPosition();
            playIndex(g_index - 1);
        } else if (g_metaSeen) g_player.seek(0);
        break;
    case CMD_NEXT:
        if (hasNext()) {
            rememberPosition();
            playIndex(g_index + 1);
        }
        break;
    case CMD_BACK5: seekBy(-5); break;
    case CMD_FWD5: seekBy(5); break;
    case CMD_BACK10: seekBy(-10); break;
    case CMD_FWD10: seekBy(10); break;
    case CMD_VOLUP: setVolume(g_volume + 0.05); break;
    case CMD_VOLDOWN: setVolume(g_volume - 0.05); break;
    case CMD_MUTE:
        g_muted = !g_muted;
        g_player.setMuted(g_muted);
        g_player.showToast(g_muted ? L"Muted" : L"Volume " + std::to_wstring((int)std::lround(g_volume * 100)) + L"%");
        InvalidateRect(g_bar, nullptr, FALSE);
        break;
    case CMD_FASTER: setRate(stepRate(g_rate, 1)); break;
    case CMD_SLOWER: setRate(stepRate(g_rate, -1)); break;
    case CMD_NORMALSPEED: setRate(1.0); break;
    case CMD_FULLSCREEN: setFullscreen(!g_full); break;
    case CMD_SUBS:
        if (g_cues.empty()) {
            g_player.showToast(L"No subtitles loaded");
            break;
        }
        g_subsOn = !g_subsOn;
        g_player.setSubtitlesVisible(g_subsOn);
        g_player.showToast(g_subsOn ? L"Subtitles on" : L"Subtitles off");
        InvalidateRect(g_bar, nullptr, FALSE);
        break;
    case CMD_ONTOP:
        g_onTop = !g_onTop;
        if (!g_full) SetWindowPos(g_main, g_onTop ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        break;
    case CMD_FIT: fitWindowToVideo(); break;
    case CMD_FRAMEFWD: if (g_player.hasVideo()) g_player.frameStep(true); break;
    case CMD_FRAMEBACK: if (g_player.hasVideo()) g_player.frameStep(false); break;
    case CMD_START: if (g_metaSeen) g_player.seek(0); break;
    case CMD_CLOSE: if (!g_path.empty()) closeFile(); break;
    case CMD_SHOWFOLDER:
        if (!g_path.empty()) {
            PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(g_path.c_str());
            if (pidl) {
                SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
                ILFree(pidl);
            }
        }
        break;
    }
}

// ---------- media events ----------

void onMedia(DWORD ev, long hr) {
    switch (ev) {
    case MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA: {
        mark(3);
        g_metaSeen = true;
        if (g_player.hasVideo()) {
            g_player.setMode(ViewMode::Video);
            if (!g_fitDone) {
                g_fitDone = true;
                fitWindowToVideo();
            }
            SetTimer(g_main, T_FRAMECHECK, 2500, nullptr);
        } else if (!g_isAudioFile && fileHasVideoStream(g_path)) {
            // The engine dropped a video stream it can't decode and plays only the sound.
            std::wstring detail;
            errorText(MF_MEDIA_ENGINE_ERR_SRC_NOT_SUPPORTED, MF_E_TOPO_CODEC_NOT_FOUND, detail);
            detail = L"Windows on this PC has no decoder for this video's picture, so only the sound plays." + detail.substr(detail.find(L'.') + 1);
            g_player.setMode(ViewMode::Message);
            g_player.setMessage(L"\xE7BA", L"Can't show the picture", detail);
        } else {
            std::wstring title = g_title.empty() ? fileName(g_path) : g_title;
            std::wstring detail = g_artist;
            if (!g_album.empty()) detail += (detail.empty() ? L"" : L" \x2014 ") + g_album;
            g_player.setAudioInfo(title, detail, coverFor(g_path).Get());
            g_player.setMode(ViewMode::Audio);
        }
        g_player.setRate(g_rate);
        if (g_pendingResume > 0 && g_pendingResume < g_player.duration() - 1) {
            g_player.seek(g_pendingResume);
            g_player.showToast(L"Resumed at " + formatTime(g_pendingResume) + L"   (Home starts over)");
        }
        g_pendingResume = 0;
        g_player.play();
        bool music = !g_player.hasVideo();
        smtc::setInfo(music, g_title.empty() ? fileName(g_path) : g_title, g_artist, g_album);
        updateSmtc();
        InvalidateRect(g_bar, nullptr, FALSE);
        break;
    }
    case MF_MEDIA_ENGINE_EVENT_PLAY:
    case MF_MEDIA_ENGINE_EVENT_PLAYING:
    case MF_MEDIA_ENGINE_EVENT_PAUSE:
    case MF_MEDIA_ENGINE_EVENT_SEEKED:
    case MF_MEDIA_ENGINE_EVENT_DURATIONCHANGE:
    case MF_MEDIA_ENGINE_EVENT_TIMEUPDATE:
        startPosTimer();
        updateSmtc();
        InvalidateRect(g_bar, nullptr, FALSE);
        break;
    case MF_MEDIA_ENGINE_EVENT_ENDED:
        KillTimer(g_main, T_POS);
        loadResume();
        g_resume.set(g_path, 0, 0);   // finished: start from the beginning next time
        saveResume();
        if (hasNext()) playIndex(g_index + 1);
        else {
            updateSmtc();
            InvalidateRect(g_bar, nullptr, FALSE);
        }
        break;
    case MF_MEDIA_ENGINE_EVENT_ERROR: {
        KillTimer(g_main, T_POS);
        KillTimer(g_main, T_FRAMECHECK);
        std::wstring detail;
        std::wstring title = errorText(g_player.errorCode(), hr ? hr : g_player.errorHr(), detail);
        g_player.setMode(ViewMode::Message);
        g_player.setMessage(L"\xE7BA", title, detail);
        updateSmtc();
        InvalidateRect(g_bar, nullptr, FALSE);
        break;
    }
    }
}

// ---------- control bar ----------

void drawGlyph(HDC dc, const RECT& r, const wchar_t* g, COLORREF c, HFONT f) {
    SelectObject(dc, f);
    SetTextColor(dc, c);
    RECT rr = r;
    DrawTextW(dc, g, -1, &rr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
}

// Anti-aliased shapes for the bar (GDI+); text stays GDI/ClearType.
Gdiplus::Color gc(COLORREF c) { return Gdiplus::Color(255, GetRValue(c), GetGValue(c), GetBValue(c)); }

void fillRound(Gdiplus::Graphics& g, const RECT& r, int rad, COLORREF c) {
    Gdiplus::SolidBrush b(gc(c));
    float x = (float)r.left, y = (float)r.top, w = (float)(r.right - r.left), h = (float)(r.bottom - r.top);
    float d = std::min({ (float)rad, w, h });
    if (d <= 1) {
        g.FillRectangle(&b, x, y, w, h);
        return;
    }
    Gdiplus::GraphicsPath p;
    p.AddArc(x, y, d, d, 180, 90);
    p.AddArc(x + w - d, y, d, d, 270, 90);
    p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    p.AddArc(x, y + h - d, d, d, 90, 90);
    p.CloseFigure();
    g.FillPath(&b, &p);
}

void drawTrack(Gdiplus::Graphics& g, const RECT& track, double frac, bool hot) {
    frac = std::clamp(frac, 0.0, 1.0);
    int h = hot ? S(6) : S(4);
    int cy = (track.top + track.bottom) / 2;
    RECT r = { track.left, cy - h / 2, track.right, cy - h / 2 + h };
    fillRound(g, r, h, RGB(0x4A, 0x4A, 0x4A));
    RECT f = r;
    f.right = r.left + (int)std::lround((r.right - r.left) * frac);
    if (f.right > f.left) fillRound(g, f, h, kAccent);
    if (hot) {
        float rad = (float)S(7);
        Gdiplus::SolidBrush b(Gdiplus::Color(255, 255, 255, 255));
        g.FillEllipse(&b, f.right - rad, cy - rad, 2 * rad, 2 * rad);
    }
}

// Filled play triangle or pause bars, centred in r.
void drawPlayShape(Gdiplus::Graphics& g, const RECT& r, bool pauseShape, COLORREF c) {
    Gdiplus::SolidBrush b(gc(c));
    float cx = (r.left + r.right) / 2.f, cy = (r.top + r.bottom) / 2.f, u = (float)S(1);
    if (pauseShape) {
        RECT a = { (LONG)(cx - 6 * u), (LONG)(cy - 7 * u), (LONG)(cx - 2 * u), (LONG)(cy + 7 * u) };
        RECT z = { (LONG)(cx + 2 * u), (LONG)(cy - 7 * u), (LONG)(cx + 6 * u), (LONG)(cy + 7 * u) };
        fillRound(g, a, S(2), c);
        fillRound(g, z, S(2), c);
        return;
    }
    Gdiplus::PointF pts[] = { { cx - 5 * u, cy - 8 * u }, { cx + 8 * u, cy }, { cx - 5 * u, cy + 8 * u } };
    Gdiplus::GraphicsPath p;
    p.AddPolygon(pts, 3);
    Gdiplus::Pen pen(gc(c), 2 * u);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    g.FillPath(&b, &p);
    g.DrawPath(&pen, &p);
}

void paintBar(HDC out) {
    RECT rc;
    GetClientRect(g_bar, &rc);
    HDC dc = CreateCompatibleDC(out);
    HBITMAP bmp = CreateCompatibleBitmap(out, std::max<LONG>(rc.right, 1), std::max<LONG>(rc.bottom, 1));
    HGDIOBJ old = SelectObject(dc, bmp);
    HBRUSH bg = CreateSolidBrush(kBarBg);
    FillRect(dc, &rc, bg);
    DeleteObject(bg);
    SetBkMode(dc, TRANSPARENT);
    Gdiplus::Graphics gg(dc);
    gg.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    gg.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);

    bool open = !g_path.empty();
    double dur = g_metaSeen ? g_player.duration() : 0;
    double pos = g_seekDrag && g_dragPos >= 0 ? g_dragPos : (g_metaSeen ? g_player.position() : 0);
    bool hours = dur >= 3600;
    SelectObject(dc, g_fontUi);
    SetTextColor(dc, open ? kText : kDim);
    std::wstring cur = formatTime(pos, hours), du = formatTime(dur, hours);
    RECT cr = g_curRc;
    DrawTextW(dc, cur.c_str(), -1, &cr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    RECT dr = g_durRc;
    DrawTextW(dc, du.c_str(), -1, &dr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    drawTrack(gg, g_seekRc, dur > 0 ? pos / dur : 0, (g_hover == B_SEEK || g_seekDrag) && dur > 0);

    for (auto& b : g_btns) {
        bool enabled = true;
        const wchar_t* glyph = L"";
        switch (b.id) {
        case B_OPEN: glyph = L"\xED25"; break;
        case B_PREV: glyph = L"\xE892"; enabled = open; break;
        case B_NEXT: glyph = L"\xE893"; enabled = hasNext(); break;
        case B_PLAY: enabled = open; break;
        case B_SUBS: glyph = L"\xE7F0"; enabled = !g_cues.empty(); break;
        case B_MUTE:
            glyph = g_muted || g_volume <= 0 ? L"\xE74F" : g_volume < 0.34 ? L"\xE993" : g_volume < 0.67 ? L"\xE994" : L"\xE995";
            break;
        case B_FULL: glyph = g_full ? L"\xE73F" : L"\xE740"; break;
        }
        bool hot = enabled && (g_hover == b.id || g_pressed == b.id);
        if (b.id == B_PLAY) {
            COLORREF c = !enabled ? RGB(0x3A, 0x3A, 0x3A) : hot ? RGB(0xF4, 0x3F, 0x5E) : kAccent;
            Gdiplus::SolidBrush br(gc(c));
            gg.FillEllipse(&br, (float)b.rc.left, (float)b.rc.top, (float)(b.rc.right - b.rc.left), (float)(b.rc.bottom - b.rc.top));
            bool playing = open && !g_player.paused() && !g_player.ended();
            RECT pr = b.rc;
            if (!playing) OffsetRect(&pr, S(1), 0);   // optical centre of the triangle
            drawPlayShape(gg, pr, playing, enabled ? RGB(255, 255, 255) : kDim);
            continue;
        }
        if (hot) fillRound(gg, b.rc, S(8), RGB(0x33, 0x33, 0x33));
        if (b.id == B_SPEED) {
            wchar_t buf[16];
            swprintf_s(buf, L"%g\x00D7", g_rate);
            SelectObject(dc, g_fontSpeed);
            SetTextColor(dc, !open ? kDim : std::fabs(g_rate - 1) > 1e-9 ? RGB(0xFB, 0x71, 0x85) : kText);
            RECT r = b.rc;
            DrawTextW(dc, buf, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            continue;
        }
        COLORREF col = !enabled ? RGB(0x5A, 0x5A, 0x5A) : kText;
        if (b.id == B_SUBS && enabled && g_subsOn) col = RGB(0xFB, 0x71, 0x85);
        drawGlyph(dc, b.rc, glyph, col, g_fontIcon);
        if (b.id == B_SUBS && enabled && g_subsOn) {   // small underline: subtitles are showing
            RECT u = { b.rc.left + S(13), b.rc.bottom - S(9), b.rc.right - S(13), b.rc.bottom - S(7) };
            fillRound(gg, u, S(2), RGB(0xFB, 0x71, 0x85));
        }
    }
    drawTrack(gg, g_volRc, g_muted ? 0 : g_volume, g_hover == B_VOL || g_volDrag);

    if (g_titleRc.right - g_titleRc.left > S(40)) {
        std::wstring t = open ? (g_title.empty() ? fileName(g_path) : g_title) : L"";
        std::wstring sub = open && !g_artist.empty() ? g_artist : L"";
        RECT r1 = g_titleRc, r2 = g_titleRc;
        int mid = (g_titleRc.top + g_titleRc.bottom) / 2;
        if (!sub.empty()) {
            r1.bottom = mid + S(1);
            r2.top = mid + S(1);
        }
        SelectObject(dc, g_fontTitle);
        SetTextColor(dc, kText);
        DrawTextW(dc, t.c_str(), -1, &r1, DT_LEFT | (sub.empty() ? DT_VCENTER : DT_BOTTOM) | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        if (!sub.empty()) {
            SelectObject(dc, g_fontUi);
            SetTextColor(dc, kDim);
            DrawTextW(dc, sub.c_str(), -1, &r2, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
    }
    BitBlt(out, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
}

int hitBar(POINT p) {
    if (PtInRect(&g_seekHit, p)) return B_SEEK;
    if (PtInRect(&g_volHit, p)) return B_VOL;
    for (auto& b : g_btns)
        if (PtInRect(&b.rc, p)) return b.id;
    return B_NONE;
}

double seekAt(int x) {
    double f = (double)(x - g_seekRc.left) / std::max<LONG>(1, g_seekRc.right - g_seekRc.left);
    return std::clamp(f, 0.0, 1.0) * g_player.duration();
}

void showSeekTip(POINT p) {
    double dur = g_player.duration();
    if (!g_metaSeen || dur <= 0) {
        SendMessageW(g_seekTip, TTM_TRACKACTIVATE, FALSE, 0);
        return;
    }
    static std::wstring text;
    text = formatTime(seekAt(p.x), dur >= 3600);
    TOOLINFOW ti = { sizeof ti };
    ti.hwnd = g_bar;
    ti.uId = 1;
    ti.lpszText = text.data();
    SendMessageW(g_seekTip, TTM_UPDATETIPTEXTW, 0, (LPARAM)&ti);
    POINT s = { std::clamp<LONG>(p.x, g_seekRc.left, g_seekRc.right), 0 };
    ClientToScreen(g_bar, &s);
    SIZE sz;
    DWORD dw = (DWORD)SendMessageW(g_seekTip, TTM_GETBUBBLESIZE, 0, (LPARAM)&ti);
    sz.cx = LOWORD(dw);
    sz.cy = HIWORD(dw);
    SendMessageW(g_seekTip, TTM_TRACKPOSITION, 0, MAKELPARAM(s.x - sz.cx / 2, s.y - sz.cy - S(4)));
    SendMessageW(g_seekTip, TTM_TRACKACTIVATE, TRUE, (LPARAM)&ti);
}

void barClick(int id, POINT p) {
    switch (id) {
    case B_OPEN: command(CMD_OPEN); break;
    case B_PREV: command(CMD_PREV); break;
    case B_PLAY: command(CMD_PLAYPAUSE); break;
    case B_NEXT: command(CMD_NEXT); break;
    case B_SUBS: command(CMD_SUBS); break;
    case B_MUTE: command(CMD_MUTE); break;
    case B_FULL: command(CMD_FULLSCREEN); break;
    case B_SPEED: {
        if (g_path.empty()) break;
        HMENU m = CreatePopupMenu();
        for (int i = 7; i >= 0; i--) {
            wchar_t buf[16];
            swprintf_s(buf, kRates[i] == 1.0 ? L"Normal" : L"%g\x00D7", kRates[i]);
            AppendMenuW(m, MF_STRING | (std::fabs(kRates[i] - g_rate) < 1e-9 ? MF_CHECKED : 0), CMD_SPEED_BASE + i, buf);
        }
        RECT r = {};
        for (auto& b : g_btns) if (b.id == B_SPEED) r = b.rc;
        POINT s = { r.left, r.top };
        ClientToScreen(g_bar, &s);
        int cmd = TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_BOTTOMALIGN | TPM_LEFTALIGN, s.x, s.y, g_main, nullptr);
        DestroyMenu(m);
        if (cmd) command(cmd);
        break;
    }
    }
    (void)p;
}

LRESULT CALLBACK barProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paintBar(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: layoutBar(); InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_MOUSEMOVE: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (!g_tracking) {
            TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, h, 0 };
            TrackMouseEvent(&t);
            g_tracking = true;
        }
        showBarFor(2500);
        if (g_seekDrag) {
            g_dragPos = seekAt(p.x);
            g_player.seek(g_dragPos, true);
            showSeekTip(p);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (g_volDrag) {
            setVolume((double)(p.x - g_volRc.left) / std::max<LONG>(1, g_volRc.right - g_volRc.left), false);
            return 0;
        }
        int hit = hitBar(p);
        if (hit == B_SEEK) showSeekTip(p);
        else SendMessageW(g_seekTip, TTM_TRACKACTIVATE, FALSE, 0);
        if (hit != g_hover) {
            g_hover = hit;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_tracking = false;
        if (!g_seekDrag && !g_volDrag) {
            g_hover = B_NONE;
            SendMessageW(g_seekTip, TTM_TRACKACTIVATE, FALSE, 0);
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        int hit = hitBar(p);
        if (hit == B_SEEK && g_metaSeen && g_player.duration() > 0) {
            g_seekDrag = true;
            g_dragPos = seekAt(p.x);
            g_player.seek(g_dragPos, true);
            SetCapture(h);
        } else if (hit == B_VOL) {
            g_volDrag = true;
            SetCapture(h);
            setVolume((double)(p.x - g_volRc.left) / std::max<LONG>(1, g_volRc.right - g_volRc.left), false);
        } else g_pressed = hit;
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_LBUTTONUP: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (g_seekDrag) {
            g_seekDrag = false;
            ReleaseCapture();
            g_player.seek(seekAt(p.x));   // exact position on release
            g_dragPos = -1;
        } else if (g_volDrag) {
            g_volDrag = false;
            ReleaseCapture();
            g_player.showToast(L"Volume " + std::to_wstring((int)std::lround(g_volume * 100)) + L"%");
        } else if (g_pressed != B_NONE) {
            int id = g_pressed;
            g_pressed = B_NONE;
            if (hitBar(p) == id) barClick(id, p);
        }
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (g_seekDrag && g_dragPos >= 0) g_player.seek(g_dragPos);
        g_seekDrag = g_volDrag = false;
        g_dragPos = -1;
        return 0;
    case WM_MOUSEWHEEL:
        setVolume(g_volume + 0.05 * GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA);
        return 0;
    case WM_RBUTTONUP: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ClientToScreen(h, &p);
        contextMenu(p);
        return 0;
    }
    case WM_MOUSEACTIVATE: return MA_ACTIVATE;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT CALLBACK videoProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    static POINT lastMove = { -1, -1 };
    switch (msg) {
    case WM_PAINT:
        ValidateRect(h, nullptr);
        g_player.invalidate();
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: g_player.resized(); return 0;
    case WM_LBUTTONUP:
        if (!g_path.empty()) SetTimer(g_main, T_CLICK, GetDoubleClickTime(), nullptr);
        return 0;
    case WM_LBUTTONDBLCLK:
        KillTimer(g_main, T_CLICK);
        command(CMD_FULLSCREEN);
        return 0;
    case WM_RBUTTONUP: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ClientToScreen(h, &p);
        contextMenu(p);
        return 0;
    }
    case WM_MOUSEWHEEL:
        setVolume(g_volume + 0.05 * GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA);
        return 0;
    case WM_MOUSEMOVE: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (p.x != lastMove.x || p.y != lastMove.y) {   // ignore the fake moves Windows sends on repaint
            lastMove = p;
            showBarFor(2500);
        }
        return 0;
    }
    case WM_MOUSEACTIVATE: return MA_ACTIVATE;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void dropFiles(HDROP drop) {
    UINT n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    std::vector<std::wstring> media, subs;
    for (UINT i = 0; i < n; i++) {
        UINT len = DragQueryFileW(drop, i, nullptr, 0);
        std::wstring p(len, L'\0');
        DragQueryFileW(drop, i, p.data(), len + 1);
        DWORD a = GetFileAttributesW(p.c_str());
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) {
            auto inDir = mediaInFolder(p + L"\\");
            media.insert(media.end(), inDir.begin(), inDir.end());
        } else if (isSubtitleFile(p)) subs.push_back(p);
        else media.push_back(p);
    }
    DragFinish(drop);
    if (media.size() == 1) openFile(media[0]);
    else if (media.size() > 1) {
        sortLikeExplorer(media);
        openList(media, 0);
    }
    if (!subs.empty() && !g_path.empty()) loadSubtitles(subs[0], true);
}

bool onKey(WPARAM vk) {
    bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    int cmd = 0;
    switch (vk) {
    case VK_SPACE: case 'K': cmd = CMD_PLAYPAUSE; break;
    case VK_LEFT: cmd = ctrl || shift ? CMD_BACK10 : CMD_BACK5; break;
    case VK_RIGHT: cmd = ctrl || shift ? CMD_FWD10 : CMD_FWD5; break;
    case 'J': cmd = CMD_BACK10; break;
    case 'L': cmd = CMD_FWD10; break;
    case VK_UP: cmd = CMD_VOLUP; break;
    case VK_DOWN: cmd = CMD_VOLDOWN; break;
    case 'M': cmd = CMD_MUTE; break;
    case 'F': cmd = ctrl ? CMD_NEXT : CMD_FULLSCREEN; break;
    case VK_F11: cmd = CMD_FULLSCREEN; break;
    case VK_ESCAPE: if (g_full) cmd = CMD_FULLSCREEN; break;
    case VK_HOME: cmd = CMD_START; break;
    case VK_PRIOR: cmd = CMD_PREV; break;
    case VK_NEXT: cmd = CMD_NEXT; break;
    case 'B': if (ctrl) cmd = CMD_PREV; break;
    case 'O': if (ctrl) cmd = CMD_OPEN; break;
    case 'P': if (ctrl) cmd = CMD_PLAYPAUSE; break;
    case 'W': if (ctrl) cmd = CMD_CLOSE; break;
    case 'S': cmd = ctrl && shift ? CMD_SLOWER : ctrl ? CMD_STOP : 0; break;
    case 'G': if (ctrl && shift) cmd = CMD_FASTER; break;
    case 'N': if (ctrl && shift) cmd = CMD_NORMALSPEED; break;
    case 'C': if (!ctrl) cmd = CMD_SUBS; break;
    case 'T': if (ctrl) cmd = CMD_ONTOP; break;
    case VK_OEM_6: cmd = CMD_FASTER; break;     // ]
    case VK_OEM_4: cmd = CMD_SLOWER; break;     // [
    case VK_BACK: cmd = CMD_NORMALSPEED; break;
    case VK_OEM_PERIOD: cmd = CMD_FRAMEFWD; break;
    case VK_OEM_COMMA: cmd = CMD_FRAMEBACK; break;
    }
    if (!cmd) return false;
    command(cmd);
    return true;
}

LRESULT query(WPARAM what) {
    switch (what) {
    case 0: return (LRESULT)std::llround(g_player.position() * 1000);
    case 1: return (LRESULT)std::llround(g_player.duration() * 1000);
    case 2: return g_player.paused();
    case 3: return (LRESULT)std::lround(g_volume * 100);
    case 4: return g_muted;
    case 5: return (LRESULT)std::lround(g_rate * 100);
    case 6: return g_index;
    case 7: return g_player.hasVideo();
    case 8: return g_player.errorCode();
    case 9: return (LRESULT)g_player.framesShown();
    case 10: return g_metaSeen;
    case 11: return (LRESULT)g_cues.size();
    case 12: return g_full;
    case 13: return (LRESULT)g_list.size();
    case 14: return g_player.hasAudio();
    case 15: return smtc::ready();
    case 16: return g_subsOn;
    case 17: return g_player.ended();
    case 20: case 21: case 22: case 23: return (LRESULT)std::llround(g_phase[what - 20]);
    }
    return -1;
}

LRESULT CALLBACK mainProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_main = h;
        g_dpi = GetDpiForWindow(h);
        BOOL dark = TRUE;
        DwmSetWindowAttribute(h, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
        makeFonts();
        g_video = CreateWindowExW(0, L"SpelaVideo", L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, 0, 0, h, nullptr, g_inst, nullptr);
        g_bar = CreateWindowExW(0, L"SpelaBar", L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, 0, 0, h, nullptr, g_inst, nullptr);
        g_tip = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
                                0, 0, 0, 0, h, nullptr, g_inst, nullptr);
        g_seekTip = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
                                    0, 0, 0, 0, h, nullptr, g_inst, nullptr);
        SetWindowTheme(g_tip, L"DarkMode_Explorer", nullptr);
        SetWindowTheme(g_seekTip, L"DarkMode_Explorer", nullptr);
        TOOLINFOW ti = { sizeof ti };
        ti.uFlags = TTF_TRACK | TTF_ABSOLUTE;
        ti.hwnd = g_bar;
        ti.uId = 1;
        ti.lpszText = (LPWSTR)L"";
        SendMessageW(g_seekTip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
        DragAcceptFiles(h, TRUE);
        return 0;
    }
    case WM_SIZE: layout(); return 0;
    case WM_GETMINMAXINFO: {
        auto mmi = (MINMAXINFO*)lp;
        mmi->ptMinTrackSize = { S(400), S(260) };
        return 0;
    }
    case WM_DPICHANGED: {
        g_dpi = HIWORD(wp);
        makeFonts();
        RECT* r = (RECT*)lp;
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (msg == WM_SYSKEYDOWN && wp == VK_RETURN) {   // Alt+Enter
            command(CMD_FULLSCREEN);
            return 0;
        }
        if (msg == WM_KEYDOWN && onKey(wp)) return 0;
        break;
    case WM_APPCOMMAND:
        switch (GET_APPCOMMAND_LPARAM(lp)) {
        case APPCOMMAND_MEDIA_PLAY_PAUSE: command(CMD_PLAYPAUSE); return TRUE;
        case APPCOMMAND_MEDIA_PLAY: if (g_player.paused()) command(CMD_PLAYPAUSE); return TRUE;
        case APPCOMMAND_MEDIA_PAUSE: if (!g_player.paused()) command(CMD_PLAYPAUSE); return TRUE;
        case APPCOMMAND_MEDIA_STOP: command(CMD_STOP); return TRUE;
        case APPCOMMAND_MEDIA_NEXTTRACK: command(CMD_NEXT); return TRUE;
        case APPCOMMAND_MEDIA_PREVIOUSTRACK: command(CMD_PREV); return TRUE;
        case APPCOMMAND_MEDIA_FAST_FORWARD: command(CMD_FWD10); return TRUE;
        case APPCOMMAND_MEDIA_REWIND: command(CMD_BACK10); return TRUE;
        }
        break;
    case WM_APP_SMTC:
        switch (wp) {
        case 0: if (g_player.paused()) togglePlay(); break;
        case 1: if (!g_player.paused()) togglePlay(); break;
        case 2: command(CMD_STOP); break;
        case 4: command(CMD_FWD10); break;
        case 5: command(CMD_BACK10); break;
        case 6: command(CMD_NEXT); break;
        case 7: command(CMD_PREV); break;
        }
        return 0;
    case WM_COMMAND: command(LOWORD(wp)); return 0;
    case WM_APP_MEDIA: onMedia((DWORD)wp, (long)lp); return 0;
    case WM_APP_QUERY: return query(wp);
    case WM_COPYDATA: {   // automation (test mode only): dump the next frame to the given .bmp path
        auto cd = (COPYDATASTRUCT*)lp;
        if (!g_testMode || cd->dwData != 1 || cd->cbData < 2) return FALSE;
        g_player.dumpNextFrame(std::wstring((const wchar_t*)cd->lpData, cd->cbData / 2));
        return TRUE;
    }
    case WM_TIMER:
        if (wp == T_POS) InvalidateRect(g_bar, nullptr, FALSE);
        else if (wp == T_CLICK) {
            KillTimer(h, T_CLICK);
            command(CMD_PLAYPAUSE);
        } else if (wp == T_HIDEBAR) {
            KillTimer(h, T_HIDEBAR);
            POINT p;
            GetCursorPos(&p);
            RECT br;
            GetWindowRect(g_bar, &br);
            if (g_full && !PtInRect(&br, p) && !g_seekDrag && !g_volDrag) {
                g_barShown = false;
                SendMessageW(g_seekTip, TTM_TRACKACTIVATE, FALSE, 0);
                layout();
                while (ShowCursor(FALSE) >= 0) {}
            } else if (g_full) SetTimer(h, T_HIDEBAR, 2500, nullptr);
        } else if (wp == T_FRAMECHECK) {
            // Sound plays but no picture ever arrived: the video codec is missing.
            if (g_player.hasVideo() && !g_player.paused() && g_player.framesShown() == 0 && g_player.position() > 1.5 && !g_codecWarned) {
                g_codecWarned = true;
                KillTimer(h, T_FRAMECHECK);
                std::wstring detail;
                errorText(MF_MEDIA_ENGINE_ERR_SRC_NOT_SUPPORTED, MF_E_TOPO_CODEC_NOT_FOUND, detail);
                detail = L"Windows on this PC has no decoder for this video's picture, so only the sound plays." + detail.substr(detail.find(L'.') + 1);
                g_player.setMode(ViewMode::Message);
                g_player.setMessage(L"\xE7BA", L"Can't show the picture", detail);
            } else if (g_player.framesShown() > 0) KillTimer(h, T_FRAMECHECK);
        }
        return 0;
    case WM_DROPFILES: dropFiles((HDROP)wp); return 0;
    case WM_SETTINGCHANGE: break;
    case WM_CLOSE:
        rememberPosition();
        saveSettings();
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        smtc::shutdown();
        g_player.shutdown();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    g_inst = inst;
    QueryPerformanceCounter(&g_t0);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc = { sizeof icc, ICC_WIN95_CLASSES };
    InitCommonControlsEx(&icc);
    allowDarkMenus();
    Gdiplus::GdiplusStartupInput gsi;
    ULONG_PTR gdipToken = 0;
    Gdiplus::GdiplusStartup(&gdipToken, &gsi, nullptr);

    std::wstring file;
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        if (a.rfind(L"--testpos=", 0) == 0) {   // automation: place the window, never take focus
            g_testMode = true;
            swscanf_s(a.c_str() + 10, L"%ld,%ld,%ld,%ld", &g_testRect.left, &g_testRect.top, &g_testRect.right, &g_testRect.bottom);
        } else if (file.empty()) file = a;
    }
    LocalFree(argv);

    g_volume = std::min<DWORD>(regGet(L"Volume", 80), 100) / 100.0;
    g_muted = regGet(L"Muted", 0) != 0;
    g_subsOn = regGet(L"Subtitles", 1) != 0;
    g_onTop = regGet(L"OnTop", 0) != 0;

    HICON icon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    WNDCLASSEXW wc = { sizeof wc };
    wc.lpfnWndProc = mainProc;
    wc.hInstance = inst;
    wc.hIcon = icon;
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"SpelaMain";
    RegisterClassExW(&wc);
    wc.lpfnWndProc = videoProc;
    wc.style = CS_DBLCLKS;
    wc.hIcon = wc.hIconSm = nullptr;
    wc.lpszClassName = L"SpelaVideo";
    RegisterClassExW(&wc);
    wc.lpfnWndProc = barProc;
    wc.style = 0;
    wc.lpszClassName = L"SpelaBar";
    RegisterClassExW(&wc);

    UINT sysDpi = GetDpiForSystem();
    int w = MulDiv(960, sysDpi, 96), h = MulDiv(620, sysDpi, 96);
    HWND hwnd = CreateWindowExW(0, L"SpelaMain", L"Spela", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, w, h,
                                nullptr, nullptr, inst, nullptr);
    if (!hwnd) return 1;
    if (g_testMode) {
        SetWindowPos(hwnd, nullptr, g_testRect.left, g_testRect.top, g_testRect.right, g_testRect.bottom, SWP_NOZORDER | SWP_NOACTIVATE);
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        g_fitDone = true;
    } else {
        WINDOWPLACEMENT wp = { sizeof wp };
        DWORD sz = sizeof wp;
        if (RegGetValueW(HKEY_CURRENT_USER, kRegKey, L"Placement", RRF_RT_REG_BINARY, nullptr, &wp, &sz) == ERROR_SUCCESS &&
            sz == sizeof wp && wp.length == sizeof wp) {
            if (wp.showCmd == SW_SHOWMINIMIZED || wp.showCmd == SW_MINIMIZE) wp.showCmd = SW_SHOWNORMAL;
            if (show != SW_SHOWDEFAULT && show != SW_SHOWNORMAL) wp.showCmd = show;
            SetWindowPlacement(hwnd, &wp);   // also keeps the window on a connected monitor
            g_fitDone = true;                // the user chose this size
        } else ShowWindow(hwnd, show);
    }
    if (g_onTop) SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    layout();
    UpdateWindow(hwnd);

    g_playerOk = g_player.init(g_video, hwnd);
    mark(0);
    if (!g_playerOk) {
        g_player.setMode(ViewMode::Message);
        g_player.setMessage(L"\xE7BA", L"Media playback isn't available",
                            L"Spela couldn't start Media Foundation or Direct3D on this PC. On Windows N editions, install the Media Feature Pack.");
    } else {
        g_player.setVolume(g_volume);
        g_player.setMuted(g_muted);
        g_player.setSubtitlesVisible(g_subsOn);
        smtc::init(hwnd);
        if (!file.empty()) openFile(file);
        else showEmpty();
    }

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    Gdiplus::GdiplusShutdown(gdipToken);
    CoUninitialize();
    return (int)m.wParam;
}
