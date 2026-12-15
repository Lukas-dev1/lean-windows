// Large-file document: a piece table over a memory-mapped file plus an append-only buffer for edits.
// Nothing is decoded or copied up front, so a file of any size opens instantly. A background thread
// counts line breaks so line numbers become available a moment later.
//
// Positions are code units of the document: bytes for UTF-8 files, 16-bit units for UTF-16 and ANSI
// files (ANSI is limited to single-byte code pages here, where one byte is one UTF-16 unit).
#pragma once
#include <windows.h>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "text.h"

using Pos = int64_t;

// how a source stores its units
enum class Raw { Utf8, Ansi, U16LE, U16BE };

struct Source {
    Raw raw = Raw::Utf8;
    const uint8_t* data = nullptr;  // first unit, after any BOM
    Pos len = 0;                    // in units

    ~Source();
    int unitBytes() const { return raw == Raw::U16LE || raw == Raw::U16BE ? 2 : 1; }
    uint16_t unit(Pos i) const;
    void read(Pos i, Pos n, uint16_t* out) const;
    void release(Pos i, Pos n) const;  // drop a streamed range from the working set
    Pos nextEol(Pos i, Pos end) const;  // first CR or LF unit in [i, end), or end
    Pos prevEol(Pos i, Pos lo) const;   // last CR or LF unit in [lo, i), or -1

    // line index: rank(x) = number of line starts q (0 < q <= x) inside this source, where q follows an LF,
    // or a CR that is not followed by LF
    bool indexDone() const { return done.load(); }
    double indexProgress() const { return len ? static_cast<double>(indexed.load()) / static_cast<double>(len) : 1.0; }
    Pos rank(Pos x);
    Pos select(Pos r);  // position of the r-th line start (r >= 1)

    // a growable in-memory source (edit buffer, replace-all output)
    static std::shared_ptr<Source> memory(Raw raw);
    bool append(const uint16_t* u, size_t n, bool index = true);
    void indexAll();  // after appends made with index = false
    // a memory-mapped file; units start after `skip` bytes
    static std::shared_ptr<Source> mapFile(HANDLE file, Pos size, Raw raw, Pos skip, std::wstring& err);
    void startIndexing();
    void stopIndexing();

    std::wstring mappedPath;          // the file this view maps, if any
    HANDLE keepAlive = INVALID_HANDLE_VALUE;  // delete-on-close handle once the file was replaced on save

private:
    struct Cp { Pos pos, rank; };
    void indexTo(Pos end);  // extend checkpoints over [last checkpoint, end)
    std::mutex mu;
    std::vector<Cp> cps{{0, 0}};
    std::atomic<Pos> indexed{0};
    std::atomic<bool> done{false}, stop{false};
    std::thread worker;
    uint8_t* mem = nullptr;
    size_t committed = 0, reserved = 0;
    HANDLE file = INVALID_HANDLE_VALUE, mapping = nullptr;
    void* view = nullptr;
};

struct Piece {
    std::shared_ptr<Source> src;
    Pos start = 0, len = 0;
    mutable Pos inner = -1;  // cached line starts strictly inside the piece
};

using Progress = std::function<bool(double)>;  // return false to cancel

struct FindOpts {
    std::wstring needle;
    bool matchCase = false, wholeWord = false;
};

class Doc {
public:
    ~Doc();
    bool open(const std::wstring& path, std::wstring& err);
    void initEmpty();

    bool wide() const { return wide_; }
    Enc encoding() const { return enc_; }
    Eol eol() const { return eol_; }
    Pos length() const { return starts_.back(); }
    const std::wstring& path() const { return path_; }

    uint16_t unit(Pos p) const;
    void read(Pos p, Pos n, uint16_t* out) const;
    // decoded text of [a, b); map (optional) gets the document position of every UTF-16 unit plus one for b
    std::wstring text(Pos a, Pos b, std::vector<Pos>* map = nullptr) const;
    std::vector<uint16_t> encode(const std::wstring& s) const;  // to document units

    // character and line navigation; positions never fall inside a character or between CR and LF
    Pos alignBack(Pos p) const;
    Pos prevChar(Pos p) const;
    Pos nextChar(Pos p) const;
    Pos lineStart(Pos p) const;
    Pos lineEnd(Pos p, Pos limit = INT64_MAX) const;  // first CR/LF at or after p, or min(length, limit)
    int breakLen(Pos p) const;       // 2 for CRLF at p, 1 for CR or LF, 0 otherwise

    // edits; each call is one undo step unless merge is true and it continues the previous typing/deleting
    Pos replace(Pos a, Pos b, const std::wstring& s, bool merge = false);  // returns the units inserted
    void breakMerge() { mergeOpen_ = false; }
    bool canUndo() const { return !undo_.empty(); }
    bool canRedo() const { return !redo_.empty(); }
    bool undo(Pos& a, Pos& b);  // a..b is the text that is now in place of the change
    bool redo(Pos& a, Pos& b);
    bool modified() const { return (undo_.empty() ? 0 : undo_.back().id) != savedId_; }
    void setSaved() { savedId_ = undo_.empty() ? 0 : undo_.back().id; mergeOpen_ = false; }
    void setModified() { savedId_ = -1; }

    // line numbers (from the background index)
    bool linesReady() const;
    double linesProgress() const;
    Pos lineOf(Pos p) const;          // 0-based line of p, -1 while counting
    Pos lineStartOf(Pos line) const;  // position where 0-based line starts, -1 if unknown or past the end

    // search: first match inside [lo, hi), or the last one
    bool find(const FindOpts& o, Pos lo, Pos hi, bool last, Pos& a, Pos& b, const Progress& cb = {}) const;
    // replaces every match in one undo step; returns the count, or -1 if cancelled
    Pos replaceAll(const FindOpts& o, const std::wstring& with, const Progress& cb = {});

    // streams the text to a file; normalize converts every line break to eol
    bool save(const std::wstring& path, Enc enc, Eol eol, bool normalize, bool& lossy, std::wstring& err,
              const Progress& cb = {}) const;
    // after the file we map was replaced on disk, keep reading the renamed copy and delete it on exit
    void adoptBackup(const std::wstring& backup);
    bool mapsFile(const std::wstring& path) const;

private:
    struct Edit {
        Pos a = 0;
        std::vector<Piece> removed, inserted;
        Pos removedLen = 0, insertedLen = 0;
        long long id = 0;
        int kind = 0;  // 1 typing, 2 backspace, 3 delete, 0 other
    };
    size_t pieceAt(Pos p) const;  // piece containing p; pieces.size() for length()
    size_t split(Pos p);
    void place(Pos a, Pos b, const std::vector<Piece>& with);
    void rebuildStarts();
    Pos lenOf(const std::vector<Piece>& v) const;
    Pos pieceInner(const Piece& pc) const;
    int pieceBoundary(size_t i) const;
    struct Searcher;
    bool scanWindow(const Searcher& sr, Pos cs, Pos ce, Pos hi, bool last, Pos& a, Pos& b,
                    std::vector<std::pair<Pos, Pos>>* all = nullptr) const;
    bool wholeWordAt(Pos a, Pos b) const;

    bool wide_ = false;
    Enc enc_ = Enc::Utf8;
    Eol eol_ = Eol::Crlf;
    std::wstring path_;
    std::shared_ptr<Source> orig_, add_;
    std::vector<Piece> pieces_;
    std::vector<Pos> starts_{0};
    std::vector<Edit> undo_, redo_;
    long long nextId_ = 1, savedId_ = 0;
    bool mergeOpen_ = false;
};

// decoding helpers shared with the tests
std::wstring utf8Decode(const uint16_t* u, size_t n, Pos base, std::vector<Pos>* map);
Raw rawFor(Enc e);
