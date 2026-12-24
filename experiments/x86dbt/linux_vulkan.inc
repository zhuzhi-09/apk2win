// Vulkan for guests, done by SwiftShader on the CPU. Included by linux_proc.inc.
//
// Guest and host share the address space, and 64-bit Vulkan has the same structures on Linux and
// Windows, so the guest's driver (vulkan-icd.c) only passes on the arguments. The library is loaded
// before any fork: a cloned process has it, but could not load it.

static u64 (*g_vk_proc)(u64 instance, const char* name) = nullptr;

static void load_vulkan() {
    char path[MAX_PATH];
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    std::string dll = std::string(path).substr(0, std::string(path).find_last_of('\\') + 1) + "vk_swiftshader.dll";
    HMODULE m = LoadLibraryA(dll.c_str());
    if (!m) { if (g_trace) fprintf(stderr, "[dbt] no %s (%lu): no Vulkan\n", dll.c_str(), GetLastError()); return; }
    if (auto version = (int (*)(u32*))GetProcAddress(m, "vk_icdNegotiateLoaderICDInterfaceVersion")) { u32 v = 5; version(&v); }
    g_vk_proc = (decltype(g_vk_proc))GetProcAddress(m, "vk_icdGetInstanceProcAddr");
    // These come along. In a clone, which has no window station, they crash when a thread starts or ends.
    for (const char* n : {"imm32.dll", "msctf.dll", "user32.dll", "gdi32.dll", "gdi32full.dll"}) if (HMODULE x = GetModuleHandleA(n)) DisableThreadLibraryCalls(x);
}

// a[0..15]: more arguments than a function takes do no harm. `floats`: the second to fourth
// arguments are floats (vkCmdSetLineWidth, ...DepthBias, ...DepthBounds), which go in other registers.
static u64 vk_call(u64 fn, const u64* a, bool floats) {
    if (floats) {
        double d[3];
        memcpy(d, a + 1, sizeof d);
        return ((u64(*)(u64, double, double, double))fn)(a[0], d[0], d[1], d[2]);
    }
    typedef u64 (*Fn)(u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64);
    return ((Fn)fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13], a[14], a[15]);
}

// For the message about a crash.
static std::mutex g_vk_names_mu;
static std::map<u64, std::string> g_vk_names;
static const char* vulkan_name(u64 fn) {
    std::unique_lock<std::mutex> lk(g_vk_names_mu, std::try_to_lock);
    auto it = lk ? g_vk_names.find(fn) : g_vk_names.end();
    return !lk || it == g_vk_names.end() ? "none" : it->second.c_str();
}
