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
