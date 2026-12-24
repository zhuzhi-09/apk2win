// Where Android's properties are: the directory /dev/__properties__, one file for each SELinux label that a property
// can have, and `property_info`, which says for a name what label it has. The labels are in property_contexts of each
// partition. The format of property_info is that of AOSP's property_info_parser.h. Included by linux_android.inc.

static long long set_file_size(HANDLE h, u64 size);
struct PropContexts {
    struct Entry { std::string name; int context = -1, type = -1; };
    struct Node { Entry self; std::map<std::string, std::unique_ptr<Node>> children; std::vector<Entry> prefixes, exact; };
    std::vector<std::string> contexts, types; // sorted: readers search them
    Node root;

    void load() {
        struct Line { std::string name, context, type; bool exact; };
        std::vector<Line> lines;
        std::set<std::string> cs{"u:object_r:default_prop:s0"}, ts{"string"};
        for (const char* file : {"/system/etc/selinux/plat_property_contexts", "/system_ext/etc/selinux/system_ext_property_contexts", "/product/etc/selinux/product_property_contexts", "/vendor/etc/selinux/vendor_property_contexts"}) {
            std::ifstream f(guest_to_host(file), std::ios::binary);
            for (std::string l; std::getline(f, l);) {
                std::istringstream in(l);
                Line x{};
                std::string kind, word;
                if (!(in >> x.name) || x.name[0] == '#' || !(in >> x.context)) continue;
                in >> kind;
                x.exact = kind == "exact";
                while (in >> word) x.type += (x.type.empty() ? "" : " ") + word;
                cs.insert(x.context);
                if (!x.type.empty()) ts.insert(x.type);
                lines.push_back(x);
            }
        }
        contexts.assign(cs.begin(), cs.end());
        types.assign(ts.begin(), ts.end());
        auto index = [](const std::vector<std::string>& v, const std::string& s) { return s.empty() ? -1 : (int)(std::lower_bound(v.begin(), v.end(), s) - v.begin()); };
        root.self = {"root", index(contexts, "u:object_r:default_prop:s0"), index(types, "string")};
        for (Line& l : lines) {
            Node* n = &root;
            bool dot = l.name.back() == '.';
            if (dot) l.name.pop_back();
            size_t at = 0;
            auto child = [&](const std::string& part) {
                auto& c = n->children[part];
                if (!c) { c = std::make_unique<Node>(); c->self.name = part; }
                n = c.get();
            };
            for (size_t e; (e = l.name.find('.', at)) != std::string::npos; at = e + 1) child(l.name.substr(at, e - at));
            Entry last{l.name.substr(at), index(contexts, l.context), index(types, l.type)};
            if (dot && !l.exact) { child(last.name); if (n->self.context < 0) { n->self.context = last.context; n->self.type = last.type; } continue; }
            auto& list = l.exact ? n->exact : n->prefixes;
            if (std::none_of(list.begin(), list.end(), [&](const Entry& x) { return x.name == last.name; })) list.push_back(last);
        }
        sort(root);
    }
    static void sort(Node& n) {
        std::stable_sort(n.prefixes.begin(), n.prefixes.end(), [](const Entry& a, const Entry& b) { return a.name.size() > b.name.size(); });
        std::sort(n.exact.begin(), n.exact.end(), [](const Entry& a, const Entry& b) { return a.name < b.name; });
        for (auto& c : n.children) sort(*c.second);
    }
    const std::string& of(const std::string& name) const { // as GetPropertyInfoIndexes
        int found = root.self.context;
        const Node* n = &root;
        std::string rest = name;
        auto prefix = [&] { for (auto& p : n->prefixes) if (!rest.compare(0, p.name.size(), p.name)) { found = p.context; return; } };
        for (;;) {
            if (n->self.context >= 0) found = n->self.context;
            prefix();
            size_t e = rest.find('.');
            auto c = e == std::string::npos ? n->children.end() : n->children.find(rest.substr(0, e));
            if (c == n->children.end()) break;
            n = c->second.get();
            rest.erase(0, e + 1);
        }
        for (auto& x : n->exact) if (x.name == rest) return contexts[x.context];
        prefix();
        return contexts[found];
    }
    std::vector<u8> info() const { // the file; all offsets are from its start
        std::vector<u8> b(24);
        auto put = [&](size_t at, u32 v) { memcpy(&b[at], &v, 4); };
        auto room = [&](size_t n) { size_t at = b.size(); b.resize(at + ((n + 3) & ~(size_t)3)); return at; };
        auto text = [&](const std::string& s) { size_t at = room(s.size() + 1); memcpy(&b[at], s.data(), s.size()); return (u32)at; };
        auto strings = [&](const std::vector<std::string>& v) {
            size_t at = room(4 + 4 * v.size());
            put(at, (u32)v.size());
            for (size_t i = 0; i < v.size(); i++) put(at + 4 + 4 * i, text(v[i]));
            return (u32)at;
        };
        auto entry = [&](const Entry& e) {
            size_t at = room(16);
            put(at, text(e.name)); put(at + 4, (u32)e.name.size()); put(at + 8, (u32)e.context); put(at + 12, (u32)e.type);
            return (u32)at;
        };
        std::function<u32(const Node&)> node = [&](const Node& n) {
            size_t at = room(28);
            put(at, entry(n.self));
            auto list = [&](size_t field, const std::vector<Entry>& v) {
                size_t l = room(4 * v.size());
                put(at + field, (u32)v.size()); put(at + field + 4, (u32)l);
                for (size_t i = 0; i < v.size(); i++) put(l + 4 * i, entry(v[i]));
            };
            list(12, n.prefixes);
            list(20, n.exact);
            size_t l = room(4 * n.children.size()), i = 0;
            put(at + 4, (u32)n.children.size()); put(at + 8, (u32)l);
            for (auto& c : n.children) put(l + 4 * i++, node(*c.second));
            return (u32)at;
        };
        put(0, 1); put(4, 1);
        put(12, strings(contexts)); put(16, strings(types)); put(20, node(root));
        put(8, (u32)b.size());
        return b;
    }
};
static const PropContexts& prop_contexts() {
    static const PropContexts* c = [] { auto* p = new PropContexts; p->load(); return p; }();
    return *c;
}
static std::string prop_file(const std::string& label) { return guest_to_host("/dev/__properties__/" + label); }

// An area is 128 KB for whoever maps it; the files have only what is in use on the disk.
static void write_prop_file(const std::string& name, const std::vector<u8>& data, u64 size) {
    HANDLE h = CreateFileA(prop_file(name).c_str(), GENERIC_WRITE, 7, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) { fprintf(stderr, "[dbt] cannot write the properties %s (%lu)\n", name.c_str(), GetLastError()); return; }
    DWORD got;
    if (size > data.size()) DeviceIoControl(h, 0x900C4 /* FSCTL_SET_SPARSE */, nullptr, 0, nullptr, 0, &got, nullptr);
    file_at(h, true, (u64)data.data(), data.size(), 0);
    if (size > data.size()) set_file_size(h, size);
    set_mode(h, 0100444);
    CloseHandle(h);
}
static void write_prop_files(const std::map<std::string, std::string>& props) {
    const PropContexts& c = prop_contexts();
    std::string dir = guest_to_host("/dev/__properties__");
    DWORD a = GetFileAttributesA(dir.c_str());
    if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileA(dir.c_str()); // it was one file until 12-24
    if (CreateDirectoryA(dir.c_str(), nullptr)) set_up_new_dir(dir, 0711);
    std::map<std::string, std::vector<u8>> areas;
    for (auto& kv : props) {
        auto& mem = areas[c.of(kv.first)];
        PropArea p{};
        if (mem.empty()) { mem.resize(PROP_AREA_SIZE); p.d = mem.data(); p.init(); }
        p.d = mem.data();
        p.set(kv.first, kv.second);
    }
    std::vector<u8> none(256);
    PropArea p{none.data()};
    p.init();
    auto unused = [&](const std::string& name) { // there from before, and nothing in it
        HANDLE h = CreateFileA(prop_file(name).c_str(), GENERIC_READ, 7, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        u32 head[4] = {};
        LARGE_INTEGER size{};
        bool ok = GetFileSizeEx(h, &size) && size.QuadPart == PROP_AREA_SIZE && file_at(h, false, (u64)head, 16, 0) == 16 && !memcmp(head, none.data(), 16);
        CloseHandle(h);
        return ok;
    };
    for (const std::string& name : c.contexts) {
        auto it = areas.find(name);
        if (it != areas.end()) { it->second.resize(128 + PropArea{it->second.data()}.used()); write_prop_file(name, it->second, PROP_AREA_SIZE); }
        else if (!unused(name)) write_prop_file(name, none, PROP_AREA_SIZE);
    }
    write_prop_file("properties_serial", none, PROP_AREA_SIZE);
    std::vector<u8> info = c.info();
    write_prop_file("property_info", info, info.size());
}
// Of this process, for writing; g_sh->prop_mu held.
struct PropView { PropArea area{}; u64 key = 0; };
static PropView& prop_view(const std::string& label) {
    static std::map<std::string, PropView> views;
    PropView& v = views[label];
    if (v.area.d) return v;
    HANDLE h = CreateFileA(prop_file(label).c_str(), GENERIC_READ | GENERIC_WRITE, 7, nullptr, OPEN_EXISTING, 0, nullptr);
    BY_HANDLE_FILE_INFORMATION bi;
    if (h != INVALID_HANDLE_VALUE && GetFileInformationByHandle(h, &bi)) {
        v.key = file_key(bi);
        if (HANDLE sec = CreateFileMappingA(h, nullptr, PAGE_READWRITE, 0, 0, nullptr)) { v.area.d = (u8*)MapViewOfFile(sec, FILE_MAP_WRITE, 0, 0, 0); CloseHandle(sec); }
    }
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    return v;
}
