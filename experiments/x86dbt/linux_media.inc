// Android's media library learns of a file from the file system, which on a phone is the media provider itself. Here
// apps and Windows write straight into the directory (linux_fuse.inc), so the window's process watches it and asks for
// a scan of what is new, changed or gone. Included by linux_desktop.inc.

static std::mutex g_media_mu;
static std::map<std::string, ULONGLONG> g_media_changes; // Android's path -> when it changed last

static void media_watcher() {
    std::string dir = guest_to_host("/storage/emulated/0");
    HANDLE h = INVALID_HANDLE_VALUE;
    alignas(8) static u8 buf[64 << 10];
    for (;;) {
        if (h == INVALID_HANDLE_VALUE) {
            h = CreateFileA(dir.c_str(), FILE_LIST_DIRECTORY, 7, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
            if (h == INVALID_HANDLE_VALUE) { Sleep(5000); continue; } // the first start of all
        }
        DWORD n = 0;
        if (!ReadDirectoryChangesW(h, buf, sizeof buf, TRUE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE, &n, nullptr, nullptr)) {
            CloseHandle(h);
            h = INVALID_HANDLE_VALUE;
            Sleep(1000);
            continue;
        }
        std::lock_guard<std::mutex> lk(g_media_mu);
        if (!n) { g_media_changes["*"] = GetTickCount64(); continue; } // more than fits
        for (u8* p = buf;; p += ((FILE_NOTIFY_INFORMATION*)p)->NextEntryOffset) {
            auto* e = (FILE_NOTIFY_INFORMATION*)p;
            std::string name(WideCharToMultiByte(CP_UTF8, 0, e->FileName, e->FileNameLength / 2, nullptr, 0, nullptr, nullptr), 0);
            WideCharToMultiByte(CP_UTF8, 0, e->FileName, e->FileNameLength / 2, name.data(), (int)name.size(), nullptr, nullptr);
            std::replace(name.begin(), name.end(), '\\', '/');
            name = host_name_to_guest(name);
            // What apps keep for themselves, and hidden files, are not in the library.
            bool other = name.compare(0, 8, "Android/") == 0 || name[0] == '.' || name.find("/.") != std::string::npos;
            if (!other && e->Action == FILE_ACTION_MODIFIED) { DWORD a = GetFileAttributesA((dir + "\\" + guest_to_host(name).substr(g_rootfs.size())).c_str()); other = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY); }
            if (!other) g_media_changes["/storage/emulated/0/" + name] = GetTickCount64();
            if (!e->NextEntryOffset) break;
        }
    }
}
static void media_tick() { // now and then: what has been quiet for a while
    if (!g_sh->booted) return;
    std::vector<std::string> done;
    {
        std::lock_guard<std::mutex> lk(g_media_mu);
        ULONGLONG now = GetTickCount64();
        for (auto& c : g_media_changes) if (now - c.second < 1500) return;
        for (auto& c : g_media_changes) done.push_back(c.first);
        g_media_changes.clear();
    }
    if (done.size() > 4) done = {"*"}; // everything, at once
    if (getenv("X86DBT_MISSING")) for (auto& p : done) fprintf(stderr, "[dbt] media: %s\n", p.c_str());
    for (auto& p : done) link_put(LINK_IN, MSG_SCAN, p.data(), (u32)p.size());
}
