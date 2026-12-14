// Self-test for the pure logic in logic.cpp. build.bat runs it before building the app.
#include "logic.h"
#include <cmath>
#include <cstdio>

static int g_checks = 0, g_failed = 0;
#define CHECK(cond) do { g_checks++; if (!(cond)) { g_failed++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)
static bool near(double a, double b) { return std::fabs(a - b) < 1e-6; }

static void testTime() {
    CHECK(formatTime(0) == L"0:00");
    CHECK(formatTime(5.9) == L"0:05");
    CHECK(formatTime(59.999) == L"0:59");
    CHECK(formatTime(60) == L"1:00");
    CHECK(formatTime(754) == L"12:34");
    CHECK(formatTime(3723) == L"1:02:03");
    CHECK(formatTime(36000) == L"10:00:00");
    CHECK(formatTime(-3) == L"0:00");
    CHECK(formatTime(NAN) == L"0:00");
    CHECK(formatTime(65, true) == L"0:01:05");
}

static void testSrt() {
    std::string raw = "\xEF\xBB\xBF" "1\r\n00:00:01,000 --> 00:00:02,500\r\nHej <i>v\xC3\xA4rlden</i>\r\n\r\n"
                      "2\r\n00:00:02,000 --> 00:00:04,000 X1:10 X2:20\r\n{\\an8}Line one\r\nLine two\r\n\r\n"
                      "garbage block\r\n\r\n"
                      "4\n00:00:10.5 --> 00:00:11,25\nshort ms\n"
                      "5\n00:00:12,000 --> 00:00:13,000\nno blank line\n"
                      "6\n00:00:14,000 --> 00:00:15,000\nnext one\n";
    auto cues = parseSrt(decodeText(raw));
    CHECK(cues.size() == 5);
    if (cues.size() == 5) {
        CHECK(near(cues[0].start, 1.0) && near(cues[0].end, 2.5));
        CHECK(cues[0].text == L"Hej v\u00e4rlden");
        CHECK(cues[1].text == L"Line one\nLine two");
        CHECK(near(cues[2].start, 10.5) && near(cues[2].end, 11.25));
        CHECK(cues[3].text == L"no blank line");
        CHECK(cues[4].text == L"next one");
    }
    CHECK(subtitleAt(cues, 0.5) == L"");
    CHECK(subtitleAt(cues, 1.0) == L"Hej v\u00e4rlden");
    CHECK(subtitleAt(cues, 2.2) == L"Hej v\u00e4rlden\nLine one\nLine two");   // overlapping cues stack
    CHECK(subtitleAt(cues, 2.5) == L"Line one\nLine two");                     // end is exclusive
    CHECK(subtitleAt(cues, 9) == L"");
    CHECK(subtitleAt({}, 1) == L"");

    // unsorted input comes back sorted; a cue with end <= start is dropped
    auto c2 = parseSrt(L"1\n00:00:05,000 --> 00:00:06,000\nB\n\n2\n00:00:01,000 --> 00:00:02,000\nA\n\n3\n00:00:03,000 --> 00:00:03,000\nzero\n");
    CHECK(c2.size() == 2 && c2[0].text == L"A" && c2[1].text == L"B");
    // "a < b" style text is not a tag
    auto c3 = parseSrt(L"00:00:01,000 --> 00:00:02,000\n1 < 2 and {braces}\n");
    CHECK(c3.size() == 1 && c3[0].text == L"1 < 2 and {braces}");
    // hour > 99
    auto c4 = parseSrt(L"1\n100:00:00,000 --> 100:00:01,000\nlong\n");
    CHECK(c4.size() == 1 && near(c4[0].start, 360000));
    CHECK(parseSrt(L"").empty());
    CHECK(parseSrt(L"nothing here\n\nat all").empty());
}

static void testDecode() {
    CHECK(decodeText("abc") == L"abc");
    CHECK(decodeText("\xEF\xBB\xBF" "\xC3\xA5") == L"\u00e5");
    CHECK(decodeText(std::string("\xFF\xFE" "a\0\xE5\0", 6)) == L"a\u00e5");
    CHECK(decodeText(std::string("\xFE\xFF" "\0a\0\xE5", 6)) == L"a\u00e5");
    CHECK(decodeText("\xE5" "ngest") == L"\u00e5ngest");   // invalid UTF-8 falls back to Windows-1252 here
    CHECK(decodeText("") == L"");
    CHECK(decodeText("\xEF\xBB\xBF") == L"");
}

static void testFiles() {
    CHECK(isMediaFile(L"C:\\a\\b.MP4"));
    CHECK(isMediaFile(L"x.mkv") && isMediaFile(L"x.webm") && isMediaFile(L"x.avi") && isMediaFile(L"x.flac"));
    CHECK(isAudioFile(L"song.Mp3") && isAudioFile(L"a.opus") && isAudioFile(L"a.wav"));
    CHECK(!isAudioFile(L"film.mp4"));
    CHECK(!isMediaFile(L"notes.txt") && !isMediaFile(L"noext") && !isMediaFile(L"mp4"));
    CHECK(isSubtitleFile(L"film.SRT") && !isSubtitleFile(L"film.mp4"));
    std::vector<std::wstring> v = { L"clip10.mp4", L"Clip2.mp4", L"clip1.mp4", L"b.mp4", L"a 3.mp4" };
    sortLikeExplorer(v);
    CHECK(v[0] == L"a 3.mp4" && v[1] == L"b.mp4" && v[2] == L"clip1.mp4" && v[3] == L"Clip2.mp4" && v[4] == L"clip10.mp4");
}

static void testResume() {
    ResumeStore r;
    r.set(L"C:\\v\\a.mp4", 120, 600);
    r.set(L"C:\\v\\b.mp4", 30, 600);
    CHECK(near(r.get(L"c:\\V\\A.MP4"), 120));   // paths match case-insensitively
    CHECK(near(r.get(L"C:\\v\\b.mp4"), 30));
    CHECK(r.get(L"C:\\v\\none.mp4") == 0);
    CHECK(r.entries[0].path == L"C:\\v\\b.mp4");   // most recent first
    r.set(L"C:\\v\\a.mp4", 200, 600);
    CHECK(r.entries.size() == 2 && r.entries[0].path == L"C:\\v\\a.mp4" && near(r.get(L"C:\\v\\a.mp4"), 200));
    r.set(L"C:\\v\\a.mp4", 590, 600);   // near the end: forget it
    CHECK(r.get(L"C:\\v\\a.mp4") == 0 && r.entries.size() == 1);
    r.set(L"C:\\v\\b.mp4", 5, 600);     // first seconds: forget it
    CHECK(r.entries.empty());
    r.set(L"C:\\v\\short.mp3", 30, 50); // short media isn't remembered
    CHECK(r.entries.empty());
    r.set(L"C:\\v\\nan.mp4", 30, NAN);
    CHECK(r.entries.empty());

    r.set(L"C:\\x\\\u00e5.mkv", 75.5, 1000);
    r.set(L"C:\\x\\b.mkv", 61, 1000);
    ResumeStore q;
    q.parse(r.serialize());
    CHECK(q.entries.size() == 2 && near(q.get(L"C:\\x\\\u00e5.mkv"), 75.5) && q.entries[0].path == L"C:\\x\\b.mkv");
    q.parse(L"junk\n12\t\n\tC:\\no.mp4\n-5\tC:\\neg.mp4\n40\tC:\\ok.mp4\n50\tc:\\OK.mp4\n");
    CHECK(q.entries.size() == 1 && near(q.get(L"C:\\ok.mp4"), 40));   // first wins, rubbish skipped

    for (int i = 0; i < 250; i++) r.set(L"C:\\many\\" + std::to_wstring(i) + L".mp4", 100, 1000);
    CHECK(r.entries.size() == ResumeStore::kMax);
    CHECK(near(r.get(L"C:\\many\\249.mp4"), 100) && r.get(L"C:\\many\\0.mp4") == 0);   // oldest dropped
}

static void testRateAndFit() {
    CHECK(near(stepRate(1.0, 1), 1.25));
    CHECK(near(stepRate(1.0, -1), 0.75));
    CHECK(near(stepRate(2.0, 1), 2.0));
    CHECK(near(stepRate(0.25, -1), 0.25));
    CHECK(near(stepRate(1.1, 1), 1.25));   // between steps: goes to the next step up
    CHECK(near(stepRate(1.1, -1), 1.0));
    CHECK(near(stepRate(1.2, -1), 1.0));
    CHECK(near(stepRate(0.6, 0), 0.5));

    FitRect f = fitInside(1920, 1080, 1280, 720);
    CHECK(near(f.x, 0) && near(f.y, 0) && near(f.w, 1920) && near(f.h, 1080));
    f = fitInside(1000, 1000, 1920, 1080);   // letterbox top and bottom
    CHECK(near(f.w, 1000) && near(f.h, 562.5) && near(f.y, 218.75) && near(f.x, 0));
    f = fitInside(1600, 900, 1080, 1920);    // portrait video: pillarbox
    CHECK(near(f.h, 900) && near(f.w, 506.25) && near(f.x, 546.875));
    f = fitInside(1600, 900, 720, 576, 64.0 / 45.0);   // anamorphic PAL 16:9
    CHECK(near(f.w, 1600) && near(f.h, 900));
    f = fitInside(100, 50, 0, 0);
    CHECK(near(f.w, 100) && near(f.h, 50));
}

int main() {
    testTime();
    testSrt();
    testDecode();
    testFiles();
    testResume();
    testRateAndFit();
    if (g_failed) { printf("%d of %d checks failed\n", g_failed, g_checks); return 1; }
    printf("all %d checks passed\n", g_checks);
    return 0;
}
