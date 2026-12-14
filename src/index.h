// Hitta - file index, query engine and scanners.
#pragma once
#include <windows.h>
#include <atomic>
#include <functional>
#include <cstdint>
#include <memory>
#include <regex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <vector>

constexpr uint32_t NONE = 0xFFFFFFFFu;
constexpr uint32_t IN_NAMES = 0x80000000u;  // Entry::fold points into names (name is already lowercase)
enum : uint32_t { F_DIR = 1, F_DEL = 2, F_ROOT = 4, F_HIDDEN = 8, F_SYSTEM = 16, F_LINK = 32 };

struct Entry {
    uint32_t parent;   // NONE for a volume root
    uint32_t name;     // offset into Index::names (UTF-8, as on disk)
    uint32_t fold;     // offset into Index::folds (UTF-8, lowercase), or IN_NAMES | offset into names
    uint16_t nameLen : 10, flags : 6;  // names are at most 255 UTF-16 units = 765 UTF-8 bytes
    uint16_t foldLen;
    int64_t size;      // bytes, -1 = unknown / folder
    int64_t mtime;     // FILETIME ticks, 0 = unknown
};  // 32 bytes
static_assert(sizeof(Entry) == 32);

std::string toUtf8(std::wstring_view w);
std::wstring toWide(std::string_view s);
std::string foldUtf8(std::string_view s);  // lowercase, locale independent

struct Ranks {
    std::vector<uint32_t> order;     // alive ids sorted by folded name
    std::vector<uint32_t> nameRank;  // per id
    std::vector<uint32_t> pathRank;  // per id, folders only: position by full path
    std::vector<uint32_t> dirOrder;  // folders sorted by full path
};

struct Index {
    mutable std::shared_mutex mu;
    std::vector<Entry> e;
    std::string names, folds;
    std::vector<uint32_t> table;  // open addressing on (parent, fold name); NONE empty, NONE-1 tombstone
    size_t tableUsed = 0;
    Ranks rk;
    uint32_t ranked = 0;          // ids below this were alive when ranks were built
    bool ranksStale = false;      // a ranked entry was renamed since
    std::atomic<uint64_t> gen{0}; // bumps on every change
    size_t alive = 0;

    std::string_view name(uint32_t id) const { return {names.data() + e[id].name, e[id].nameLen}; }
    std::string_view fold(uint32_t id) const {
        uint32_t f = e[id].fold;
        return {(f & IN_NAMES ? names.data() + (f & ~IN_NAMES) : folds.data() + f), e[id].foldLen};
    }
    bool live(uint32_t id) const { return !(e[id].flags & F_DEL); }

    uint32_t find(uint32_t parent, std::string_view foldName) const;
    uint32_t root(std::string_view drive) const;  // "C:"
    // insert or update a child; returns its id
    uint32_t upsert(uint32_t parent, std::string_view nameUtf8, uint32_t flags, int64_t size, int64_t mtime);
    void rename(uint32_t id, uint32_t newParent, std::string_view newName);
    void removeMany(const std::vector<uint32_t>& ids);  // folders take their whole subtree
    std::string path(uint32_t id) const;   // "C:\Users\x"
    std::string dirOf(uint32_t id) const;  // parent's path, "C:\" for root children
    std::wstring wpath(uint32_t id) const { return toWide(path(id)); }

    Ranks computeRanks() const;  // call with a shared lock
    void installRanks(Ranks&& r);
    bool save(const std::wstring& file) const;  // writes a compacted copy; call with a shared lock
    bool load(const std::wstring& file);
    size_t memoryBytes() const;
    void clear();
    void trim();  // drop growth slack after a big scan

private:
    void tableInsert(uint32_t id);
    void tableErase(uint32_t id);
    void tableGrow();
    uint64_t keyHash(uint32_t parent, std::string_view f) const;
};

// --- queries -----------------------------------------------------------------------------------
enum TermKind { K_SUB, K_WILD, K_REGEX, K_EXT, K_PATH, K_SIZE, K_DATE, K_FILE, K_FOLDER };
struct Term {
    TermKind kind = K_SUB;
    bool neg = false, full = false;  // full: match against the whole path instead of the name
    std::vector<std::string> alts;   // OR alternatives
    std::shared_ptr<std::regex> re;
    int64_t lo = INT64_MIN, hi = INT64_MAX;
};
struct Query {
    std::vector<Term> terms;
    bool matchCase = false, needPaths = false;
    std::wstring error;
};
Query parseQuery(std::wstring_view text, bool matchCase, bool matchPath, bool regex);

enum SortCol { S_NAME, S_PATH, S_SIZE, S_DATE };
// Runs q over idx (caller holds a shared lock). Returns ids in sort order, or false if cancelled.
bool search(const Index& idx, const Query& q, int sortCol, bool desc, std::vector<uint32_t>& out,
            const std::atomic<uint64_t>* cancel = nullptr, uint64_t myTicket = 0);
bool wildMatch(std::string_view pat, std::string_view s);

// --- scanning ----------------------------------------------------------------------------------
struct ScanState {
    std::atomic<bool> cancel{false};
    std::atomic<uint64_t> found{0};
    bool background = false;    // below-normal priority: yields to whatever the user is doing
    std::vector<uint8_t> seen;  // per id: 1 = listed by this scan (ids past the end count as seen)
};
// Walks `dir` (an existing folder entry) recursively, upserting into idx under its lock.
void walk(Index& idx, uint32_t dir, ScanState& st, int threads);
// Elevated fast path: enumerates the NTFS master file table of `drive` ("C:"). False if not allowed.
bool mftEnum(Index& idx, std::wstring_view drive, ScanState& st);
// Full rescan of the given drives: (MFT pass if elevated) + walk + sweep of anything not seen.
void rescan(Index& idx, const std::vector<std::wstring>& drives, bool elevated, ScanState& st);

// A change reported by the file system, relative to a drive root.
struct Change {
    DWORD action;  // FILE_ACTION_*
    std::wstring rel;
    DWORD attrs;
    int64_t size, mtime;
    bool hasInfo;
};
// Applies a batch; returns folders that were added and need a walk of their contents.
std::vector<uint32_t> applyChanges(Index& idx, std::wstring_view drive, std::vector<Change>& batch);

bool isElevated();

// Watches one drive and applies its changes to idx. onChange(overflow) runs on the watcher thread
// after each batch; overflow means changes were lost and the drive needs a rescan.
struct Watcher;
Watcher* startWatcher(Index& idx, const std::wstring& drive, std::function<void(bool overflow)> onChange);
void stopWatcher(Watcher* w);
