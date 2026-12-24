// The shared storage. On a phone /storage/emulated is a FUSE file system that the media provider serves, with
// /data/media below it. Here it is a directory like any other: faster, and Windows sees the same files. But Android
// takes storage for broken without a mount, and then its media library has nothing to show. So /dev/fuse does what
// belongs to mounting: it greets the server (FUSE_INIT), takes the answer, and has no requests after that.

static const char FUSE_UPPER[] = "/storage/emulated";
static u64 fuse_open() { return (u64)InterlockedIncrement(&g_sh->fuse_next); }
static bool fuse_ready(u64 id) { return (LONG)id <= g_sh->fuse_gone || g_sh->fuse_greeted[id % 64] != (LONG)id; }
static long long fuse_read(Ctx* c, u64 id, bool nonblock, u64 buf, u64 len) {
    struct { u32 len, opcode; u64 unique, node; u32 uid, gid, pid, pad; u32 major, minor, readahead, flags, flags2, unused[11]; } hello{};
    if (len < sizeof hello) return -22;
    LONG was = g_sh->fuse_greeted[id % 64];
    if (was != (LONG)id && (LONG)id > g_sh->fuse_gone && InterlockedCompareExchange(&g_sh->fuse_greeted[id % 64], (LONG)id, was) == was) {
        hello.len = sizeof hello; hello.opcode = 26; hello.unique = 2;
        hello.major = 7; hello.minor = 36; hello.readahead = 128 << 10;
        memcpy((void*)buf, &hello, sizeof hello);
        return sizeof hello;
    }
    for (;;) {
        if ((LONG)id <= g_sh->fuse_gone) return -19; // unmounted
        if (nonblock) return -11;
        if (interrupted(c)) return -4;
        WaitForSingleObject(c->wake_ev, 1000);
    }
}

// /data/media/0 is what lies below /storage/emulated/0: the same directory, by a junction of NTFS. At the start of the
// session. What was in it moves; where both have a file of a name, nothing is touched and the two stay apart.
static bool merge_dir(const std::wstring& from, const std::wstring& to) {
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileW((from + L"\\*").c_str(), &f);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool all = true;
    std::vector<std::pair<std::wstring, bool>> names;
    do if (wcscmp(f.cFileName, L".") && wcscmp(f.cFileName, L"..")) names.push_back({f.cFileName, (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(f.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)});
    while (FindNextFileW(h, &f));
    FindClose(h);
    for (auto& n : names) {
        std::wstring a = from + L"\\" + n.first, b = to + L"\\" + n.first;
        DWORD there = GetFileAttributesW(b.c_str());
        if (there == INVALID_FILE_ATTRIBUTES) all &= MoveFileExW(a.c_str(), b.c_str(), 0) != 0;
        else if (n.second && (there & FILE_ATTRIBUTE_DIRECTORY)) all &= merge_dir(a, b);
        else all = false;
    }
    return all && RemoveDirectoryW(from.c_str());
}
static std::wstring wide_path(const char* gp) {
    std::string s = guest_to_host(gp);
    std::wstring w(s.size(), 0);
    w.resize(MultiByteToWideChar(CP_ACP, 0, s.data(), (int)s.size(), w.data(), (int)w.size()));
    return w;
}
static void join_storage() {
    std::wstring lower = wide_path("/data/media/0"), upper = wide_path("/storage/emulated/0");
    if (GetFileAttributesW(upper.c_str()) == INVALID_FILE_ATTRIBUTES) return; // the first start of all
    DWORD a = GetFileAttributesW(lower.c_str());
    if (a != INVALID_FILE_ATTRIBUTES) { // a junction is made anew: the root may have been moved
        if (!(a & FILE_ATTRIBUTE_REPARSE_POINT ? RemoveDirectoryW(lower.c_str()) != 0 : merge_dir(lower, upper))) { fprintf(stderr, "[dbt] /data/media/0 stays apart from the shared storage\n"); return; }
    }
    if (!CreateDirectoryW(lower.c_str(), nullptr)) return;
    std::wstring name = upper.compare(0, 4, L"\\\\?\\") ? upper : upper.substr(4), full = L"\\??\\" + name;
    struct { ULONG tag; USHORT size, reserved, sub_at, sub_len, print_at, print_len; wchar_t text[2000]; } r{};
    if (full.size() + name.size() + 2 > 2000) { RemoveDirectoryW(lower.c_str()); return; }
    r.tag = IO_REPARSE_TAG_MOUNT_POINT;
    r.sub_len = (USHORT)(full.size() * 2);
    r.print_at = (USHORT)(r.sub_len + 2);
    r.print_len = (USHORT)(name.size() * 2);
    memcpy(r.text, full.data(), r.sub_len);
    memcpy((u8*)r.text + r.print_at, name.data(), r.print_len);
    r.size = (USHORT)(8 + r.print_at + r.print_len + 2);
    HANDLE h = CreateFileW(lower.c_str(), GENERIC_WRITE, 7, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    DWORD got;
    bool ok = h != INVALID_HANDLE_VALUE && DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, &r, 8 + r.size, nullptr, 0, &got, nullptr);
    if (!ok) fprintf(stderr, "[dbt] no junction for the shared storage (%lu)\n", GetLastError());
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
}

// mount() of type "fuse", and the bind mount of what is below it: the place becomes another name of the directory. umount2() ends it.
static void fuse_mount(Ctx* c, const char* at, bool on) {
    std::string gp;
    if (at_path(-100, at, false, &gp) || !(starts(gp, "/mnt/user/") || starts(gp, "/mnt/pass_through/")) || gp.size() < 9 || gp.compare(gp.size() - 9, 9, "/emulated")) return;
    if (on) {
        if (merge_dir(wide_path(gp.c_str()), wide_path(FUSE_UPPER))) sys(c, 88, (u64)FUSE_UPPER, (u64)gp.c_str(), 0, 0, 0, 0); // what an app has put there without a mount moves
        else fprintf(stderr, "[dbt] %s is not empty\n", gp.c_str());
    } else if (g_symlinks.has(gp)) {
        if (gp[5] == 'u') g_sh->fuse_gone = g_sh->fuse_next;
        sys(c, 87, (u64)gp.c_str(), 0, 0, 0, 0, 0);
        sys(c, 83, (u64)gp.c_str(), 0700, 0, 0, 0, 0);
    }
}
