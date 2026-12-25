// Android's Vulkan driver (vulkan.x86dbt.so) for guests of dbt.exe: SwiftShader on the host does
// the work, see linux_vulkan.inc. Here are the parts that only Android has: images in graphics
// buffers, which are mapped and drawn into directly, and sync files, which are always signalled
// because everything is waited for before one is given out.
#define VK_USE_PLATFORM_ANDROID_KHR
#include <android/hardware_buffer.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/system_properties.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

typedef struct { int version, fds, ints; int data[]; } NativeHandle;
const NativeHandle *AHardwareBuffer_getNativeHandle(const AHardwareBuffer *);

static uint64_t host_call(int fn, const uint64_t *args, int floats);
static uint64_t float_bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
#include "vulkan-icd.inc"

static uint64_t host_fns[HOST_COUNT];
static VkInstance the_instance;
static uint64_t host_call(int fn, const uint64_t *args, int floats) {
    uint64_t f = __atomic_load_n(&host_fns[fn], __ATOMIC_RELAXED);
    if (!f) {
        f = (uint64_t)syscall(0x7748, the_instance, host_names[fn]);
        if (!f) return (uint64_t)(int64_t)VK_ERROR_EXTENSION_NOT_PRESENT;
        __atomic_store_n(&host_fns[fn], f, __ATOMIC_RELAXED);
    }
    return (uint64_t)syscall(0x7747, f, args, floats);
}

// ---- Buffers ----
// What a memory object or image of ours was made from, to undo it.
typedef struct Mapped { struct Mapped *next; uint64_t key; void *p; size_t size; VkDeviceMemory memory; } Mapped;
static Mapped *mapped;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static void remember(uint64_t key, void *p, size_t size, VkDeviceMemory memory) {
    Mapped *m = malloc(sizeof *m);
    *m = (Mapped){NULL, key, p, size, memory};
    pthread_mutex_lock(&mu);
    m->next = mapped;
    mapped = m;
    pthread_mutex_unlock(&mu);
}
static int forget(uint64_t key, Mapped *out) {
    int found = 0;
    pthread_mutex_lock(&mu);
    for (Mapped **m = &mapped; *m; m = &(*m)->next) if ((*m)->key == key) { Mapped *x = *m; *out = *x; *m = x->next; free(x); found = 1; break; }
    pthread_mutex_unlock(&mu);
    return found;
}
static void *map_handle(const NativeHandle *h, size_t *size) { // the first descriptor is the buffer
    if (!h || h->fds < 1) return NULL;
    off_t n = lseek(h->data[0], 0, SEEK_END);
    if (n <= 0) return NULL;
    void *p = mmap(NULL, (size_t)n, PROT_READ | PROT_WRITE, MAP_SHARED, h->data[0], 0);
    *size = ((size_t)n + 4095) & ~4095ul;
    return p == MAP_FAILED ? NULL : p;
}
static void *find(const void *chain, VkStructureType type) {
    for (VkBaseOutStructure *s = (VkBaseOutStructure *)chain; s; s = s->pNext) if (s->sType == type) return s;
    return NULL;
}
static VkResult import_pointer(VkDevice d, void *p, size_t size, VkDeviceMemory *out) {
    VkImportMemoryHostPointerInfoEXT host = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, NULL, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, p};
    VkMemoryAllocateInfo a = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &host, size, 0};
    return fwd_vkAllocateMemory(d, &a, NULL, out);
}

// VK_ANDROID_native_buffer, between Android's Vulkan loader and drivers.
#define NATIVE_BUFFER ((VkStructureType)1000010000)
#define SWAPCHAIN_IMAGE ((VkStructureType)1000010001)
#define PRESENTATION_PROPERTIES ((VkStructureType)1000010002)
typedef struct { VkStructureType sType; const void *pNext; const NativeHandle *handle; int stride, format, usage; } NativeBuffer;
typedef struct { VkStructureType sType; void *pNext; VkBool32 shared; } PresentationProperties;

static VkFormat ahb_format(uint32_t f) {
    switch (f) {
    case AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM: case AHARDWAREBUFFER_FORMAT_R8G8B8X8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
    case 5: return VK_FORMAT_B8G8R8A8_UNORM; // HAL_PIXEL_FORMAT_BGRA_8888
    case AHARDWAREBUFFER_FORMAT_R5G6B5_UNORM: return VK_FORMAT_R5G6B5_UNORM_PACK16;
    case AHARDWAREBUFFER_FORMAT_R16G16B16A16_FLOAT: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case AHARDWAREBUFFER_FORMAT_R10G10B10A2_UNORM: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case 0x38: return VK_FORMAT_R8_UNORM;
    case AHARDWAREBUFFER_FORMAT_Y8Cb8Cr8_420: case 0x11: return VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
    }
    return VK_FORMAT_UNDEFINED;
}

#define OWN(ret, name, ...) static VKAPI_ATTR ret VKAPI_CALL my_##name(__VA_ARGS__)

OWN(VkResult, vkCreateImage, VkDevice d, const VkImageCreateInfo *info, const VkAllocationCallbacks *a, VkImage *image) {
    VkImageCreateInfo i = *info;
    NativeBuffer *nb = find(i.pNext, NATIVE_BUFFER);
    VkExternalMemoryImageCreateInfo *ext = find(i.pNext, VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO);
    VkExternalFormatANDROID *ef = find(i.pNext, VK_STRUCTURE_TYPE_EXTERNAL_FORMAT_ANDROID);
    if (ef && ef->externalFormat && i.format == VK_FORMAT_UNDEFINED) i.format = (VkFormat)ef->externalFormat;
    VkExternalMemoryImageCreateInfo late = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, i.pNext, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};
    if (!nb && !ext && (find(i.pNext, VK_STRUCTURE_TYPE_IMAGE_SWAPCHAIN_CREATE_INFO_KHR) || find(i.pNext, SWAPCHAIN_IMAGE))) i.pNext = &late; // gets its buffer in vkBindImageMemory2
    if (!nb) {
        VkExternalMemoryHandleTypeFlags was = 0;
        if (ext) { was = ext->handleTypes; if (was & VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID) ext->handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT; }
        VkResult r = fwd_vkCreateImage(d, &i, a, image);
        if (ext) ext->handleTypes = was;
        return r;
    }
    size_t size;
    void *p = map_handle(nb->handle, &size);
    if (!p) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    VkExternalMemoryImageCreateInfo host = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, NULL, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};
    VkImageFormatListCreateInfo *list = find(i.pNext, VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO), copy;
    i.pNext = &host;
    if (list) { copy = *list; copy.pNext = NULL; host.pNext = &copy; }
    VkResult r = fwd_vkCreateImage(d, &i, a, image);
    VkDeviceMemory m;
    if (!r) {
        r = import_pointer(d, p, size, &m);
        if (!r) r = fwd_vkBindImageMemory(d, *image, m, 0);
        if (r) fwd_vkDestroyImage(d, *image, a);
    }
    if (r) { munmap(p, size); return r; }
    remember((uint64_t)*image, p, size, m);
    return r;
}
static VkResult bind_native(VkDevice d, VkImage image, const NativeBuffer *nb) {
    size_t size;
    VkDeviceMemory m;
    void *p = map_handle(nb->handle, &size);
    if (!p) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    VkResult r = import_pointer(d, p, size, &m);
    if (!r) r = fwd_vkBindImageMemory(d, image, m, 0);
    if (r) munmap(p, size); else remember((uint64_t)image, p, size, m);
    return r;
}
OWN(VkResult, vkBindImageMemory2, VkDevice d, uint32_t n, const VkBindImageMemoryInfo *infos) {
    for (uint32_t i = 0; i < n; i++) {
        NativeBuffer *nb = find(infos[i].pNext, NATIVE_BUFFER);
        VkResult r = nb ? bind_native(d, infos[i].image, nb) : fwd_vkBindImageMemory2(d, 1, &infos[i]);
        if (r) return r;
    }
    return VK_SUCCESS;
}
OWN(void, vkDestroyImage, VkDevice d, VkImage image, const VkAllocationCallbacks *a) {
    Mapped m;
    fwd_vkDestroyImage(d, image, a);
    if (image && forget((uint64_t)image, &m)) { fwd_vkFreeMemory(d, m.memory, a); munmap(m.p, m.size); }
}
OWN(VkResult, vkAllocateMemory, VkDevice d, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *a, VkDeviceMemory *memory) {
    VkImportAndroidHardwareBufferInfoANDROID *in = find(info->pNext, VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID);
    if (!in) {
        VkExportMemoryAllocateInfo *ex = find(info->pNext, VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO);
        VkExternalMemoryHandleTypeFlags was = 0;
        if (ex) { was = ex->handleTypes; ex->handleTypes = 0; }
        VkResult r = fwd_vkAllocateMemory(d, info, a, memory);
        if (ex) ex->handleTypes = was;
        return r;
    }
    size_t size;
    void *p = map_handle(AHardwareBuffer_getNativeHandle(in->buffer), &size);
    if (!p) return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    VkResult r = import_pointer(d, p, size, memory);
    if (r) munmap(p, size); else remember((uint64_t)*memory, p, size, VK_NULL_HANDLE);
    return r;
}
OWN(void, vkFreeMemory, VkDevice d, VkDeviceMemory memory, const VkAllocationCallbacks *a) {
    Mapped m;
    fwd_vkFreeMemory(d, memory, a);
    if (memory && forget((uint64_t)memory, &m)) munmap(m.p, m.size);
}
static VKAPI_ATTR VkResult VKAPI_CALL my_vkGetAndroidHardwareBufferPropertiesANDROID(VkDevice d, const AHardwareBuffer *b, VkAndroidHardwareBufferPropertiesANDROID *out) {
    const NativeHandle *h = AHardwareBuffer_getNativeHandle(b);
    off_t n = h && h->fds ? lseek(h->data[0], 0, SEEK_END) : -1;
    if (n <= 0) return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    (void)d;
    out->allocationSize = ((VkDeviceSize)n + 4095) & ~4095ul;
    out->memoryTypeBits = 1; // SwiftShader has one type
    AHardwareBuffer_Desc desc;
    AHardwareBuffer_describe(b, &desc);
    VkAndroidHardwareBufferFormatPropertiesANDROID *f = find(out->pNext, VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID);
    if (f) {
        f->format = ahb_format(desc.format);
        f->externalFormat = f->format ? (uint64_t)f->format : desc.format;
        f->formatFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
                            VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_MIDPOINT_CHROMA_SAMPLES_BIT;
        memset(&f->samplerYcbcrConversionComponents, 0, sizeof f->samplerYcbcrConversionComponents);
        int yuv = f->format == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
        f->suggestedYcbcrModel = yuv ? VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_601 : VK_SAMPLER_YCBCR_MODEL_CONVERSION_RGB_IDENTITY;
        f->suggestedYcbcrRange = yuv ? VK_SAMPLER_YCBCR_RANGE_ITU_NARROW : VK_SAMPLER_YCBCR_RANGE_ITU_FULL;
        f->suggestedXChromaOffset = f->suggestedYChromaOffset = VK_CHROMA_LOCATION_MIDPOINT;
    }
    return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL my_vkGetMemoryAndroidHardwareBufferANDROID(VkDevice d, const VkMemoryGetAndroidHardwareBufferInfoANDROID *i, AHardwareBuffer **b) {
    (void)d; (void)i; (void)b;
    return VK_ERROR_OUT_OF_HOST_MEMORY; // memory is not made for export
}

// ---- Sync files ----
static void wait_fd(int fd) { // and close it
    if (fd < 0) return;
    struct pollfd p = {fd, POLLIN, 0};
    while (poll(&p, 1, 3000) < 0) {}
    close(fd);
}
static VkQueue a_queue(VkDevice d) { VkQueue q; fwd_vkGetDeviceQueue(d, 0, 0, &q); return q; }
static VkResult submit(VkQueue q, uint32_t waits, const VkSemaphore *wait, VkSemaphore signal, VkFence fence) {
    VkPipelineStageFlags stages[16];
    for (int i = 0; i < 16; i++) stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo s = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, waits > 16 ? 16 : waits, wait, stages, 0, NULL, signal ? 1 : 0, &signal};
    return fwd_vkQueueSubmit(q, 1, &s, fence);
}
static VKAPI_ATTR VkResult VKAPI_CALL my_vkAcquireImageANDROID(VkDevice d, VkImage image, int fd, VkSemaphore s, VkFence f) {
    (void)image;
    wait_fd(fd);
    return s || f ? submit(a_queue(d), 0, NULL, s, f) : VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL my_vkQueueSignalReleaseImageANDROID(VkQueue q, uint32_t n, const VkSemaphore *waits, VkImage image, int *fd) {
    (void)image;
    VkResult r = n ? submit(q, n, waits, VK_NULL_HANDLE, VK_NULL_HANDLE) : VK_SUCCESS;
    fwd_vkQueueWaitIdle(q);
    *fd = (int)syscall(0x774A); // some callers take -1 for a failure
    return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL my_vkGetSwapchainGrallocUsageANDROID(VkDevice d, VkFormat f, VkImageUsageFlags u, int *usage) {
    (void)d; (void)f; (void)u;
    *usage = 0x33 | 0x200 | 0x100; // software reads and writes often, render target, texture
    return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL my_vkGetSwapchainGrallocUsage2ANDROID(VkDevice d, VkFormat f, VkImageUsageFlags u, VkFlags s, uint64_t *consumer, uint64_t *producer) {
    (void)d; (void)f; (void)u; (void)s;
    *consumer = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE;
    *producer = AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT | AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN;
    return VK_SUCCESS;
}
OWN(VkResult, vkCreateSemaphore, VkDevice d, const VkSemaphoreCreateInfo *i, const VkAllocationCallbacks *a, VkSemaphore *s) {
    VkSemaphoreTypeCreateInfo *type = find(i->pNext, VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO), copy;
    VkSemaphoreCreateInfo n = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, NULL, i->flags};
    if (type) { copy = *type; copy.pNext = NULL; n.pNext = &copy; }
    return fwd_vkCreateSemaphore(d, &n, a, s);
}
OWN(VkResult, vkCreateFence, VkDevice d, const VkFenceCreateInfo *i, const VkAllocationCallbacks *a, VkFence *f) {
    VkFenceCreateInfo n = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, i->flags};
    return fwd_vkCreateFence(d, &n, a, f);
}
OWN(VkResult, vkGetSemaphoreFdKHR, VkDevice d, const VkSemaphoreGetFdInfoKHR *i, int *fd) {
    VkQueue q = a_queue(d);
    VkResult r = submit(q, 1, &i->semaphore, VK_NULL_HANDLE, VK_NULL_HANDLE);
    fwd_vkQueueWaitIdle(q);
    *fd = (int)syscall(0x774A); // some callers take -1 for a failure
    return r;
}
OWN(VkResult, vkImportSemaphoreFdKHR, VkDevice d, const VkImportSemaphoreFdInfoKHR *i) { wait_fd(i->fd); return submit(a_queue(d), 0, NULL, i->semaphore, VK_NULL_HANDLE); }
OWN(VkResult, vkGetFenceFdKHR, VkDevice d, const VkFenceGetFdInfoKHR *i, int *fd) {
    VkResult r = fwd_vkWaitForFences(d, 1, &i->fence, VK_TRUE, ~0ull);
    fwd_vkResetFences(d, 1, &i->fence);
    *fd = (int)syscall(0x774A); // some callers take -1 for a failure
    return r;
}
OWN(VkResult, vkImportFenceFdKHR, VkDevice d, const VkImportFenceFdInfoKHR *i) { wait_fd(i->fd); return submit(a_queue(d), 0, NULL, VK_NULL_HANDLE, i->fence); }
OWN(void, vkGetPhysicalDeviceExternalSemaphoreProperties, VkPhysicalDevice p, const VkPhysicalDeviceExternalSemaphoreInfo *i, VkExternalSemaphoreProperties *o) {
    (void)p;
    int ok = i->handleType == VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
    o->exportFromImportedHandleTypes = o->compatibleHandleTypes = ok ? VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT : 0;
    o->externalSemaphoreFeatures = ok ? VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT : 0;
}
OWN(void, vkGetPhysicalDeviceExternalFenceProperties, VkPhysicalDevice p, const VkPhysicalDeviceExternalFenceInfo *i, VkExternalFenceProperties *o) {
    (void)p;
    int ok = i->handleType == VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT;
    o->exportFromImportedHandleTypes = o->compatibleHandleTypes = ok ? VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT : 0;
    o->externalFenceFeatures = ok ? VK_EXTERNAL_FENCE_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_FENCE_FEATURE_IMPORTABLE_BIT : 0;
}

// ---- What there is ----
OWN(VkResult, vkGetPhysicalDeviceImageFormatProperties2, VkPhysicalDevice p, const VkPhysicalDeviceImageFormatInfo2 *info, VkImageFormatProperties2 *out) {
    VkPhysicalDeviceExternalImageFormatInfo *e = find(info->pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO);
    int ahb = e && e->handleType == VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
    if (ahb) e->handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    VkResult r = fwd_vkGetPhysicalDeviceImageFormatProperties2(p, info, out);
    if (!ahb) return r;
    e->handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
    VkExternalImageFormatProperties *x = find(out->pNext, VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES);
    if (x) x->externalMemoryProperties = (VkExternalMemoryProperties){VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT | VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT | VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT, e->handleType, e->handleType};
    VkAndroidHardwareBufferUsageANDROID *u = find(out->pNext, VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_USAGE_ANDROID);
    if (u) u->androidHardwareBufferUsage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT;
    return r;
}
OWN(void, vkGetPhysicalDeviceProperties2, VkPhysicalDevice p, VkPhysicalDeviceProperties2 *out) {
    PresentationProperties *x = find(out->pNext, PRESENTATION_PROPERTIES);
    VkBaseOutStructure *before = (VkBaseOutStructure *)out;
    while (x && before->pNext != (VkBaseOutStructure *)x) before = before->pNext;
    if (x) before->pNext = x->pNext; // the host does not know it
    fwd_vkGetPhysicalDeviceProperties2(p, out);
    if (x) { before->pNext = (VkBaseOutStructure *)x; x->shared = VK_FALSE; }
}
static const char *const added[] = {"VK_ANDROID_native_buffer", "VK_ANDROID_external_memory_android_hardware_buffer", "VK_KHR_external_semaphore_fd", "VK_KHR_external_fence_fd"};
#define ADDED (sizeof added / sizeof *added)
static int hidden(const char *n) { return strstr(n, "swapchain") || strstr(n, "surface") || strstr(n, "win32") || strstr(n, "WIN32"); }
static VkResult list(uint32_t have, const VkExtensionProperties *all, int device, uint32_t *n, VkExtensionProperties *out) {
    uint32_t k = 0, room = out ? *n : ~0u;
    for (uint32_t i = 0; i < have; i++) if (!hidden(all[i].extensionName)) { if (k >= room) return VK_INCOMPLETE; if (out) out[k] = all[i]; k++; }
    for (uint32_t i = 0; device && i < ADDED; i++) { if (k >= room) return VK_INCOMPLETE; if (out) { strcpy(out[k].extensionName, added[i]); out[k].specVersion = i ? 3 : 8; } k++; }
    *n = k;
    return VK_SUCCESS;
}
OWN(VkResult, vkEnumerateDeviceExtensionProperties, VkPhysicalDevice p, const char *layer, uint32_t *n, VkExtensionProperties *out) {
    VkExtensionProperties all[256];
    uint32_t have = 256;
    fwd_vkEnumerateDeviceExtensionProperties(p, layer, &have, all);
    return list(have, all, 1, n, out);
}
OWN(VkResult, vkEnumerateInstanceExtensionProperties, const char *layer, uint32_t *n, VkExtensionProperties *out) {
    VkExtensionProperties all[64];
    uint32_t have = 64;
    fwd_vkEnumerateInstanceExtensionProperties(layer, &have, all);
    return list(have, all, 0, n, out);
}
OWN(VkResult, vkCreateInstance, const VkInstanceCreateInfo *info, const VkAllocationCallbacks *a, VkInstance *out) {
    VkInstanceCreateInfo i = *info;
    const char *names[64];
    uint32_t n = 0;
    for (uint32_t k = 0; k < i.enabledExtensionCount && n < 64; k++) if (!hidden(i.ppEnabledExtensionNames[k])) names[n++] = i.ppEnabledExtensionNames[k];
    i.enabledExtensionCount = n; i.ppEnabledExtensionNames = names;
    i.pNext = NULL;
    VkResult r = fwd_vkCreateInstance(&i, a, out);
    if (!r) the_instance = *out;
    return r;
}
// Without a graphics card that knows Vulkan there is only the processor (SwiftShader). Programs take Vulkan before OpenGL
// ES when there is any, and the latter is drawn by the card: so they are told that there is none. Flutter does that.
static int no_card(void) {
    static int known = -1;
    char v[PROP_VALUE_MAX] = "";
    if (known < 0) known = __system_property_get("ro.x86dbt.vulkan", v) > 0 && !strcmp(v, "none");
    return known;
}
OWN(VkResult, vkEnumeratePhysicalDevices, VkInstance i, uint32_t *n, VkPhysicalDevice *out) {
    if (no_card()) { *n = 0; return VK_SUCCESS; }
    return fwd_vkEnumeratePhysicalDevices(i, n, out);
}
OWN(VkResult, vkEnumeratePhysicalDeviceGroups, VkInstance i, uint32_t *n, VkPhysicalDeviceGroupProperties *out) {
    if (no_card()) { *n = 0; return VK_SUCCESS; }
    return fwd_vkEnumeratePhysicalDeviceGroups(i, n, out);
}
OWN(VkResult, vkCreateDevice, VkPhysicalDevice p, const VkDeviceCreateInfo *info, const VkAllocationCallbacks *a, VkDevice *out) {
    VkDeviceCreateInfo i = *info;
    const char *names[256];
    uint32_t n = 0;
    for (uint32_t k = 0; k < i.enabledExtensionCount && n < 254; k++) {
        int ours = hidden(i.ppEnabledExtensionNames[k]);
        for (uint32_t j = 0; j < ADDED; j++) ours |= !strcmp(i.ppEnabledExtensionNames[k], added[j]);
        if (!ours && strcmp(i.ppEnabledExtensionNames[k], "VK_EXT_external_memory_host")) names[n++] = i.ppEnabledExtensionNames[k];
    }
    names[n++] = "VK_EXT_external_memory_host";
    i.enabledExtensionCount = n; i.ppEnabledExtensionNames = names;
    return fwd_vkCreateDevice(p, &i, a, out);
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL my_vkGetInstanceProcAddr(VkInstance i, const char *name);
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL my_vkGetDeviceProcAddr(VkDevice d, const char *name) { (void)d; return my_vkGetInstanceProcAddr(the_instance, name); }
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL my_vkGetInstanceProcAddr(VkInstance i, const char *name) {
#define MINE(f) {#f, (PFN_vkVoidFunction)my_##f}
    static const struct { const char *name; PFN_vkVoidFunction f; } mine[] = {
        MINE(vkGetInstanceProcAddr), MINE(vkGetDeviceProcAddr), MINE(vkCreateInstance), MINE(vkCreateDevice), MINE(vkEnumeratePhysicalDevices), MINE(vkEnumeratePhysicalDeviceGroups),
        {"vkEnumeratePhysicalDeviceGroupsKHR", (PFN_vkVoidFunction)my_vkEnumeratePhysicalDeviceGroups}, MINE(vkEnumerateInstanceExtensionProperties),
        MINE(vkEnumerateDeviceExtensionProperties), MINE(vkCreateImage), MINE(vkDestroyImage), MINE(vkBindImageMemory2), {"vkBindImageMemory2KHR", (PFN_vkVoidFunction)my_vkBindImageMemory2}, MINE(vkAllocateMemory), MINE(vkFreeMemory),
        MINE(vkGetAndroidHardwareBufferPropertiesANDROID), MINE(vkGetMemoryAndroidHardwareBufferANDROID), MINE(vkAcquireImageANDROID),
        MINE(vkQueueSignalReleaseImageANDROID), MINE(vkGetSwapchainGrallocUsageANDROID), MINE(vkGetSwapchainGrallocUsage2ANDROID),
        MINE(vkCreateSemaphore), MINE(vkCreateFence), MINE(vkGetSemaphoreFdKHR), MINE(vkImportSemaphoreFdKHR), MINE(vkGetFenceFdKHR), MINE(vkImportFenceFdKHR),
        MINE(vkGetPhysicalDeviceExternalSemaphoreProperties), MINE(vkGetPhysicalDeviceExternalFenceProperties),
        MINE(vkGetPhysicalDeviceImageFormatProperties2), MINE(vkGetPhysicalDeviceProperties2),
        {"vkGetPhysicalDeviceExternalSemaphorePropertiesKHR", (PFN_vkVoidFunction)my_vkGetPhysicalDeviceExternalSemaphoreProperties},
        {"vkGetPhysicalDeviceExternalFencePropertiesKHR", (PFN_vkVoidFunction)my_vkGetPhysicalDeviceExternalFenceProperties},
        {"vkGetPhysicalDeviceImageFormatProperties2KHR", (PFN_vkVoidFunction)my_vkGetPhysicalDeviceImageFormatProperties2},
        {"vkGetPhysicalDeviceProperties2KHR", (PFN_vkVoidFunction)my_vkGetPhysicalDeviceProperties2},
    };
    if (i) the_instance = i;
    if (!name) return NULL;
    for (size_t k = 0; k < sizeof mine / sizeof *mine; k++) if (!strcmp(name, mine[k].name)) return mine[k].f;
    if (hidden(name) || strstr(name, "Swapchain") || strstr(name, "Surface")) return NULL;
    for (size_t k = 0; k < HOST_COUNT; k++) if (!strcmp(name, forwards[k].name)) return syscall(0x7748, the_instance, name) ? forwards[k].f : NULL;
    return NULL;
}

// ---- The module, as Android's hwvulkan.h has it ----
struct Module;
struct Device;
typedef struct { int (*open)(const struct Module *, const char *, struct Device **); } Methods;
typedef struct Module { uint32_t tag; uint16_t api, hal; const char *id, *name, *author; Methods *methods; void *dso; uint64_t reserved[25]; } Module;
typedef struct Device {
    uint32_t tag, version; const Module *module; uint64_t reserved[12]; int (*close)(struct Device *);
    PFN_vkEnumerateInstanceExtensionProperties extensions; PFN_vkCreateInstance create; PFN_vkGetInstanceProcAddr get;
} Device;
static int close_device(Device *d) { (void)d; return 0; }
static int open_device(const Module *m, const char *id, Device **out) {
    static Device d = {0x48574454, 0x00010000, NULL, {0}, close_device, my_vkEnumerateInstanceExtensionProperties, my_vkCreateInstance, my_vkGetInstanceProcAddr};
    if (strcmp(id, "vk0")) return -2;
    d.module = m;
    *out = &d;
    return 0;
}
static Methods methods = {open_device};
__attribute__((visibility("default"))) Module HMI = {0x48574D54, 1, 0x100, "vulkan", "SwiftShader on the host", "x86dbt", &methods, NULL, {0}};
