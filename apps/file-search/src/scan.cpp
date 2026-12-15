// Hitta - building the index from disk and keeping it current.
#include "index.h"
#include <winioctl.h>
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#pragma comment(lib, "advapi32")

static uint32_t flagsOf(DWORD a) {
    uint32_t f = 0;
    if (a & FILE_ATTRIBUTE_DIRECTORY) f |= F_DIR;
    if (a & FILE_ATTRIBUTE_HIDDEN) f |= F_HIDDEN;
    if (a & FILE_ATTRIBUTE_SYSTEM) f |= F_SYSTEM;
    if (a & FILE_ATTRIBUTE_REPARSE_POINT) f |= F_LINK;
    return f;
}

static void markSeen(ScanState& st, uint32_t id) {
    if (id < st.seen.size()) st.seen[id] = 1;
}

bool isElevated() {
    HANDLE tok;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    TOKEN_ELEVATION te{};
    DWORD cb = 0;
    bool r = GetTokenInformation(tok, TokenElevation, &te, sizeof te, &cb) && te.TokenIsElevated;
    CloseHandle(tok);
    return r;
}

// ---------------------------------------------------------------------------------------------
// directory walk: a small pool of threads, each listing one folder at a time

struct Item { std::string name; DWORD attrs; int64_t size, mtime; std::wstring wname; };

static void listDir(const std::wstring& path, std::vector<Item>& out) {
    out.clear();
    HANDLE h = CreateFileW(path.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    alignas(8) static thread_local unsigned char buf[65536];
    for (FILE_INFO_BY_HANDLE_CLASS c = FileFullDirectoryRestartInfo; GetFileInformationByHandleEx(h, c, buf, sizeof buf);
         c = FileFullDirectoryInfo) {
        for (auto* d = (FILE_FULL_DIR_INFO*)buf;; d = (FILE_FULL_DIR_INFO*)((unsigned char*)d + d->NextEntryOffset)) {
            std::wstring_view n(d->FileName, d->FileNameLength / 2);
            if (n != L"." && n != L"..") {
                bool dir = (d->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                out.push_back({toUtf8(n), d->FileAttributes, dir ? -1 : d->EndOfFile.QuadPart, d->LastWriteTime.QuadPart,
                               std::wstring(n)});
            }
            if (!d->NextEntryOffset) break;
        }
    }
    CloseHandle(h);
}

void walk(Index& idx, uint32_t dir, ScanState& st, int threads) {
    struct Job { uint32_t id; std::wstring path; };
    std::deque<Job> q;
    std::mutex m;
    std::condition_variable cv;
    int busy = 0;
    {
        std::shared_lock lk(idx.mu);
        if (dir >= idx.e.size() || !idx.live(dir)) return;
        std::wstring p = idx.wpath(dir);
        if (!p.empty() && p.back() == L'\\') p.pop_back();
        q.push_back({dir, L"\\\\?\\" + p});
    }
    auto worker = [&] {
        if (st.background) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        std::vector<Item> items;
        std::vector<Job> sub;
        for (;;) {
            Job j;
            {
                std::unique_lock lk(m);
                cv.wait(lk, [&] { return !q.empty() || busy == 0 || st.cancel; });
                if (q.empty() || st.cancel) { cv.notify_all(); return; }
                j = std::move(q.back());  // depth first keeps the queue (and its paths) small
                q.pop_back();
                busy++;
            }
            listDir(j.path + L"\\", items);
            sub.clear();
            {
                std::unique_lock lk(idx.mu);
                if (j.id < idx.e.size() && idx.live(j.id)) {
                    markSeen(st, j.id);
                    for (auto& it : items) {
                        uint32_t id = idx.upsert(j.id, it.name, flagsOf(it.attrs), it.size, it.mtime);
                        markSeen(st, id);
                        if ((it.attrs & FILE_ATTRIBUTE_DIRECTORY) && !(it.attrs & FILE_ATTRIBUTE_REPARSE_POINT))
                            sub.push_back({id, j.path + L"\\" + it.wname});
                    }
                }
            }
            st.found += items.size();
            {
                std::lock_guard lk(m);
                for (auto& s : sub) q.push_back(std::move(s));
                busy--;
            }
            cv.notify_all();
        }
    };
    if (threads <= 1) worker();
    else {
        std::vector<std::thread> th;
        for (int i = 0; i < threads; i++) th.emplace_back(worker);
        for (auto& t : th) t.join();
    }
}

// ---------------------------------------------------------------------------------------------
// elevated: read names straight from the NTFS master file table

bool mftEnum(Index& idx, std::wstring_view drive, ScanState& st) {
    std::wstring vol = L"\\\\.\\" + std::wstring(drive);
    HANDLE h = CreateFileW(vol.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    std::wstring rootPath = std::wstring(drive) + L"\\";
    HANDLE r = CreateFileW(rootPath.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    BY_HANDLE_FILE_INFORMATION bi{};
    bool okRoot = r != INVALID_HANDLE_VALUE && GetFileInformationByHandle(r, &bi);
    if (r != INVALID_HANDLE_VALUE) CloseHandle(r);
    if (!okRoot) { CloseHandle(h); return false; }
    const uint64_t MASK = 0x0000FFFFFFFFFFFFull;
    uint64_t rootFrn = ((((uint64_t)bi.nFileIndexHigh) << 32) | bi.nFileIndexLow) & MASK;

    struct R { uint64_t frn, pfrn; uint32_t off; uint16_t len; DWORD attrs; };
    std::vector<R> recs;
    std::string nb;
    std::vector<unsigned char> buf(1 << 20);
    MFT_ENUM_DATA_V0 med{0, 0, MAXLONGLONG};
    DWORD br = 0;
    bool any = false;
    while (!st.cancel && DeviceIoControl(h, FSCTL_ENUM_USN_DATA, &med, sizeof med, buf.data(), (DWORD)buf.size(), &br, nullptr)) {
        any = true;
        if (br <= sizeof(USN)) break;
        for (DWORD o = sizeof(USN); o < br;) {
            auto* u = (USN_RECORD_V2*)(buf.data() + o);
            if (u->MajorVersion == 2) {
                std::string n = toUtf8({(const wchar_t*)((unsigned char*)u + u->FileNameOffset), u->FileNameLength / 2u});
                recs.push_back({u->FileReferenceNumber & MASK, u->ParentFileReferenceNumber & MASK, (uint32_t)nb.size(),
                                (uint16_t)n.size(), u->FileAttributes});
                nb += n;
            }
            o += u->RecordLength;
        }
        med.StartFileReferenceNumber = *(USN*)buf.data();
        st.found = recs.size();
    }
    CloseHandle(h);
    if (!any || st.cancel) return false;

    std::unordered_map<uint64_t, uint32_t> byFrn;
    byFrn.reserve(recs.size());
    for (uint32_t i = 0; i < recs.size(); i++) byFrn.emplace(recs[i].frn, i);
    std::vector<uint32_t> rid(recs.size(), NONE);
    std::vector<uint32_t> chain;
    std::unique_lock lk(idx.mu);
    uint32_t rootId = idx.root(toUtf8(drive));
    if (rootId == NONE) return false;
    for (uint32_t i = 0; i < recs.size(); i++) {
        if ((i & 65535) == 0) { lk.unlock(); lk.lock(); }  // let searches in now and then
        if (rid[i] != NONE) continue;
        uint32_t c = i, top = NONE;
        chain.clear();
        while (true) {
            chain.push_back(c);
            uint64_t p = recs[c].pfrn;
            if (p == rootFrn) { top = rootId; break; }
            auto it = byFrn.find(p);
            if (it == byFrn.end() || chain.size() > 4096) break;  // orphan or metadata
            if (rid[it->second] != NONE) { top = rid[it->second]; break; }
            c = it->second;
        }
        if (top == NONE) continue;
        for (size_t k = chain.size(); k-- > 0;) {
            R& x = recs[chain[k]];
            top = idx.upsert(top, std::string_view(nb.data() + x.off, x.len), flagsOf(x.attrs), -1, 0);
            rid[chain[k]] = top;
            markSeen(st, top);
        }
    }
    return true;
}

// ---------------------------------------------------------------------------------------------

void rescan(Index& idx, const std::vector<std::wstring>& drives, bool elevated, ScanState& st) {
    {
        std::shared_lock lk(idx.mu);
        st.seen.assign(idx.e.size(), 0);
    }
    int threads = (int)std::clamp(std::thread::hardware_concurrency(), 2u, 8u);
    for (auto& d : drives) {
        if (st.cancel) return;
        uint32_t rid;
        {
            std::unique_lock lk(idx.mu);
            rid = idx.upsert(NONE, toUtf8(d), F_DIR | F_ROOT, -1, 0);
            markSeen(st, rid);
        }
        wchar_t fs[32] = {};
        GetVolumeInformationW((d + L"\\").c_str(), nullptr, 0, nullptr, nullptr, nullptr, fs, 32);
        if (elevated && !wcscmp(fs, L"NTFS")) mftEnum(idx, d, st);
        walk(idx, rid, st, threads);
    }
    if (st.cancel) return;
    std::unique_lock lk(idx.mu);
    std::vector<uint32_t> gone;
    for (uint32_t id = 0; id < st.seen.size(); id++)
        if (!st.seen[id] && idx.live(id)) gone.push_back(id);
    if (!gone.empty()) idx.removeMany(gone);
}

// ---------------------------------------------------------------------------------------------
// change notifications

std::vector<uint32_t> applyChanges(Index& idx, std::wstring_view drive, std::vector<Change>& batch) {
    std::vector<uint32_t> walkDirs, dirRemovals;
    std::unique_lock lk(idx.mu);
    uint32_t root = idx.root(toUtf8(drive));
    if (root == NONE) return walkDirs;
    uint32_t renameFrom = NONE;
    auto locate = [&](const std::wstring& rel, bool create, std::string& leaf) -> uint32_t {
        uint32_t cur = root;
        size_t s = 0;
        for (;;) {
            size_t b = rel.find(L'\\', s);
            if (b == std::wstring::npos) { leaf = toUtf8(std::wstring_view(rel).substr(s)); return cur; }
            std::string comp = toUtf8(std::wstring_view(rel).substr(s, b - s));
            uint32_t id = idx.find(cur, foldUtf8(comp));
            if (id == NONE) {
                if (!create) return NONE;
                id = idx.upsert(cur, comp, F_DIR, -1, 0);
            }
            cur = id;
            s = b + 1;
        }
    };
    for (auto& c : batch) {
        std::string leaf;
        bool create = c.action != FILE_ACTION_REMOVED && c.action != FILE_ACTION_RENAMED_OLD_NAME;
        uint32_t parent = locate(c.rel, create, leaf);
        if (parent == NONE || leaf.empty()) { if (c.action == FILE_ACTION_RENAMED_OLD_NAME) renameFrom = NONE; continue; }
        uint32_t existing = idx.find(parent, foldUtf8(leaf));
        uint32_t fl = flagsOf(c.attrs);
        switch (c.action) {
        case FILE_ACTION_REMOVED:
            if (existing != NONE) {
                if (idx.e[existing].flags & F_DIR) dirRemovals.push_back(existing);
                else idx.removeMany({existing});
            }
            break;
        case FILE_ACTION_RENAMED_OLD_NAME:
            renameFrom = existing;
            break;
        case FILE_ACTION_RENAMED_NEW_NAME:
            if (renameFrom != NONE && idx.live(renameFrom)) {
                if (existing != NONE && existing != renameFrom) idx.removeMany({existing});
                idx.rename(renameFrom, parent, leaf);
                if (c.hasInfo) idx.upsert(parent, leaf, fl, (fl & F_DIR) ? -1 : c.size, c.mtime);
                std::erase(dirRemovals, renameFrom);
            } else if (c.hasInfo) {
                uint32_t id = idx.upsert(parent, leaf, fl, (fl & F_DIR) ? -1 : c.size, c.mtime);
                if (fl & F_DIR) walkDirs.push_back(id);
            }
            renameFrom = NONE;
            break;
        default:  // added or modified
            if (!c.hasInfo) break;  // vanished before we could look at it
            uint32_t id = idx.upsert(parent, leaf, fl, (fl & F_DIR) ? -1 : c.size, c.mtime);
            std::erase(dirRemovals, id);
            if ((fl & F_DIR) && c.action == FILE_ACTION_ADDED) walkDirs.push_back(id);
            break;
        }
    }
    if (!dirRemovals.empty()) idx.removeMany(dirRemovals);
    return walkDirs;
}

// ---------------------------------------------------------------------------------------------
// watcher thread per drive

struct Watcher {
    Index* idx;
    std::wstring drive;
    std::function<void(bool)> onChange;
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::thread th;
};

static void watchLoop(Watcher* w) {
    std::wstring root = w->drive + L"\\";
    HANDLE h = CreateFileW(root.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    std::vector<unsigned char> buf(1 << 19);
    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE |
                         FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_ATTRIBUTES;
    bool extended = true;
    std::vector<Change> batch;
    for (;;) {
        ResetEvent(ov.hEvent);
        BOOL ok = extended ? ReadDirectoryChangesExW(h, buf.data(), (DWORD)buf.size(), TRUE, filter, nullptr, &ov, nullptr,
                                                     ReadDirectoryNotifyExtendedInformation)
                           : ReadDirectoryChangesW(h, buf.data(), (DWORD)buf.size(), TRUE, filter, nullptr, &ov, nullptr);
        if (!ok) {
            if (extended) { extended = false; continue; }  // e.g. FAT/exFAT
            break;
        }
        HANDLE waits[2] = {ov.hEvent, w->stop};
        if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0) { CancelIoEx(h, &ov); break; }
        DWORD br = 0;
        if (!GetOverlappedResult(h, &ov, &br, FALSE)) {
            if (extended && GetLastError() == ERROR_INVALID_PARAMETER) { extended = false; continue; }
            break;
        }
        if (br == 0) { w->onChange(true); continue; }
        batch.clear();
        for (DWORD o = 0;;) {
            Change c{};
            DWORD next;
            if (extended) {
                auto* n = (FILE_NOTIFY_EXTENDED_INFORMATION*)(buf.data() + o);
                c.action = n->Action;
                c.rel.assign(n->FileName, n->FileNameLength / 2);
                c.attrs = n->FileAttributes;
                c.size = n->FileSize.QuadPart;
                c.mtime = n->LastModificationTime.QuadPart;
                c.hasInfo = c.action != FILE_ACTION_REMOVED && c.action != FILE_ACTION_RENAMED_OLD_NAME;
                next = n->NextEntryOffset;
            } else {
                auto* n = (FILE_NOTIFY_INFORMATION*)(buf.data() + o);
                c.action = n->Action;
                c.rel.assign(n->FileName, n->FileNameLength / 2);
                next = n->NextEntryOffset;
                if (c.action != FILE_ACTION_REMOVED && c.action != FILE_ACTION_RENAMED_OLD_NAME) {
                    WIN32_FILE_ATTRIBUTE_DATA fa;
                    if (GetFileAttributesExW((L"\\\\?\\" + root + c.rel).c_str(), GetFileExInfoStandard, &fa)) {
                        c.hasInfo = true;
                        c.attrs = fa.dwFileAttributes;
                        c.size = ((int64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
                        c.mtime = ((int64_t)fa.ftLastWriteTime.dwHighDateTime << 32) | fa.ftLastWriteTime.dwLowDateTime;
                    }
                }
            }
            batch.push_back(std::move(c));
            if (!next) break;
            o += next;
        }
        auto dirs = applyChanges(*w->idx, w->drive, batch);
        for (uint32_t d : dirs) {
            ScanState st;
            walk(*w->idx, d, st, 1);
        }
        w->onChange(false);
    }
    CloseHandle(ov.hEvent);
    CloseHandle(h);
}

Watcher* startWatcher(Index& idx, const std::wstring& drive, std::function<void(bool)> onChange) {
    auto* w = new Watcher{&idx, drive, std::move(onChange)};
    w->th = std::thread(watchLoop, w);
    return w;
}

void stopWatcher(Watcher* w) {
    if (!w) return;
    SetEvent(w->stop);
    w->th.join();
    CloseHandle(w->stop);
    delete w;
}