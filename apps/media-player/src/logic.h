// Pure logic for Spela: time text, subtitles, playlist order, resume positions, speed steps.
// No window or media code here, so test.cpp can check it all.
#pragma once
#include <string>
#include <vector>

// "0:05", "12:34", "1:02:03". Negative or NaN shows as "0:00". withHours forces the h: part.
std::wstring formatTime(double seconds, bool withHours = false);

struct Cue {
    double start = 0, end = 0;   // seconds
    std::wstring text;           // lines joined with '\n', tags removed
};

// Decodes raw .srt bytes (UTF-8 with or without BOM, UTF-16 LE/BE with BOM, else the ANSI code page).
std::wstring decodeText(const std::string& bytes);
// Parses SubRip text. Cues come back sorted by start time; broken blocks are skipped.
std::vector<Cue> parseSrt(const std::wstring& text);
// Text of every cue showing at time t (seconds), joined with '\n'; empty when none.
std::wstring subtitleAt(const std::vector<Cue>& cues, double t);

// File-type checks by extension (case-insensitive).
bool isMediaFile(const std::wstring& path);
bool isAudioFile(const std::wstring& path);
bool isSubtitleFile(const std::wstring& path);
// Sorts file names the way Explorer does by default ("clip2" before "clip10").
void sortLikeExplorer(std::vector<std::wstring>& names);

// Remembers where playback stopped, per file, most recent first.
struct ResumeStore {
    static constexpr size_t kMax = 200;   // oldest entries fall off
    struct Entry { std::wstring path; double pos; };
    std::vector<Entry> entries;

    void parse(const std::wstring& text);          // lines of "seconds<TAB>path"
    std::wstring serialize() const;
    double get(const std::wstring& path) const;    // 0 when not stored
    // Stores pos, or forgets the file when there is nothing worth resuming:
    // short media (under a minute), the first 10 s, or the last 15 s.
    void set(const std::wstring& path, double pos, double duration);
};

// Playback speed steps: 0.25 .. 2.0. dir +1 / -1 moves one step from the nearest step.
double stepRate(double rate, int dir);
// Fits a w*h picture (with pixel aspect par) inside a box, centred. Returns {x, y, w, h}.
struct FitRect { double x, y, w, h; };
FitRect fitInside(double boxW, double boxH, double w, double h, double par = 1.0);
