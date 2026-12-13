// Self-test for the large-file engine: piece table, undo, line index, decoders, search, replace-all, save.
#include "doc.h"
#include <cstdio>
#include <random>

static int fails = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL doctest line %d: %s\n", __LINE__, #c); } } while (0)

static std::wstring g_dir;

static std::wstring writeFile(const wchar_t* name, const std::string& bytes) {
    std::wstring p = g_dir + name;
    HANDLE f = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD put = 0;
    WriteFile(f, bytes.data(), static_cast<DWORD>(bytes.size()), &put, nullptr);
    CloseHandle(f);
    return p;
}

static std::string readFile(const std::wstring& p) {
    HANDLE f = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    LARGE_INTEGER size{};
    GetFileSizeEx(f, &size);
    std::string s(static_cast<size_t>(size.QuadPart), '\0');
    DWORD got = 0;
    if (!s.empty()) ReadFile(f, s.data(), static_cast<DWORD>(s.size()), &got, nullptr);
    CloseHandle(f);
    return s;
}

static void waitLines(const Doc& d) {
    for (int i = 0; i < 2000 && !d.linesReady(); i++) Sleep(5);
}

static std::vector<uint16_t> units(const Doc& d) {
    std::vector<uint16_t> u(static_cast<size_t>(d.length()));
    if (!u.empty()) d.read(0, d.length(), u.data());
    return u;
}

// brute-force line starts of a unit sequence
static std::vector<Pos> lineStarts(const std::vector<uint16_t>& u) {
    std::vector<Pos> s{0};
    for (size_t q = 1; q <= u.size(); q++) {
        uint16_t c = u[q - 1];
        if (c == '\n' || (c == '\r' && (q == u.size() || u[q] != '\n'))) s.push_back(static_cast<Pos>(q));
    }
    return s;
}

static void checkLines(const Doc& d, const std::vector<uint16_t>& u, std::mt19937& rng) {
    waitLines(d);
    CHECK(d.linesReady());
    std::vector<Pos> s = lineStarts(u);
    for (int k = 0; k < 40; k++) {
        Pos line = static_cast<Pos>(rng() % (s.size() + 1));
        CHECK(d.lineStartOf(line) == (line < static_cast<Pos>(s.size()) ? s[static_cast<size_t>(line)] : -1));
        Pos p = u.empty() ? 0 : static_cast<Pos>(rng() % (u.size() + 1));
        Pos expect = static_cast<Pos>(std::upper_bound(s.begin(), s.end(), p) - s.begin()) - 1;
        CHECK(d.lineOf(p) == expect);
    }
    CHECK(d.lineOf(d.length()) == static_cast<Pos>(s.size()) - 1);
}

static std::wstring randomText(std::mt19937& rng, int n) {
    static const wchar_t* parts[] = {L"a", L"b", L"word", L" ", L"\r\n", L"\n", L"\r", L"\x00E5", L"\x20AC", L"\xD83D\xDE00", L"\t", L"Z"};
    std::wstring s;
    for (int i = 0; i < n; i++) s += parts[rng() % 12];
    return s;
}

// random edits, undo and redo against a model of the units
static void fuzz(Doc& d, std::mt19937& rng, int rounds) {
    std::vector<uint16_t> model = units(d);
    std::vector<std::vector<uint16_t>> undoModels, redoModels;
    for (int i = 0; i < rounds; i++) {
        int op = static_cast<int>(rng() % 10);
        if (op < 6) {
            Pos a = d.alignBack(model.empty() ? 0 : static_cast<Pos>(rng() % (model.size() + 1)));
            Pos b = a;
            for (int k = static_cast<int>(rng() % 4); k > 0; k--) b = d.nextChar(b);
            std::wstring s = (rng() % 3) ? randomText(rng, static_cast<int>(rng() % 5)) : std::wstring();
            if (a == b && s.empty()) continue;
            undoModels.push_back(model);
            redoModels.clear();
            std::vector<uint16_t> enc = d.encode(s);
            model.erase(model.begin() + a, model.begin() + b);
            model.insert(model.begin() + a, enc.begin(), enc.end());
            d.replace(a, b, s, (rng() % 2) == 0);
            // every step stays its own here; merging is covered by the edit test
            d.breakMerge();
        } else if (op < 8 && !undoModels.empty()) {  // only this run's own history
            Pos a, b;
            d.undo(a, b);
            redoModels.push_back(model);
            model = undoModels.back();
            undoModels.pop_back();
        } else if (!redoModels.empty()) {
            Pos a, b;
            d.redo(a, b);
            undoModels.push_back(model);
            model = redoModels.back();
            redoModels.pop_back();
        }
        CHECK(units(d) == model);
        if (fails > 20) return;
    }
    checkLines(d, model, rng);
}

int docTests() {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    g_dir = std::wstring(tmp) + L"anteckna-test-" + std::to_wstring(GetCurrentProcessId()) + L"\\";
    CreateDirectoryW(g_dir.c_str(), nullptr);
    std::mt19937 rng(12345);

    // UTF-8 decoding with a position map, invalid bytes become U+FFFD one byte at a time
    {
        uint16_t u[] = {'a', 0xC3, 0xA5, 0xF0, 0x9F, 0x98, 0x80, 0xE0, 0x80, 0x80, 0xFF, 'z'};
        std::vector<Pos> map;
        std::wstring s = utf8Decode(u, 12, 100, &map);
        CHECK(s == L"a\x00E5\xD83D\xDE00\xFFFD\xFFFD\xFFFD\xFFFDz");
        CHECK(map.size() == s.size() + 1);
        CHECK(map[0] == 100 && map[1] == 101 && map[2] == 103 && map[3] == 103 && map[4] == 107 && map[8] == 111 && map[9] == 112);
    }

    // opening every encoding: detection, decoding, line endings
    {
        struct Case { const wchar_t* name; std::string bytes; Enc enc; Eol eol; std::wstring text; };
        Case cases[] = {
            {L"u8.txt", "h\xC3\xA5j\r\nrad 2\r\n", Enc::Utf8, Eol::Crlf, L"h\x00E5j\r\nrad 2\r\n"},
            {L"u8bom.txt", "\xEF\xBB\xBFx\ny", Enc::Utf8Bom, Eol::Lf, L"x\ny"},
            {L"le.txt", std::string("\xFF\xFEh\0\r\0", 6), Enc::Utf16Le, Eol::Cr, L"h\r"},
            {L"be.txt", std::string("\xFE\xFF\0h\0\n", 6), Enc::Utf16Be, Eol::Lf, L"h\n"},
            {L"lenobom.txt", std::string("h\0e\0j\0", 6), Enc::Utf16Le, Eol::Crlf, L"hej"},
            {L"ansi.txt", "caf\xE9\r\n\x80", Enc::Ansi, Eol::Crlf, L"caf\x00E9\r\n\x20AC"},
        };
        for (Case& c : cases) {
            Doc d;
            std::wstring err;
            CHECK(d.open(writeFile(c.name, c.bytes), err));
            CHECK(d.encoding() == c.enc);
            CHECK(d.eol() == c.eol);
            CHECK(d.text(0, d.length()) == c.text);
            // unchanged save is byte-exact
            bool lossy;
            std::wstring out = g_dir + L"out-" + c.name;
            CHECK(d.save(out, c.enc, c.eol, false, lossy, err));
            CHECK(readFile(out) == (c.enc == Enc::Utf16Le && c.bytes[0] != '\xFF' ? "\xFF\xFE" + c.bytes : c.bytes));
            // converted saves match the RichEdit path's encoder
            for (int e = 0; e < 5; e++)
                for (int l = 0; l < 3; l++) {
                    CHECK(d.save(out, static_cast<Enc>(e), static_cast<Eol>(l), true, lossy, err));
                    std::string want = encodeFile(toEditorForm(c.text), static_cast<Enc>(e), static_cast<Eol>(l));
                    CHECK(readFile(out) == want);
                }
        }
    }

    // edits, merging and undo
    {
        Doc d;
        std::wstring err;
        CHECK(d.open(writeFile(L"edit.txt", "hello world"), err));
        d.replace(5, 5, L",", true);
        d.replace(6, 6, L" dear", true);  // typing continues: one undo step
        CHECK(d.text(0, d.length()) == L"hello, dear world");
        CHECK(d.modified());
        Pos a, b;
        CHECK(d.undo(a, b) && a == 5 && b == 5);
        CHECK(d.text(0, d.length()) == L"hello world");
        CHECK(!d.modified() && !d.canUndo());
        CHECK(d.redo(a, b) && d.text(0, d.length()) == L"hello, dear world");
        d.breakMerge();
        d.replace(16, 17, L"", true);  // backspace twice: one step
        d.replace(15, 16, L"", true);
        CHECK(d.text(0, d.length()) == L"hello, dear wor");
        d.undo(a, b);
        CHECK(d.text(0, d.length()) == L"hello, dear world" && a == 15 && b == 17);
        d.setSaved();
        CHECK(!d.modified());
        d.replace(0, 0, L"\xD83D\xDE00", false);
        CHECK(d.nextChar(0) == 4 && d.prevChar(4) == 0 && d.alignBack(2) == 0);
    }

    // navigation over CRLF and surrogates in a wide document
    {
        Doc d;
        std::wstring err;
        CHECK(d.open(writeFile(L"nav.txt", std::string("\xFF\xFE" "a\0\r\0\n\0=\xD8\0\xDE" "b\0", 14)), err));
        CHECK(d.wide() && d.length() == 6);
        CHECK(d.nextChar(1) == 3 && d.prevChar(3) == 1 && d.alignBack(2) == 1);
        CHECK(d.nextChar(3) == 5 && d.prevChar(5) == 3 && d.alignBack(4) == 3);
        CHECK(d.lineStart(5) == 3 && d.lineEnd(0) == 1 && d.breakLen(1) == 2);
    }

    // a multi-megabyte file: line index across checkpoints, search across windows, replace-all, fuzzing
    {
        std::string big;
        const char* breaks[] = {"\r\n", "\n", "\r"};
        for (int i = 0; big.size() < (3u << 20); i++) {
            big += "rad " + std::to_string(i) + " h\xC3\xA5lla v\xC3\xA4rlden";
            if (i % 97 == 0) big += " NEEDLE";
            if (i % 1000 == 0) big += std::string(70000, 'x');  // long lines span checkpoints
            big += breaks[i % 3];
        }
        big += "slut";
        Doc d;
        std::wstring err;
        CHECK(d.open(writeFile(L"big.txt", big), err));
        std::vector<uint16_t> u = units(d);
        checkLines(d, u, rng);

        // search agrees with a brute-force scan of the decoded text
        std::wstring all = d.text(0, d.length());
        std::vector<Pos> map;
        d.text(0, d.length(), &map);
        FindOpts o;
        o.needle = L"needle";
        Pos a, b, count = 0;
        for (size_t s = 0; (s = all.find(L"NEEDLE", s)) != std::wstring::npos; s++) count++;
        CHECK(d.find(o, 0, d.length(), false, a, b) && a == map[all.find(L"NEEDLE")] && b - a == 6);
        CHECK(d.find(o, 0, d.length(), true, a, b) && a == map[all.rfind(L"NEEDLE")]);
        o.matchCase = true;
        CHECK(!d.find(o, 0, d.length(), false, a, b));
        o.matchCase = false;
        o.needle = L"h\x00E5lla v\x00E4rlden";
        Pos mid = (2 << 20) + 5;
        size_t idx = all.find(o.needle, std::lower_bound(map.begin(), map.end(), mid) - map.begin());
        CHECK(d.find(o, mid, d.length(), false, a, b) && a == map[idx]);
        o.needle = L"rad 1";
        o.wholeWord = true;
        CHECK(d.find(o, 0, d.length(), false, a, b) && d.text(a, b + 2) == L"rad 1 h");

        // replace-all equals a brute-force replacement, is one undo step, and the line index follows
        o.needle = L"needle";
        o.wholeWord = false;
        Pos n = d.replaceAll(o, L"n\x00E5l");
        CHECK(n == count);
        std::wstring expect = all;
        for (size_t s = 0; (s = expect.find(L"NEEDLE", s)) != std::wstring::npos; s += 3) expect.replace(s, 6, L"n\x00E5l");
        CHECK(d.text(0, d.length()) == expect);
        checkLines(d, units(d), rng);
        d.undo(a, b);
        CHECK(units(d) == u);

        // saving through the generic path cuts windows inside multi-byte characters correctly
        bool lossy;
        std::wstring out = g_dir + L"big-out.txt";
        CHECK(d.save(out, Enc::Utf16Le, Eol::Lf, true, lossy, err));
        CHECK(readFile(out) == encodeFile(toEditorForm(all), Enc::Utf16Le, Eol::Lf));
        CHECK(d.save(out, Enc::Utf8, Eol::Crlf, false, lossy, err) && readFile(out) == big);

        fuzz(d, rng, 400);
    }
    {
        Doc d;
        std::wstring err;
        std::string le = "\xFF\xFE";
        for (int i = 0; i < 40000; i++) le += std::string(i % 3 ? "a\0\r\0\n\0" : "\x3D\xD8\x00\xDE\r\0", 6);
        CHECK(d.open(writeFile(L"wide.txt", le), err));
        fuzz(d, rng, 400);
        Doc e;
        CHECK(e.open(writeFile(L"ansi-big.txt", std::string(100000, '\xE5') + "\r\n\x81\x8D"), err));
        bool lossy;
        std::wstring out = g_dir + L"ansi-out.txt";
        e.replace(0, 1, L"\x00E4");  // forces the converting path for ANSI
        CHECK(e.save(out, Enc::Ansi, Eol::Crlf, false, lossy, err) && !lossy);
        CHECK(readFile(out) == "\xE4" + std::string(99999, '\xE5') + "\r\n\x81\x8D");
    }

    // search paths: folded UTF-16 units, decoded UTF-8 with invalid bytes, whole words
    {
        Doc w;
        std::wstring err;
        CHECK(w.open(writeFile(L"wsearch.txt", std::string("\xFF\xFE \0\xE5\0\xE4\0\xF6\0 \0x\0\xC5\0\xC4\0\xD6\0", 20)), err));
        FindOpts o;
        o.needle = L"\x00C5\x00C4\x00D6";  // ÅÄÖ
        Pos a, b;
        CHECK(w.find(o, 0, w.length(), false, a, b) && a == 1 && b == 4);
        CHECK(w.find(o, 0, w.length(), true, a, b) && a == 6);
        o.matchCase = true;
        CHECK(w.find(o, 0, w.length(), false, a, b) && a == 6);
        o.matchCase = false;
        o.wholeWord = true;  // " åäö" is a word, "xÅÄÖ" is not
        CHECK(w.find(o, 0, w.length(), false, a, b) && a == 1 && !w.find(o, 2, w.length(), false, a, b));
        CHECK(w.replaceAll(o, L"-") == 1 && w.text(0, w.length()) == L" - x\x00C5\x00C4\x00D6");

        Doc u;
        // detection looks at the first megabyte, so a stray byte after it leaves the file UTF-8
        const Pos n = (1 << 20) + 5;
        CHECK(u.open(writeFile(L"usearch.txt", std::string(static_cast<size_t>(n), 'z') + "\xFF h\xC3\xA4lsa \xC3\x84r H\xC3\x84LSA"), err));
        CHECK(u.encoding() == Enc::Utf8);
        o = FindOpts();
        o.needle = L"h\x00E4lsa";  // non-ASCII, ignore case: decoded path; the 0xFF byte forces its exact fallback
        CHECK(u.find(o, 0, u.length(), false, a, b) && a == n + 2 && b == n + 8);
        CHECK(u.find(o, 0, u.length(), true, a, b) && a == n + 13 && b == n + 19);
        CHECK(u.replaceAll(o, L"x") == 2 && u.text(n, u.length()) == L"\xFFFD x \x00C4r x");
    }

    // clean up
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((g_dir + L"*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do DeleteFileW((g_dir + fd.cFileName).c_str());
        while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(g_dir.c_str());
    if (fails) printf("doctest: %d of %d checks failed\n", fails, checks);
    else printf("doctest: all %d checks passed\n", checks);
    return fails;
}
