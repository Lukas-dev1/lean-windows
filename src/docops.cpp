// docops.cpp - what the commands do: files, formatting, lists, styles, tables, find, print.
#include "app.h"
#include <commdlg.h>
#include <richole.h>
#include <shellapi.h>
#include <tom.h>
#include <algorithm>
#include <cmath>
#include <cwctype>

#pragma comment(lib, "oleaut32")

App app;

// ======================= small helpers =======================
static CHARRANGE sel() {
    CHARRANGE cr{};
    SendMessageW(app.re, EM_EXGETSEL, 0, (LPARAM)&cr);
    return cr;
}
static void setSel(LONG a, LONG b) {
    CHARRANGE cr{a, b};
    SendMessageW(app.re, EM_EXSETSEL, 0, (LPARAM)&cr);
}
static LONG textLength() {
    GETTEXTLENGTHEX gl{GTL_NUMCHARS | GTL_PRECISE, 1200};
    return (LONG)SendMessageW(app.re, EM_GETTEXTLENGTHEX, (WPARAM)&gl, 0);
}
static std::wstring textRange(LONG a, LONG b) {
    if (b <= a) return {};
    std::wstring t(b - a + 1, 0);
    TEXTRANGEW tr{{a, b}, &t[0]};
    LONG n = (LONG)SendMessageW(app.re, EM_GETTEXTRANGE, 0, (LPARAM)&tr);
    t.resize(n > 0 ? n : 0);
    return t;
}
static void message(const wchar_t *text, UINT icon = MB_ICONINFORMATION) {
    MessageBoxW(app.frame, text, L"Skrivark", icon | MB_OK);
}
static std::wstring lowerExt(const std::wstring &p) {
    size_t dot = p.rfind(L'.'), slash = p.find_last_of(L"\\/");
    std::wstring e = dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash) ? L"" : p.substr(dot + 1);
    for (auto &c : e) c = (wchar_t)towlower(c);
    return e;
}

static ITextDocument *tomDoc() {
    IRichEditOle *ole = nullptr;
    if (!SendMessageW(app.re, EM_GETOLEINTERFACE, 0, (LPARAM)&ole) || !ole) return nullptr;
    ITextDocument *d = nullptr;
    ole->QueryInterface(__uuidof(ITextDocument), (void **)&d);
    ole->Release();
    return d;
}
// Groups several edits into one undo step.
struct EditGroup {
    ITextDocument2 *d2 = nullptr;
    EditGroup() {
        if (ITextDocument *d = tomDoc()) {
            d->QueryInterface(__uuidof(ITextDocument2), (void **)&d2);
            d->Release();
        }
        if (d2) d2->BeginEditCollection();
    }
    ~EditGroup() {
        if (d2) { d2->EndEditCollection(); d2->Release(); }
    }
};

static PARAFORMAT2 getPara() {
    PARAFORMAT2 pf{};
    pf.cbSize = sizeof pf;
    SendMessageW(app.re, EM_GETPARAFORMAT, 0, (LPARAM)&pf);
    return pf;
}
static void setPara(PARAFORMAT2 &pf) {
    pf.cbSize = sizeof pf;
    SendMessageW(app.re, EM_SETPARAFORMAT, 0, (LPARAM)&pf);
}
static CHARFORMAT2W getChar() {
    CHARFORMAT2W cf{};
    cf.cbSize = sizeof cf;
    SendMessageW(app.re, EM_GETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
    return cf;
}
static bool wordChar(wchar_t c) { return iswalnum(c) || c == L'\'' || c == L'_'; }
// Like Word: with no selection, character formatting applies to the word around the caret.
static void setChar(CHARFORMAT2W &cf) {
    cf.cbSize = sizeof cf;
    CHARRANGE cr = sel();
    WPARAM how = SCF_SELECTION;
    if (cr.cpMin == cr.cpMax && cr.cpMin > 0) {
        std::wstring around = textRange(cr.cpMin - 1, cr.cpMin + 1);
        if (around.size() == 2 && wordChar(around[0]) && wordChar(around[1])) how |= SCF_WORD;
    }
    SendMessageW(app.re, EM_SETCHARFORMAT, how, (LPARAM)&cf);
}
static COLORREF cref(uint32_t rgb) { return RGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255); }

// ======================= documents =======================
bool isDirty() { return SendMessageW(app.re, EM_GETMODIFY, 0, 0) != 0; }

std::wstring docTitle() {
    if (app.path.empty()) return L"Document" + std::to_wstring(app.untitled);
    size_t s = app.path.find_last_of(L"\\/");
    return s == std::wstring::npos ? app.path : app.path.substr(s + 1);
}

static Doc blankDoc() {
    Doc d;
    d.styles = builtinStyles();
    Block b;
    b.para.p = d.styles[0].p;
    b.para.mark = d.styles[0].c;
    d.blocks.push_back(b);
    return d;
}

void newDocument() {
    app.doc = blankDoc();
    editorSetDoc(app.re, app.doc);
    app.path.clear();
    app.format = 0;
    frameLayout();
    scheduleStats();
    frameRefresh();
}

static std::wstring decodeText(const std::string &b) {
    if (b.size() >= 2 && (unsigned char)b[0] == 0xFF && (unsigned char)b[1] == 0xFE)
        return std::wstring((const wchar_t *)(b.data() + 2), (b.size() - 2) / 2);
    if (b.size() >= 2 && (unsigned char)b[0] == 0xFE && (unsigned char)b[1] == 0xFF) {
        std::wstring w;
        for (size_t i = 2; i + 1 < b.size(); i += 2) w += (wchar_t)(((unsigned char)b[i] << 8) | (unsigned char)b[i + 1]);
        return w;
    }
    size_t off = b.size() >= 3 && (unsigned char)b[0] == 0xEF && (unsigned char)b[1] == 0xBB && (unsigned char)b[2] == 0xBF ? 3 : 0;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, b.data() + off, (int)(b.size() - off), nullptr, 0);
    UINT cp = n > 0 || b.size() == off ? CP_UTF8 : CP_ACP;
    n = MultiByteToWideChar(cp, 0, b.data() + off, (int)(b.size() - off), nullptr, 0);
    std::wstring w(n > 0 ? n : 0, 0);
    if (n > 0) MultiByteToWideChar(cp, 0, b.data() + off, (int)(b.size() - off), &w[0], n);
    return w;
}

bool openDocument(const std::wstring &path) {
    std::string bytes;
    if (!readFile(path, bytes)) { message((L"Skrivark can't open \"" + path + L"\".").c_str(), MB_ICONERROR); return false; }
    Doc d;
    int format;
    if (bytes.size() >= 4 && !memcmp(bytes.data(), "PK\x03\x04", 4)) {
        std::wstring err;
        if (!readDocxBytes(bytes, d, err)) { message(err.c_str(), MB_ICONERROR); return false; }
        format = 0;
    } else if (bytes.size() >= 8 && !memcmp(bytes.data(), "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8)) {
        message(L"This is an older Word 97-2003 document (.doc), which Skrivark can't open.\n\nOpen it in Word and save it as a Word Document (.docx).", MB_ICONWARNING);
        return false;
    } else if (bytes.compare(0, 5, "{\\rtf") == 0) {
        d = blankDoc();
        format = 1;
    } else {
        d = blankDoc();
        d.blocks.clear();
        std::wstring t = decodeText(bytes);
        size_t i = 0;
        do {
            size_t e = t.find_first_of(L"\r\n", i);
            std::wstring line = t.substr(i, e == std::wstring::npos ? std::wstring::npos : e - i);
            Block b;
            b.para.p = d.styles[0].p;
            b.para.p.after = 0;
            b.para.p.line = 240;
            b.para.mark = d.styles[0].c;
            if (!line.empty()) {
                Run r;
                r.text = line;
                r.f = d.styles[0].c;
                b.para.runs.push_back(r);
            }
            d.blocks.push_back(std::move(b));
            if (e == std::wstring::npos) break;
            i = e + (t[e] == L'\r' && e + 1 < t.size() && t[e + 1] == L'\n' ? 2 : 1);
        } while (i <= t.size());
        format = 2;
    }
    SetCursor(LoadCursor(nullptr, IDC_WAIT));
    app.doc = std::move(d);
    if (format == 1) {
        SendMessageW(app.re, WM_SETREDRAW, FALSE, 0);
        editorStreamIn(app.re, bytes, SF_RTF);
        SendMessageW(app.re, EM_EMPTYUNDOBUFFER, 0, 0);
        SendMessageW(app.re, EM_SETMODIFY, FALSE, 0);
        SendMessageW(app.re, EM_SETSEL, 0, 0);
        SendMessageW(app.re, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(app.re, nullptr, TRUE);
    } else editorSetDoc(app.re, app.doc);
    app.path = path;
    app.format = format;
    frameLayout();
    scheduleStats();
    frameRefresh();
    if (!app.doc.lost.empty()) {
        std::wstring m = L"This document uses features Skrivark doesn't support yet. If you save it, these will be changed or removed:\n";
        for (auto &l : app.doc.lost) m += L"\n  \x2022 " + l;
        message(m.c_str(), MB_ICONWARNING);
    }
    return true;
}

bool saveDocument(bool saveAs) {
    std::wstring path = app.path;
    int format = app.format;
    if (saveAs || path.empty()) {
        wchar_t file[MAX_PATH] = L"";
        std::wstring base = path.empty() ? docTitle() : path;
        if (!path.empty()) {
            size_t dot = base.rfind(L'.'), slash = base.find_last_of(L"\\/");
            if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash)) base = base.substr(0, dot);
        }
        wcsncpy(file, base.c_str(), MAX_PATH - 1);
        OPENFILENAMEW of{sizeof of};
        of.hwndOwner = app.frame;
        of.lpstrFilter = L"Word Document (*.docx)\0*.docx\0Rich Text Format (*.rtf)\0*.rtf\0Plain Text (*.txt)\0*.txt\0";
        of.nFilterIndex = format + 1;
        of.lpstrFile = file;
        of.nMaxFile = MAX_PATH;
        of.lpstrDefExt = L"docx";
        of.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOREADONLYRETURN;
        if (!GetSaveFileNameW(&of)) return false;
        path = file;
        std::wstring e = lowerExt(path);
        format = e == L"rtf" ? 1 : e == L"txt" ? 2 : e == L"docx" ? 0 : (int)of.nFilterIndex - 1;
        if (format == 2 && app.format != 2 &&
            MessageBoxW(app.frame, L"Saving as plain text keeps only the words: formatting, pictures and tables are lost.\n\nSave as plain text anyway?", L"Skrivark",
                        MB_ICONWARNING | MB_YESNO) != IDYES)
            return false;
    }
    SetCursor(LoadCursor(nullptr, IDC_WAIT));
    bool ok;
    std::wstring err;
    if (format == 0) {
        editorGetDoc(app.re, app.doc);
        ok = saveDocx(path, app.doc, err);
    } else if (format == 1) {
        ok = writeFileAtomic(path, editorStreamOut(app.re, SF_RTF));
    } else {
        std::string raw = editorStreamOut(app.re, SF_TEXT | SF_UNICODE);
        std::wstring w((const wchar_t *)raw.data(), raw.size() / 2);
        std::wstring out;
        for (size_t i = 0; i < w.size(); i++) {   // normalise line ends to CRLF
            wchar_t c = w[i];
            if (c == L'\r') { out += L"\r\n"; if (i + 1 < w.size() && w[i + 1] == L'\n') i++; }
            else if (c == L'\n') out += L"\r\n";
            else if (c != 0xFFFC) out += c;
        }
        ok = writeFileAtomic(path, "\xEF\xBB\xBF" + utf8(out));
    }
    if (!ok) {
        message(err.empty() ? L"The document could not be saved. Is the file open in another program, or is the folder read-only?" : err.c_str(), MB_ICONERROR);
        return false;
    }
    app.path = path;
    app.format = format;
    SendMessageW(app.re, EM_SETMODIFY, FALSE, 0);
    frameRefresh();
    return true;
}

bool confirmClose() {
    if (!isDirty()) return true;
    std::wstring q = L"Do you want to save your changes to " + docTitle() + L"?";
    int r = MessageBoxW(app.frame, q.c_str(), L"Skrivark", MB_YESNOCANCEL | MB_ICONWARNING);
    if (r == IDCANCEL) return false;
    if (r == IDYES) return saveDocument(false);
    return true;
}

// ======================= character formatting =======================
void toggleChar(DWORD mask, DWORD effect) {
    CHARFORMAT2W cur = getChar();
    bool on = (cur.dwMask & mask) && (cur.dwEffects & effect);
    CHARFORMAT2W cf{};
    cf.dwMask = mask;
    cf.dwEffects = on ? 0 : effect;
    if (mask == CFM_UNDERLINE) {
        cf.dwMask |= CFM_UNDERLINETYPE;
        cf.bUnderlineType = on ? CFU_UNDERLINENONE : CFU_UNDERLINE;
    }
    setChar(cf);
}

void setCharColor(uint32_t rgb, bool background) {
    CHARFORMAT2W cf{};
    if (background) {
        cf.dwMask = CFM_BACKCOLOR;
        if (rgb == AUTO) cf.dwEffects = CFE_AUTOBACKCOLOR;
        else cf.crBackColor = cref(rgb);
    } else {
        cf.dwMask = CFM_COLOR;
        if (rgb == AUTO) cf.dwEffects = CFE_AUTOCOLOR;
        else cf.crTextColor = cref(rgb);
    }
    setChar(cf);
}

void setFontFace(const std::wstring &face) {
    if (face.empty()) return;
    CHARFORMAT2W cf{};
    cf.dwMask = CFM_FACE | CFM_CHARSET;
    cf.bCharSet = DEFAULT_CHARSET;
    wcsncpy(cf.szFaceName, face.c_str(), LF_FACESIZE - 1);
    setChar(cf);
}

void setFontSize(double pt) {
    if (!(pt >= 1 && pt <= 1638)) return;
    CHARFORMAT2W cf{};
    cf.dwMask = CFM_SIZE;
    cf.yHeight = (LONG)std::lround(pt * 20);
    setChar(cf);
}

void growFont(int dir) { SendMessageW(app.re, EM_SETFONTSIZE, (WPARAM)dir, 0); }

void showFontDialog() {
    CHARFORMAT2W cur = getChar();
    LOGFONTW lf{};
    HDC dc = GetDC(app.re);
    lf.lfHeight = -MulDiv(cur.yHeight, GetDeviceCaps(dc, LOGPIXELSY), 1440);
    ReleaseDC(app.re, dc);
    lf.lfWeight = (cur.dwEffects & CFE_BOLD) ? FW_BOLD : FW_NORMAL;
    lf.lfItalic = (cur.dwEffects & CFE_ITALIC) ? 1 : 0;
    lf.lfUnderline = (cur.dwEffects & CFE_UNDERLINE) ? 1 : 0;
    lf.lfStrikeOut = (cur.dwEffects & CFE_STRIKEOUT) ? 1 : 0;
    lf.lfCharSet = DEFAULT_CHARSET;
    wcsncpy(lf.lfFaceName, cur.szFaceName, LF_FACESIZE - 1);
    CHOOSEFONTW cfd{sizeof cfd};
    cfd.hwndOwner = app.frame;
    cfd.lpLogFont = &lf;
    cfd.rgbColors = (cur.dwEffects & CFE_AUTOCOLOR) ? GetSysColor(COLOR_WINDOWTEXT) : cur.crTextColor;
    cfd.Flags = CF_EFFECTS | CF_INITTOLOGFONTSTRUCT | CF_NOVERTFONTS | CF_SCREENFONTS;
    if (!ChooseFontW(&cfd)) return;
    CHARFORMAT2W cf{};
    cf.dwMask = CFM_FACE | CFM_SIZE | CFM_BOLD | CFM_ITALIC | CFM_UNDERLINE | CFM_UNDERLINETYPE | CFM_STRIKEOUT | CFM_COLOR | CFM_CHARSET;
    wcsncpy(cf.szFaceName, lf.lfFaceName, LF_FACESIZE - 1);
    cf.bCharSet = DEFAULT_CHARSET;
    cf.yHeight = cfd.iPointSize * 2;
    cf.dwEffects = (lf.lfWeight >= FW_SEMIBOLD ? CFE_BOLD : 0) | (lf.lfItalic ? CFE_ITALIC : 0) | (lf.lfUnderline ? CFE_UNDERLINE : 0) | (lf.lfStrikeOut ? CFE_STRIKEOUT : 0);
    cf.bUnderlineType = lf.lfUnderline ? CFU_UNDERLINE : CFU_UNDERLINENONE;
    cf.crTextColor = cfd.rgbColors;
    setChar(cf);
}

// ======================= paragraphs =======================
void setAlign(WORD align) {
    PARAFORMAT2 cur = getPara();
    PARAFORMAT2 pf{};
    pf.dwMask = PFM_ALIGNMENT;
    pf.wAlignment = (cur.dwMask & PFM_ALIGNMENT) && cur.wAlignment == align && align != PFA_LEFT ? (WORD)PFA_LEFT : align;
    setPara(pf);
}

static WORD numberingStyle(int suffix) {
    switch (suffix) {
    case LS_PAREN: return PFNS_PAREN;
    case LS_PARENS: return PFNS_PARENS;
    case LS_PLAIN: return PFNS_PLAIN;
    default: return PFNS_PERIOD;
    }
}
static int levelOf(const PARAFORMAT2 &pf) { return std::clamp((int)((pf.dxStartIndent + pf.dxOffset + 360) / 720 - 1), 0, 8); }

// Number the previous paragraph at this indent shows, so a list continues across sub-levels.
static int continueNumber(LONG cp, LONG left, int kind) {
    Doc d;
    d.styles = app.doc.styles;
    editorGetDoc(app.re, d);
    std::vector<long> starts = editorParagraphs(app.re);
    int last = 0;
    size_t k = 0;
    for (auto &b : d.blocks) {
        if (b.isTable) continue;
        if (k >= starts.size() || starts[k] >= cp) break;
        const ParaFmt &p = b.para.p;
        if (p.list == kind && p.left == left) last = p.listNum;
        else if (p.list == L_NONE && p.left < left) last = 0;   // a normal paragraph ends the list
        k++;
    }
    return last + 1;
}

// Sets the paragraph style id of every paragraph touching [cpMin, cpMax].
static void paraBounds(LONG cpMin, LONG cpMax, LONG &a, LONG &b);
static void setStyleIds(LONG cpMin, LONG cpMax, int idx) {
    LONG a, b;
    paraBounds(cpMin, cpMax, a, b);
    std::wstring t = editorText(app.re);
    for (LONG k = a; k < std::max(b, a + 1); k++)   // an empty last paragraph has no characters at all
        if (k == a || (k <= (LONG)t.size() && (t[k - 1] == L'\r' || t[k - 1] == 0x0007))) editorSetStyleAt(app.re, app.doc, k, idx);
}
// Spacing and alignment of a style, applied to the selected paragraphs.
static void paraLook(const ParaFmt &p, WORD align) {
    PARAFORMAT2 pf{};
    pf.dwMask = PFM_SPACEBEFORE | PFM_SPACEAFTER | PFM_LINESPACING | PFM_ALIGNMENT;
    pf.dySpaceBefore = p.before;
    pf.dySpaceAfter = p.after;
    pf.bLineSpacingRule = p.lineRule == 0 ? 5 : p.lineRule == 1 ? 4 : 3;
    pf.dyLineSpacing = p.lineRule == 0 ? (LONG)std::lround(p.line / 12.0) : p.line;
    pf.wAlignment = align ? align : (WORD)PFA_LEFT;
    setPara(pf);
}
// Word gives list items the List Paragraph style: no space between the items.
static void listStyle(bool on) {
    CHARRANGE cr = sel();
    PARAFORMAT2 cur = getPara();
    int lp = styleIndex(app.doc, "List Paragraph");
    if (on && lp > 0) {
        setStyleIds(cr.cpMin, cr.cpMax, lp);
        PARAFORMAT2 pf{};
        pf.dwMask = PFM_SPACEAFTER;
        pf.dySpaceAfter = 0;
        setPara(pf);
    } else if (!on) {
        setStyleIds(cr.cpMin, cr.cpMax, 0);
        paraLook(app.doc.styles[0].p, cur.wAlignment);
    }
}

void toggleList(int kind, int suffix) {
    PARAFORMAT2 cur = getPara();
    bool same = (cur.dwMask & PFM_NUMBERING) && cur.wNumbering == kind && (kind == L_BULLET || cur.wNumberingStyle == numberingStyle(suffix));
    EditGroup g;
    PARAFORMAT2 pf{};
    pf.dwMask = PFM_NUMBERING | PFM_STARTINDENT | PFM_OFFSET | PFM_NUMBERINGSTYLE | PFM_NUMBERINGSTART | PFM_NUMBERINGTAB;
    if (same) {
        pf.wNumbering = 0;
        pf.dxStartIndent = 0;
        pf.dxOffset = 0;
    } else {
        int left = cur.wNumbering ? cur.dxStartIndent + cur.dxOffset : 720;
        pf.wNumbering = (WORD)kind;
        pf.dxStartIndent = left - 360;
        pf.dxOffset = 360;
        pf.wNumberingTab = 360;
        pf.wNumberingStyle = kind == L_BULLET ? 0 : numberingStyle(suffix);
        pf.wNumberingStart = 1;
        if (kind != L_BULLET) {
            CHARRANGE cr = sel();
            int n = continueNumber(cr.cpMin, left, kind);
            pf.wNumberingStart = (WORD)n;
            if (n == 1) pf.wNumberingStyle |= PFNS_NEWNUMBER;
        }
    }
    listStyle(!same);
    setPara(pf);
}

void changeIndent(int dir) {
    PARAFORMAT2 cur = getPara();
    int left = cur.dxStartIndent + cur.dxOffset;
    EditGroup g;
    if (cur.wNumbering && (cur.dwMask & PFM_NUMBERING)) {
        int level = std::clamp(levelOf(cur) + dir, 0, 8);
        int newLeft = 720 * (level + 1);
        PARAFORMAT2 pf{};
        pf.dwMask = PFM_STARTINDENT | PFM_OFFSET | PFM_NUMBERING | PFM_NUMBERINGSTART | PFM_NUMBERINGSTYLE;
        pf.dxStartIndent = newLeft - 360;
        pf.dxOffset = 360;
        if (cur.wNumbering == L_BULLET) {
            pf.wNumbering = L_BULLET;
            pf.wNumberingStart = 1;
        } else {
            static const WORD kinds[3] = {L_DECIMAL, L_LOWERLETTER, L_LOWERROMAN};
            pf.wNumbering = kinds[level % 3];
            pf.wNumberingStyle = PFNS_PERIOD;
            CHARRANGE cr = sel();
            int n = continueNumber(cr.cpMin, newLeft, pf.wNumbering);
            pf.wNumberingStart = (WORD)n;
            if (n == 1) pf.wNumberingStyle |= PFNS_NEWNUMBER;
        }
        setPara(pf);
        return;
    }
    if (dir < 0 && left <= 0) return;
    PARAFORMAT2 pf{};
    pf.dwMask = PFM_STARTINDENT | PFM_OFFSET;
    int target = dir > 0 ? (left / 720 + 1) * 720 : std::max(0, ((left + 719) / 720 - 1) * 720);
    pf.dxOffset = cur.dxOffset;
    pf.dxStartIndent = target - cur.dxOffset;
    setPara(pf);
}

void setLineSpacing(double lines) {
    PARAFORMAT2 pf{};
    pf.dwMask = PFM_LINESPACING;
    pf.bLineSpacingRule = 5;
    pf.dyLineSpacing = (LONG)std::lround(lines * 20);
    setPara(pf);
}

void toggleSpace(bool before) {
    PARAFORMAT2 cur = getPara();
    PARAFORMAT2 pf{};
    if (before) {
        pf.dwMask = PFM_SPACEBEFORE;
        pf.dySpaceBefore = cur.dySpaceBefore > 0 ? 0 : 240;
    } else {
        pf.dwMask = PFM_SPACEAFTER;
        pf.dySpaceAfter = cur.dySpaceAfter > 0 ? 0 : 160;
    }
    setPara(pf);
}

// ======================= styles =======================
int styleAtCaret() { return editorStyleAt(app.re, app.doc, sel().cpMin); }

// The paragraphs covering [cpMin, cpMax], including the final paragraph mark.
static void paraBounds(LONG cpMin, LONG cpMax, LONG &a, LONG &b) {
    std::wstring t = editorText(app.re);
    LONG n = (LONG)t.size();
    a = std::clamp(cpMin, 0L, n);
    while (a > 0 && t[a - 1] != L'\r' && t[a - 1] != 0x0007) a--;
    b = std::clamp(cpMax, a, n);
    while (b < n && t[b] != L'\r' && t[b] != 0x0007) b++;
    if (b < n) b++;
}

void applyStyle(int idx) {
    if (idx < 0 || idx >= (int)app.doc.styles.size()) return;
    const StyleDef &s = app.doc.styles[idx];
    ITextDocument *d = tomDoc();
    if (!d) return;
    EditGroup g;
    CHARRANGE cr = sel();
    LONG a, b;
    paraBounds(cr.cpMin, cr.cpMax, a, b);
    PARAFORMAT2 cur = getPara();
    bool list = (cur.dwMask & PFM_NUMBERING) && cur.wNumbering;
    // the style id each paragraph carries; first, because RichEdit restyles a paragraph when it changes
    {
        std::wstring t = editorText(app.re);
        for (LONG k = a; k < std::max(b, a + 1); k++)   // an empty last paragraph has no characters at all
            if (k == a || (k <= (LONG)t.size() && (t[k - 1] == L'\r' || t[k - 1] == 0x0007))) editorSetStyleAt(app.re, app.doc, k, idx);
    }
    ITextRange *r = nullptr;
    if (SUCCEEDED(d->Range(a, b, &r)) && r) {
        ITextPara *p = nullptr;
        if (SUCCEEDED(r->GetPara(&p)) && p) {
            static const long al[] = {tomAlignLeft, tomAlignCenter, tomAlignRight, tomAlignJustify};
            p->SetAlignment(al[s.p.align & 3]);
            if (!list) p->SetIndents(s.p.first / 20.f, s.p.left / 20.f, s.p.right / 20.f);
            p->SetSpaceBefore(s.p.before / 20.f);
            p->SetSpaceAfter(s.p.after / 20.f);
            if (s.p.lineRule == 0) p->SetLineSpacing(tomLineSpaceMultiple, s.p.line / 240.f);
            else p->SetLineSpacing(s.p.lineRule == 1 ? tomLineSpaceExactly : tomLineSpaceAtLeast, s.p.line / 20.f);
            p->SetKeepWithNext(s.p.keepNext ? tomTrue : tomFalse);
            p->SetKeepTogether(s.p.keepLines ? tomTrue : tomFalse);
            p->Release();
        }
        ITextFont *f = nullptr;
        if (SUCCEEDED(r->GetFont(&f)) && f) {
            BSTR name = SysAllocString(s.c.font.c_str());
            f->SetName(name);
            SysFreeString(name);
            f->SetSize(s.c.hps / 2.f);
            f->SetBold(s.c.b ? tomTrue : tomFalse);
            f->SetItalic(s.c.i ? tomTrue : tomFalse);
            f->SetUnderline(tomNone);
            f->SetStrikeThrough(tomFalse);
            f->SetAllCaps(s.c.caps ? tomTrue : tomFalse);
            f->SetSmallCaps(s.c.smallCaps ? tomTrue : tomFalse);
            f->SetSuperscript(tomFalse);
            f->SetSubscript(tomFalse);
            f->SetForeColor(s.c.color == AUTO ? tomAutoColor : (long)cref(s.c.color));
            f->SetBackColor(tomAutoColor);
            f->SetSpacing(s.c.spacing / 20.f);
            f->Release();
        }
        r->Release();
    }
    d->Release();
    if (list) {   // changing the style id resets numbering; keep the list
        PARAFORMAT2 lp = cur;
        lp.dwMask = PFM_NUMBERING | PFM_NUMBERINGSTYLE | PFM_NUMBERINGSTART | PFM_NUMBERINGTAB | PFM_STARTINDENT | PFM_OFFSET;
        setPara(lp);
    }
    // what is typed next (at an empty paragraph) gets the style's font too
    if (cr.cpMin == cr.cpMax) {
        CHARFORMAT2W cf{};
        cf.cbSize = sizeof cf;
        cf.dwMask = CFM_FACE | CFM_SIZE | CFM_BOLD | CFM_ITALIC | CFM_COLOR | CFM_UNDERLINE | CFM_STRIKEOUT | CFM_BACKCOLOR | CFM_SPACING;
        wcsncpy(cf.szFaceName, s.c.font.c_str(), LF_FACESIZE - 1);
        cf.yHeight = s.c.hps * 10;
        cf.dwEffects = (s.c.b ? CFE_BOLD : 0) | (s.c.i ? CFE_ITALIC : 0) | (s.c.color == AUTO ? CFE_AUTOCOLOR : 0) | CFE_AUTOBACKCOLOR;
        cf.crTextColor = cref(s.c.color);
        cf.sSpacing = (SHORT)s.c.spacing;
        SendMessageW(app.re, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
    }
    frameRefresh();
}

// Word's Enter: an empty list item ends the list (returns 1: handled); Enter at the end of a
// heading continues with the style's "next" style (returns 2: insert, then apply `next`).
int enterAction(int &next) {
    CHARRANGE cr = sel();
    if (cr.cpMin != cr.cpMax) return 0;
    PARAFORMAT2 pf = getPara();
    LONG a, b;
    paraBounds(cr.cpMin, cr.cpMin, a, b);
    std::wstring para = textRange(a, b);
    while (!para.empty() && (para.back() == L'\r' || para.back() == L'\n' || para.back() == 0x0007)) para.pop_back();
    if (pf.wNumbering && para.empty() && !(pf.wEffects & PFE_TABLE)) {
        EditGroup g;
        listStyle(false);
        PARAFORMAT2 off{};
        off.dwMask = PFM_NUMBERING | PFM_STARTINDENT | PFM_OFFSET;
        setPara(off);
        // the list's last item gets the usual space after it again
        if (a > 0)
            if (ITextDocument *d = tomDoc()) {
                ITextRange *r = nullptr;
                if (SUCCEEDED(d->Range(a - 1, a - 1, &r)) && r) {
                    ITextPara *p = nullptr;
                    if (SUCCEEDED(r->GetPara(&p)) && p) { p->SetSpaceAfter(app.doc.styles[0].p.after / 20.f); p->Release(); }
                    r->Release();
                }
                d->Release();
            }
        return 1;
    }
    int style = styleAtCaret();
    next = app.doc.styles[style].next;
    if (next == style || cr.cpMin < a + (LONG)para.size()) return 0;   // only at the end of the paragraph
    return 2;
}

void handleTab(bool shift, bool &handled) {
    handled = false;
    if (caretInTable()) return;
    PARAFORMAT2 pf = getPara();
    CHARRANGE cr = sel();
    bool multi = textRange(cr.cpMin, cr.cpMax).find(L'\r') != std::wstring::npos;
    if (!pf.wNumbering && !multi) return;
    if (pf.wNumbering && !multi) {   // only at the very start of a list item
        LONG a, b;
        paraBounds(cr.cpMin, cr.cpMin, a, b);
        if (a != cr.cpMin) return;
    }
    changeIndent(shift ? -1 : 1);
    handled = true;
}

void handleBackspace(bool &handled) {
    handled = false;
    CHARRANGE cr = sel();
    if (cr.cpMin != cr.cpMax) return;
    PARAFORMAT2 pf = getPara();
    if (!pf.wNumbering) return;
    LONG a, b;
    paraBounds(cr.cpMin, cr.cpMin, a, b);
    if (a != cr.cpMin) return;
    PARAFORMAT2 off{};
    off.dwMask = PFM_NUMBERING | PFM_STARTINDENT | PFM_OFFSET;
    off.dxStartIndent = pf.dxStartIndent + pf.dxOffset;   // keep the text where it was
    setPara(off);
    handled = true;
}
static void insertRtf(const std::string &rtf) { editorStreamIn(app.re, rtf, SF_RTF | SFF_SELECTION); }

static std::string rtfEscape(const std::wstring &t) {
    std::string o;
    for (wchar_t c : t) {
        if (c == L'\\' || c == L'{' || c == L'}') { o += '\\'; o += (char)c; }
        else if (c >= 0x20 && c < 0x80) o += (char)c;
        else if (c >= 0x20) o += "\\u" + std::to_string((short)c) + "?";
    }
    return o;
}

static std::string linkRtf(const std::wstring &text, const std::wstring &url) {
    CHARFORMAT2W cf = getChar();
    std::wstring face = cf.szFaceName[0] ? cf.szFaceName : L"Calibri";
    int hps = cf.yHeight > 0 ? cf.yHeight / 10 : 22;
    std::wstring u;
    for (wchar_t c : url) {
        if (c == L'"' || c == L'\\') u += L'\\';
        u += c;
    }
    return "{\\rtf1\\ansi\\deff0{\\fonttbl{\\f0\\fnil " + rtfEscape(face) + ";}}{\\colortbl ;\\red5\\green99\\blue193;}"
           "{\\field{\\*\\fldinst{HYPERLINK \"" + rtfEscape(u) + "\"}}{\\fldrslt{\\f0\\fs" + std::to_string(hps) + "\\cf1\\ul " + rtfEscape(text) + "}}}}";
}

// "* " or "1. " at the start of a paragraph turns it into a list, as in Word.
bool autoList() {
    CHARRANGE cr = sel();
    if (cr.cpMin != cr.cpMax || cr.cpMin == 0) return false;
    PARAFORMAT2 pf = getPara();
    if (pf.wNumbering) return false;
    LONG a, b;
    paraBounds(cr.cpMin, cr.cpMin, a, b);
    std::wstring t = textRange(a, cr.cpMin);
    int kind = 0, suffix = LS_PERIOD, start = 1;
    if (t == L"*" || t == L"-") kind = L_BULLET;
    else if (t.size() >= 2 && (t.back() == L'.' || t.back() == L')')) {
        std::wstring n = t.substr(0, t.size() - 1);
        suffix = t.back() == L')' ? LS_PAREN : LS_PERIOD;
        if (!n.empty() && n.size() <= 3 && std::all_of(n.begin(), n.end(), iswdigit)) { kind = L_DECIMAL; start = _wtoi(n.c_str()); }
        else if (n.size() == 1 && n[0] >= L'a' && n[0] <= L'z' && n[0] != L'i') { kind = L_LOWERLETTER; start = n[0] - L'a' + 1; }
        else if (n.size() == 1 && n[0] >= L'A' && n[0] <= L'Z' && n[0] != L'I') { kind = L_UPPERLETTER; start = n[0] - L'A' + 1; }
    }
    if (!kind) return false;
    EditGroup g;
    setSel(a, cr.cpMin);
    SendMessageW(app.re, EM_REPLACESEL, TRUE, (LPARAM)L"");
    PARAFORMAT2 lp{};
    lp.dwMask = PFM_NUMBERING | PFM_STARTINDENT | PFM_OFFSET | PFM_NUMBERINGSTYLE | PFM_NUMBERINGSTART | PFM_NUMBERINGTAB;
    lp.wNumbering = (WORD)kind;
    lp.dxStartIndent = 360;
    lp.dxOffset = 360;
    lp.wNumberingTab = 360;
    lp.wNumberingStyle = kind == L_BULLET ? 0 : (WORD)(numberingStyle(suffix) | PFNS_NEWNUMBER);
    lp.wNumberingStart = (WORD)start;
    listStyle(true);
    setPara(lp);
    return true;
}

// A web address typed into the text becomes a hyperlink when the word is finished.
bool autoLink() {
    CHARRANGE cr = sel();
    if (cr.cpMin != cr.cpMax) return false;
    LONG from = std::max(0L, cr.cpMin - 300);
    std::wstring t = textRange(from, cr.cpMin);
    size_t s = t.find_last_of(L" \t\r\n\v\x00A0(");
    std::wstring w = s == std::wstring::npos ? t : t.substr(s + 1);
    while (!w.empty() && wcschr(L".,;:!?)\"'", w.back())) w.pop_back();
    std::wstring lw = w;
    for (auto &c : lw) c = (wchar_t)towlower(c);
    bool url = lw.rfind(L"http://", 0) == 0 || lw.rfind(L"https://", 0) == 0 || (lw.rfind(L"www.", 0) == 0 && lw.size() > 6);
    if (!url || w.size() < 8) return false;
    LONG a = from + (LONG)(s == std::wstring::npos ? 0 : s + 1);
    // already a link?
    CHARFORMAT2W cf{};
    cf.cbSize = sizeof cf;
    setSel(a, a + 1);
    SendMessageW(app.re, EM_GETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
    if ((cf.dwMask & CFM_LINK) && (cf.dwEffects & CFE_LINK)) { setSel(cr.cpMin, cr.cpMin); return false; }
    EditGroup g;
    setSel(a, a + (LONG)w.size());
    insertRtf(linkRtf(w, lw.rfind(L"www.", 0) == 0 ? L"http://" + w : w));
    LONG trail = cr.cpMin - a - (LONG)w.size();   // punctuation typed after the address
    CHARRANGE now = sel();
    setSel(now.cpMax + trail, now.cpMax + trail);
    // continue typing without the link formatting
    CHARFORMAT2W plain{};
    plain.cbSize = sizeof plain;
    plain.dwMask = CFM_UNDERLINE | CFM_UNDERLINETYPE | CFM_COLOR | CFM_LINK;
    plain.dwEffects = CFE_AUTOCOLOR;
    plain.bUnderlineType = CFU_UNDERLINENONE;
    SendMessageW(app.re, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&plain);
    return false;
}

// ======================= inserting =======================
void insertPageBreak() { insertRtf("{\\rtf1\\ansi \\page }"); }

void insertDate() {
    wchar_t b[80] = L"";
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_LONGDATE, nullptr, nullptr, b, 80, nullptr);
    SendMessageW(app.re, EM_REPLACESEL, TRUE, (LPARAM)b);
}

static std::string pictRtf(const Image &im) {
    Doc d;
    d.styles = app.doc.styles;
    d.images.push_back(im);
    CHARFORMAT2W cf = getChar();
    Block b;
    b.para.p = d.styles[0].p;
    Run r;
    r.image = 0;
    r.f = d.styles[0].c;
    if (cf.szFaceName[0]) r.f.font = cf.szFaceName;
    b.para.runs.push_back(r);
    d.blocks.push_back(b);
    editorPrepareImages(d);
    std::string rtf = docToRtf(d);
    // keep only the picture group, not the paragraph around it
    size_t p = rtf.find("{\\pict");
    size_t e = rtf.rfind('}', rtf.find("\\par", p));
    return "{\\rtf1\\ansi " + rtf.substr(p, e - p + 1) + "}";
}

static bool imageFromBytes(const std::string &bytes, Image &im) {
    int w = 0, h = 0;
    if (bytes.size() > 8 && !memcmp(bytes.data(), "\x89PNG", 4)) { im.data = bytes; im.ext = "png"; imageSize(bytes, w, h); }
    else if (bytes.size() > 3 && !memcmp(bytes.data(), "\xFF\xD8\xFF", 3)) { im.data = bytes; im.ext = "jpeg"; imageSize(bytes, w, h); }
    else if (toPng(bytes, im.data, w, h)) im.ext = "png";
    else return false;
    if (w <= 0 || h <= 0) return false;
    // 96 dpi, scaled down to the text width like Word
    int maxW = app.doc.sect.w - app.doc.sect.left - app.doc.sect.right;
    im.cx = w * 15;
    im.cy = h * 15;
    if (im.cx > maxW) {
        im.cy = (int)((long long)im.cy * maxW / im.cx);
        im.cx = maxW;
    }
    return true;
}

void insertPicture() {
    wchar_t file[MAX_PATH] = L"";
    OPENFILENAMEW of{sizeof of};
    of.hwndOwner = app.frame;
    of.lpstrFilter = L"Pictures (*.png;*.jpg;*.jpeg;*.gif;*.bmp;*.tif;*.tiff;*.ico)\0*.png;*.jpg;*.jpeg;*.gif;*.bmp;*.tif;*.tiff;*.ico\0All Files (*.*)\0*.*\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!GetOpenFileNameW(&of)) return;
    std::string bytes;
    Image im;
    if (!readFile(file, bytes) || !imageFromBytes(bytes, im)) { message(L"Skrivark can't read that picture.", MB_ICONWARNING); return; }
    insertRtf(pictRtf(im));
}

void pasteSpecial(bool textOnly) {
    if (textOnly) { SendMessageW(app.re, EM_PASTESPECIAL, CF_UNICODETEXT, 0); return; }
    // A bare bitmap (a screenshot) becomes a PNG picture; everything else RichEdit pastes itself.
    static UINT rtfFmt = RegisterClipboardFormatW(L"Rich Text Format");
    if (!IsClipboardFormatAvailable(rtfFmt) && !IsClipboardFormatAvailable(CF_UNICODETEXT) && IsClipboardFormatAvailable(CF_DIB) && OpenClipboard(app.frame)) {
        std::string dib;
        if (HGLOBAL h = GetClipboardData(CF_DIB)) {
            if (void *p = GlobalLock(h)) {
                dib.assign((const char *)p, GlobalSize(h));
                GlobalUnlock(h);
            }
        }
        CloseClipboard();
        Image im;
        int w = 0, hgt = 0;
        if (!dib.empty() && dibToPng(dib, im.data, w, hgt)) {
            im.ext = "png";
            imageFromBytes(im.data, im);
            insertRtf(pictRtf(im));
            return;
        }
    }
    SendMessageW(app.re, WM_PASTE, 0, 0);
}

void insertLink(const std::wstring &text, const std::wstring &url) {
    if (url.empty()) return;
    std::wstring u = url;
    std::wstring lu = u;
    for (auto &c : lu) c = (wchar_t)towlower(c);
    if (lu.find(L"://") == std::wstring::npos && lu.rfind(L"mailto:", 0) != 0) u = (lu.find(L'@') != std::wstring::npos && lu.find(L'/') == std::wstring::npos ? L"mailto:" : L"http://") + u;
    insertRtf(linkRtf(text.empty() ? url : text, u));
}

// ======================= tables =======================
bool caretInTable() {
    PARAFORMAT2 pf = getPara();
    return (pf.wEffects & PFE_TABLE) != 0;
}

void insertTable(int rows, int cols) {
    rows = std::clamp(rows, 1, 200);
    cols = std::clamp(cols, 1, 63);
    Doc d;
    d.styles = app.doc.styles;
    Block t;
    t.isTable = true;
    int width = app.doc.sect.w - app.doc.sect.left - app.doc.sect.right;
    CHARFORMAT2W cf = getChar();
    for (int r = 0; r < rows; r++) {
        Row row;
        for (int c = 0; c < cols; c++) {
            Cell cell;
            cell.right = width * (c + 1) / cols;
            for (auto &b : cell.border) b = Border{4, AUTO};
            Para p;
            p.p = d.styles[0].p;
            p.p.after = 0;
            p.p.line = 240;
            p.mark = d.styles[0].c;
            if (cf.szFaceName[0]) p.mark.font = cf.szFaceName;
            cell.paras.push_back(p);
            row.cells.push_back(cell);
        }
        t.rows.push_back(row);
    }
    d.blocks.push_back(t);
    CHARRANGE cr = sel();
    // a table needs its own paragraph: start one if the caret is inside text
    LONG a = cr.cpMin;
    std::wstring before = textRange(std::max(0L, a - 1), a);
    EditGroup g;
    if (a > 0 && !before.empty() && before[0] != L'\r') {
        SendMessageW(app.re, EM_REPLACESEL, TRUE, (LPARAM)L"\r");
        a++;
    }
    insertRtf(docToRtf(d));
    setSel(a + 2, a + 2);   // into the first cell (after the row-start delimiter)
}

// Locates the table around the caret in the raw text: returns its range and the caret's row/column.
static bool tableAt(LONG cp, LONG &start, LONG &end, int &row, int &col, int &tableIndex) {
    std::wstring t = editorText(app.re);
    if (cp > (LONG)t.size()) return false;
    // rows: FFF9 \r ... FFFB \r ; tables are runs of adjacent rows
    std::vector<std::pair<LONG, LONG>> rows;   // [start, end) of each row
    int depth = 0;
    LONG rs = -1;
    for (LONG i = 0; i < (LONG)t.size(); i++) {
        if (t[i] == 0xFFF9) { if (depth++ == 0) rs = i; }
        else if (t[i] == 0xFFFB && depth > 0 && --depth == 0) {
            LONG e = i + 1;
            if (e < (LONG)t.size() && t[e] == L'\r') e++;
            rows.push_back({rs, e});
        }
    }
    tableIndex = -1;
    for (size_t k = 0; k < rows.size(); k++) {
        if (k == 0 || rows[k].first != rows[k - 1].second) tableIndex++;
        if (cp >= rows[k].first && cp < rows[k].second) {
            size_t a = k, b = k;
            while (a > 0 && rows[a - 1].second == rows[a].first) a--;
            while (b + 1 < rows.size() && rows[b].second == rows[b + 1].first) b++;
            start = rows[a].first;
            end = rows[b].second;
            row = (int)(k - a);
            col = 0;
            for (LONG i = rows[k].first; i < cp; i++)
                if (t[i] == 0x0007) col++;
            return true;
        }
    }
    return false;
}

void tableCommand(int cmd) {
    CHARRANGE cr = sel();
    LONG start, end;
    int row, col, ti;
    if (!tableAt(cr.cpMin, start, end, row, col, ti)) return;
    Doc d;
    d.styles = app.doc.styles;
    editorGetDoc(app.re, d);
    Block *tb = nullptr;
    int k = -1;
    for (auto &b : d.blocks)
        if (b.isTable && ++k == ti) { tb = &b; break; }
    if (!tb || row >= (int)tb->rows.size()) return;
    EditGroup g;
    setSel(start, end);
    if (cmd == CM_TBL_DELTABLE || (cmd == CM_TBL_DELROW && tb->rows.size() == 1)) {
        SendMessageW(app.re, EM_REPLACESEL, TRUE, (LPARAM)L"");
        return;
    }
    auto blankCell = [&](const Cell &like, int right) {
        Cell c = like;
        c.right = right;
        c.vmerge = 0;
        Para p = like.paras.empty() ? Para() : like.paras[0];
        p.runs.clear();
        c.paras.assign(1, p);
        return c;
    };
    std::vector<Row> &rows = tb->rows;
    int newRow = row, newCol = col;
    switch (cmd) {
    case CM_TBL_ROWABOVE: case CM_TBL_ROWBELOW: {
        Row r = rows[row];
        for (auto &c : r.cells) c = blankCell(c, c.right);
        int at = cmd == CM_TBL_ROWABOVE ? row : row + 1;
        rows.insert(rows.begin() + at, r);
        newRow = at;
        newCol = 0;
        break;
    }
    case CM_TBL_DELROW:
        rows.erase(rows.begin() + row);
        newRow = std::min(row, (int)rows.size() - 1);
        newCol = 0;
        break;
    case CM_TBL_COLLEFT: case CM_TBL_COLRIGHT: case CM_TBL_DELCOL:
        for (auto &r : rows) {
            int c = std::min(col, (int)r.cells.size() - 1);
            std::vector<int> widths;
            int x = r.left;
            for (auto &cell : r.cells) { widths.push_back(cell.right - x); x = cell.right; }
            int total = x - r.left;
            std::vector<Cell> cells = r.cells;
            if (cmd == CM_TBL_DELCOL) {
                if (cells.size() <= 1) continue;
                cells.erase(cells.begin() + c);
                widths.erase(widths.begin() + c);
            } else {
                int at = cmd == CM_TBL_COLLEFT ? c : c + 1;
                cells.insert(cells.begin() + at, blankCell(cells[c], 0));
                widths.insert(widths.begin() + at, widths[c]);
                // keep the table as wide as it was
                int sum = 0;
                for (int w : widths) sum += w;
                for (auto &w : widths) w = (int)((long long)w * total / std::max(1, sum));
            }
            int pos = r.left;
            for (size_t i = 0; i < cells.size(); i++) { pos += widths[i]; cells[i].right = pos; }
            r.cells = std::move(cells);
        }
        newCol = cmd == CM_TBL_COLRIGHT ? col + 1 : cmd == CM_TBL_DELCOL ? std::max(0, col - 1) : col;
        break;
    }
    Doc one;
    one.styles = d.styles;
    one.images = d.images;
    one.blocks.push_back(*tb);
    editorPrepareImages(one);
    insertRtf(docToRtf(one));
    // put the caret into the cell that was worked on
    std::wstring t = editorText(app.re);
    LONG pos = start;
    int rr = 0, cc = 0;
    for (LONG i = start; i < (LONG)t.size(); i++) {
        if (t[i] == 0xFFF9 && rr == newRow && newCol == 0) { pos = i + 2; break; }
        if (t[i] == 0x0007) {
            cc++;
            if (rr == newRow && cc == newCol) { pos = i + 1; break; }
        }
        if (t[i] == 0xFFFB) { rr++; cc = 0; }
    }
    setSel(pos, pos);
}

// ======================= find & replace =======================
HWND findDlg = nullptr;
static FINDREPLACEW fr;
static wchar_t findWhat[256], replaceWith[256];

void showFind(bool replace) {
    if (findDlg) DestroyWindow(findDlg);
    CHARRANGE cr = sel();
    if (cr.cpMax > cr.cpMin && cr.cpMax - cr.cpMin < 255) {
        std::wstring s = textRange(cr.cpMin, cr.cpMax);
        if (s.find(L'\r') == std::wstring::npos) wcsncpy(findWhat, s.c_str(), 255);
    }
    fr = FINDREPLACEW{sizeof fr};
    fr.hwndOwner = app.frame;
    fr.lpstrFindWhat = findWhat;
    fr.wFindWhatLen = 256;
    fr.lpstrReplaceWith = replaceWith;
    fr.wReplaceWithLen = 256;
    fr.Flags = FR_DOWN;
    findDlg = replace ? ReplaceTextW(&fr) : FindTextW(&fr);
}

static bool findFrom(LONG from, bool down, bool wrap) {
    if (!findWhat[0]) return false;
    FINDTEXTEXW ft{};
    ft.lpstrText = findWhat;
    DWORD flags = (down ? FR_DOWN : 0) | (fr.Flags & (FR_MATCHCASE | FR_WHOLEWORD));
    ft.chrg = down ? CHARRANGE{from, -1} : CHARRANGE{from, 0};
    LONG at = (LONG)SendMessageW(app.re, EM_FINDTEXTEXW, flags, (LPARAM)&ft);
    if (at < 0 && wrap) {
        ft.chrg = down ? CHARRANGE{0, -1} : CHARRANGE{textLength(), 0};
        at = (LONG)SendMessageW(app.re, EM_FINDTEXTEXW, flags, (LPARAM)&ft);
    }
    if (at < 0) return false;
    setSel(ft.chrgText.cpMin, ft.chrgText.cpMax);
    SendMessageW(app.re, EM_SCROLLCARET, 0, 0);
    return true;
}

void findNext() {
    if (!findWhat[0]) { showFind(false); return; }
    CHARRANGE cr = sel();
    bool down = (fr.Flags & FR_DOWN) || !fr.lStructSize;
    if (!findFrom(down ? cr.cpMax : cr.cpMin, down, true)) {
        std::wstring m = L"Skrivark can't find \"" + std::wstring(findWhat) + L"\".";
        message(m.c_str());
    }
}

void handleFindMessage(LPARAM lp) {
    FINDREPLACEW *f = (FINDREPLACEW *)lp;
    if (f->Flags & FR_DIALOGTERM) { findDlg = nullptr; return; }
    if (f->Flags & FR_FINDNEXT) { findNext(); return; }
    if (f->Flags & FR_REPLACE) {
        CHARRANGE cr = sel();
        std::wstring s = textRange(cr.cpMin, cr.cpMax);
        bool match = (f->Flags & FR_MATCHCASE) ? s == findWhat : _wcsicmp(s.c_str(), findWhat) == 0;
        if (match && !s.empty()) SendMessageW(app.re, EM_REPLACESEL, TRUE, (LPARAM)replaceWith);
        findNext();
        return;
    }
    if (f->Flags & FR_REPLACEALL) {
        int n = 0;
        {
            EditGroup g;
            SendMessageW(app.re, WM_SETREDRAW, FALSE, 0);
            LONG pos = 0;
            LONG rl = (LONG)wcslen(replaceWith);
            while (true) {
                FINDTEXTEXW ft{};
                ft.lpstrText = findWhat;
                ft.chrg = {pos, -1};
                LONG at = (LONG)SendMessageW(app.re, EM_FINDTEXTEXW, FR_DOWN | (f->Flags & (FR_MATCHCASE | FR_WHOLEWORD)), (LPARAM)&ft);
                if (at < 0 || !findWhat[0]) break;
                setSel(ft.chrgText.cpMin, ft.chrgText.cpMax);
                SendMessageW(app.re, EM_REPLACESEL, TRUE, (LPARAM)replaceWith);
                pos = ft.chrgText.cpMin + rl;
                n++;
            }
            SendMessageW(app.re, WM_SETREDRAW, TRUE, 0);
            InvalidateRect(app.re, nullptr, TRUE);
        }
        std::wstring m = n ? L"All done. Skrivark made " + std::to_wstring(n) + (n == 1 ? L" replacement." : L" replacements.") : L"Skrivark can't find \"" + std::wstring(findWhat) + L"\".";
        message(m.c_str());
    }
}

// ======================= printing & page setup =======================
static void prepareDevMode(HGLOBAL &devMode) {
    PRINTDLGW pd{sizeof pd};
    pd.Flags = PD_RETURNDEFAULT;
    if (!PrintDlgW(&pd)) return;
    if (pd.hDevNames) GlobalFree(pd.hDevNames);
    devMode = pd.hDevMode;
    if (DEVMODEW *dm = (DEVMODEW *)GlobalLock(devMode)) {
        const Section &s = app.doc.sect;
        int sw = std::min(s.w, s.h), sh = std::max(s.w, s.h);
        dm->dmOrientation = s.landscape || s.w > s.h ? DMORIENT_LANDSCAPE : DMORIENT_PORTRAIT;
        dm->dmFields |= DM_ORIENTATION;
        if (std::abs(sw - 11906) < 30 && std::abs(sh - 16838) < 30) { dm->dmPaperSize = DMPAPER_A4; dm->dmFields |= DM_PAPERSIZE; }
        else if (std::abs(sw - 12240) < 30 && std::abs(sh - 15840) < 30) { dm->dmPaperSize = DMPAPER_LETTER; dm->dmFields |= DM_PAPERSIZE; }
        GlobalUnlock(devMode);
    }
}

void printDocument() {
    HGLOBAL dm = nullptr;
    prepareDevMode(dm);
    PRINTDLGW pd{sizeof pd};
    pd.hwndOwner = app.frame;
    pd.hDevMode = dm;
    pd.Flags = PD_RETURNDC | PD_NOSELECTION | PD_NOPAGENUMS | PD_USEDEVMODECOPIESANDCOLLATE;
    if (!PrintDlgW(&pd)) {
        if (pd.hDevMode) GlobalFree(pd.hDevMode);
        return;
    }
    HDC dc = pd.hDC;
    int dpiX = GetDeviceCaps(dc, LOGPIXELSX), dpiY = GetDeviceCaps(dc, LOGPIXELSY);
    int physW = GetDeviceCaps(dc, PHYSICALWIDTH), physH = GetDeviceCaps(dc, PHYSICALHEIGHT);
    int offX = GetDeviceCaps(dc, PHYSICALOFFSETX), offY = GetDeviceCaps(dc, PHYSICALOFFSETY);
    auto tx = [&](int px) { return MulDiv(px, 1440, dpiX); };
    auto ty = [&](int px) { return MulDiv(px, 1440, dpiY); };
    const Section &s = app.doc.sect;
    FORMATRANGE f{};
    f.hdc = f.hdcTarget = dc;
    f.rcPage = {0, 0, tx(physW), ty(physH)};
    f.rc = {s.left - tx(offX), s.top - ty(offY), tx(physW) - s.right - tx(offX), ty(physH) - s.bottom - ty(offY)};
    std::wstring name = docTitle();
    DOCINFOW di{sizeof di};
    di.lpszDocName = name.c_str();
    SetCursor(LoadCursor(nullptr, IDC_WAIT));
    if (StartDocW(dc, &di) > 0) {
        LONG len = textLength(), cp = 0;
        f.chrg = {0, -1};
        while (cp < len) {
            StartPage(dc);
            f.chrg.cpMin = cp;
            LONG next = (LONG)SendMessageW(app.re, EM_FORMATRANGE, TRUE, (LPARAM)&f);
            EndPage(dc);
            if (next <= cp) break;
            cp = next;
        }
        EndDoc(dc);
    }
    SendMessageW(app.re, EM_FORMATRANGE, FALSE, 0);
    DeleteDC(dc);
    if (pd.hDevMode) GlobalFree(pd.hDevMode);
    if (pd.hDevNames) GlobalFree(pd.hDevNames);
}

void pageSetup() {
    bool metric = true;
    {
        wchar_t m[4] = L"0";
        GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_IMEASURE, m, 4);
        metric = m[0] == L'0';
    }
    // twips <-> dialog units (hundredths of a mm, or thousandths of an inch)
    auto toU = [&](int tw) { return metric ? (int)std::lround(tw * 2540.0 / 1440) : (int)std::lround(tw * 1000.0 / 1440); };
    auto fromU = [&](int u) { return metric ? (int)std::lround(u * 1440.0 / 2540) : (int)std::lround(u * 1440.0 / 1000); };
    Section &s = app.doc.sect;
    HGLOBAL dm = nullptr;
    prepareDevMode(dm);
    PAGESETUPDLGW ps{sizeof ps};
    ps.hwndOwner = app.frame;
    ps.hDevMode = dm;
    ps.Flags = PSD_MARGINS | (metric ? PSD_INHUNDREDTHSOFMILLIMETERS : PSD_INTHOUSANDTHSOFINCHES);
    ps.rtMargin = {toU(s.left), toU(s.top), toU(s.right), toU(s.bottom)};
    ps.ptPaperSize = {toU(s.w), toU(s.h)};
    if (!PageSetupDlgW(&ps)) {
        if (ps.hDevMode) GlobalFree(ps.hDevMode);
        if (CommDlgExtendedError() == PDERR_NODEFAULTPRN) message(L"Page setup needs a printer. Add one in Windows Settings (Microsoft Print to PDF is enough).", MB_ICONWARNING);
        return;
    }
    s.w = fromU(ps.ptPaperSize.x);
    s.h = fromU(ps.ptPaperSize.y);
    s.landscape = s.w > s.h;
    s.left = fromU(ps.rtMargin.left);
    s.top = fromU(ps.rtMargin.top);
    s.right = fromU(ps.rtMargin.right);
    s.bottom = fromU(ps.rtMargin.bottom);
    if (ps.hDevMode) GlobalFree(ps.hDevMode);
    if (ps.hDevNames) GlobalFree(ps.hDevNames);
    SendMessageW(app.re, EM_SETMODIFY, TRUE, 0);
    frameLayout();
    scheduleStats();
    frameRefresh();
}

// ======================= statistics =======================
static int countWords(const std::wstring &t) {
    int n = 0;
    bool in = false;
    for (wchar_t c : t) {
        bool space = iswspace(c) || c == 0xFFF9 || c == 0xFFFB || c == 0x0007 || c == 0xFFFC || c == 0x00A0;
        if (!space && !in) n++;
        in = !space;
    }
    return n;
}

void computeStats() {
    std::wstring t = editorText(app.re);
    app.words = countWords(t);
    CHARRANGE cr = sel();
    app.selWords = cr.cpMax > cr.cpMin ? countWords(t.substr(cr.cpMin, std::min((size_t)(cr.cpMax - cr.cpMin), t.size() - std::min(t.size(), (size_t)cr.cpMin)))) : -1;
    // pages: lay the text out on the page size, as printing would
    app.pages = 1;
    app.page1 = 1;
    if (t.size() < 3000000) {
        HDC dc = GetDC(nullptr);
        const Section &s = app.doc.sect;
        FORMATRANGE f{};
        f.hdc = f.hdcTarget = dc;
        f.rcPage = {0, 0, s.w, s.h};
        f.rc = {s.left, s.top, s.w - s.right, s.h - s.bottom};
        LONG len = (LONG)t.size(), cp = 0;
        int page = 0;
        while (cp < len) {
            f.chrg = {cp, -1};
            LONG next = (LONG)SendMessageW(app.re, EM_FORMATRANGE, FALSE, (LPARAM)&f);
            page++;
            if (cr.cpMin >= cp && cr.cpMin < next) app.page1 = page;
            if (next <= cp) break;
            cp = next;
        }
        if (cr.cpMin >= len) app.page1 = std::max(1, page);
        app.pages = std::max(1, page);
        SendMessageW(app.re, EM_FORMATRANGE, FALSE, 0);
        ReleaseDC(nullptr, dc);
    }
    app.statsDirty = false;
}

void wordCountDialog() {
    computeStats();
    std::wstring t = editorText(app.re);
    long chars = 0, noSpace = 0, paras = 0;
    bool inPara = false;
    for (wchar_t c : t) {
        if (c == 0xFFF9 || c == 0xFFFB || c == 0xFFFC) continue;
        if (c == L'\r' || c == 0x0007) { if (inPara) paras++; inPara = false; continue; }
        chars++;
        if (!iswspace(c)) { noSpace++; inPara = true; }
    }
    if (inPara) paras++;
    wchar_t b[400];
    swprintf(b, 400, L"Pages\t\t\t%d\nWords\t\t\t%d\nCharacters (no spaces)\t%ld\nCharacters (with spaces)\t%ld\nParagraphs\t\t%ld", app.pages, app.words, noSpace, chars, paras);
    MessageBoxW(app.frame, b, L"Word Count", MB_OK);
}
