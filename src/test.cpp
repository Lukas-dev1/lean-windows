// Self-test for the encoding and line-ending logic. build.bat runs it on every build.
#include "text.h"
#include <cstdio>

int docTests();  // doctest.cpp

static int fails = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static std::string bytes(const char* s, size_t n) { return std::string(s, n); }

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    // detection
    CHECK(detectEncoding("") == Enc::Utf8);
    CHECK(detectEncoding("hello") == Enc::Utf8);
    CHECK(detectEncoding("h\xC3\xA5j") == Enc::Utf8);
    CHECK(detectEncoding("h\xE5j") == Enc::Ansi);               // å in Windows-1252
    CHECK(detectEncoding("\xEF\xBB\xBFhi") == Enc::Utf8Bom);
    CHECK(detectEncoding(bytes("\xFF\xFEh\0i\0", 6)) == Enc::Utf16Le);
    CHECK(detectEncoding(bytes("\xFE\xFF\0h\0i", 6)) == Enc::Utf16Be);
    CHECK(detectEncoding(bytes("h\0e\0l\0l\0o\0", 10)) == Enc::Utf16Le);  // no BOM
    CHECK(detectEncoding(bytes("\0h\0e\0l\0l\0o", 10)) == Enc::Utf16Be);
    CHECK(detectEncoding("\xC3") == Enc::Ansi);                // truncated UTF-8

    // line endings
    CHECK(detectEol(L"a\r\nb\r\n") == Eol::Crlf);
    CHECK(detectEol(L"a\nb\n") == Eol::Lf);
    CHECK(detectEol(L"a\rb\r") == Eol::Cr);
    CHECK(detectEol(L"a") == Eol::Crlf);
    CHECK(detectEol(L"a\nb\nc\r\n") == Eol::Lf);              // majority wins
    CHECK(detectEol(L"a\nb\r\n") == Eol::Crlf);               // tie goes to CRLF
    CHECK(toEditorForm(L"a\r\nb\nc\rd") == L"a\rb\rc\rd");
    CHECK(toEditorForm(L"\r\n\r\n") == L"\r\r");
    CHECK(toEditorForm(L"\r\r\n") == L"\r\r");
    bool nul = false;
    CHECK(toEditorForm(std::wstring(L"a\0b", 3), &nul) == L"a b" && nul);

    // decode
    Decoded d = decodeFile("\xEF\xBB\xBFrad 1\nrad 2\n");
    CHECK(d.enc == Enc::Utf8Bom && d.eol == Eol::Lf && d.text == L"rad 1\rrad 2\r");
    d = decodeFile(bytes("\xFE\xFF\0\xE5\0\r\0\n", 8));
    CHECK(d.enc == Enc::Utf16Be && d.eol == Eol::Crlf && d.text == L"\x00E5\r");
    d = decodeFile("caf\xE9\r\n");
    CHECK(d.enc == Enc::Ansi && d.text == L"caf\x00E9\r");
    d = decodeFile(bytes("\xFF\xFEh\0i\0!", 7));               // odd trailing byte
    CHECK(d.text == L"hi");

    // encode
    CHECK(encodeFile(L"a\rb", Enc::Utf8, Eol::Crlf) == "a\r\nb");
    CHECK(encodeFile(L"a\rb", Enc::Utf8, Eol::Lf) == "a\nb");
    CHECK(encodeFile(L"a\rb", Enc::Utf8, Eol::Cr) == "a\rb");
    CHECK(encodeFile(L"\x00E5", Enc::Utf8Bom, Eol::Crlf) == "\xEF\xBB\xBF\xC3\xA5");
    CHECK(encodeFile(L"h\r", Enc::Utf16Le, Eol::Crlf) == bytes("\xFF\xFEh\0\r\0\n\0", 8));
    CHECK(encodeFile(L"h", Enc::Utf16Be, Eol::Crlf) == bytes("\xFE\xFF\0h", 4));
    bool lossy = true;
    CHECK(encodeFile(L"\x00E5", Enc::Ansi, Eol::Crlf, &lossy) == "\xE5" && !lossy);
    encodeFile(L"\x4E2D", Enc::Ansi, Eol::Crlf, &lossy);
    CHECK(lossy);
    encodeFile(L"\x2211", Enc::Ansi, Eol::Crlf, &lossy);       // no best-fit to 'S'
    CHECK(lossy);

    // byte-exact round trips for every encoding and line ending
    const wchar_t* sample = L"Hej v\x00E4rlden \x00E5\x00E4\x00F6\r\t\x20AC 100\r\rslut";
    const wchar_t* ansiSample = L"Hej v\x00E4rlden \x00E5\x00E4\x00F6\r\t\x20AC 100\r\rslut";
    const wchar_t* wide = L"\x4E2D\x6587 \xD83D\xDE00 \x0394\r";
    for (int e = 0; e < 5; e++)
        for (int l = 0; l < 3; l++) {
            Enc enc = static_cast<Enc>(e);
            Eol eol = static_cast<Eol>(l);
            for (const wchar_t* text : {sample, wide}) {
                if (enc == Enc::Ansi && text == wide) continue;
                std::string file = encodeFile(enc == Enc::Ansi ? ansiSample : text, enc, eol);
                Decoded back = decodeFile(file);
                CHECK(back.enc == enc);
                CHECK(back.eol == eol);
                CHECK(back.text == (enc == Enc::Ansi ? ansiSample : text));
                CHECK(encodeFile(back.text, back.enc, back.eol) == file);
            }
        }

    // a larger file stays fast and exact
    std::wstring big;
    for (int i = 0; i < 200000; i++) big += L"line " + std::to_wstring(i) + L" \x00E5\x00E4\x00F6\r";
    std::string bigFile = encodeFile(big, Enc::Utf8, Eol::Crlf);
    Decoded bigBack = decodeFile(bigFile);
    CHECK(bigBack.text == big && bigBack.eol == Eol::Crlf && bigBack.enc == Enc::Utf8);

    if (fails) printf("%d of %d checks failed\n", fails, checks);
    else printf("all %d checks passed\n", checks);
    return docTests() || fails ? 1 : 0;
}
