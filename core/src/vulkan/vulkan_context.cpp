#include "vulkan/vulkan_context.hpp"

#if defined(TONEMAP_ENABLE_VULKAN)

#include "dsp/dsp_internal.hpp"
#include "vulkan/embedded_shaders.hpp"

#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#ifndef VKFFT_BACKEND
#define VKFFT_BACKEND 0
#endif
#include <VkFFT/vkFFT.h>
#include <glslang/Include/glslang_c_interface.h>
#include <glslang/Public/resource_limits_c.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace tonemap::dsp::vk::detail {

struct CachedFftPlan {
    VkFFTApplication app{};
    VkBuffer bound_buf = VK_NULL_HANDLE;
    uint64_t buf_size = 0;
    uint64_t lru_tick = 0;
    bool initialized = false;
};

void CachedFftPlanDeleter::operator()(CachedFftPlan* p) const noexcept {
    delete p;
}

namespace {

std::atomic<bool> g_gpu_enabled{true};
std::atomic<uint8_t> g_preference{static_cast<uint8_t>(ComputePreference::Auto)};
std::atomic<bool> g_context_initialized{false};

std::string to_lower_ascii(const char* s) {
    std::string out;
    if (!s) return out;
    while (*s) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*s++))));
    }
    return out;
}

bool is_software_or_wrapper_device(const VkPhysicalDeviceProperties& props) {
    if (props.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU &&
        props.deviceType != VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) {
        return true;
    }
    const std::string name = to_lower_ascii(props.deviceName);
    static constexpr const char* kBlockedSubstrings[] = {
        "microsoft direct3d12",
        "microsoft basic render",
        "llvmpipe",
        "lavapipe",
        "swiftshader",
        "software",
        "warp",
        "dozen",
    };
    for (const char* sub : kBlockedSubstrings) {
        if (name.find(sub) != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::vector<uint32_t> compile_glsl_compute_to_spv(const char* glsl_source) {
    glslang_input_t input{};
    input.language = GLSLANG_SOURCE_GLSL;
    input.stage = GLSLANG_STAGE_COMPUTE;
    input.client = GLSLANG_CLIENT_VULKAN;
    input.client_version = GLSLANG_TARGET_VULKAN_1_1;
    input.target_language = GLSLANG_TARGET_SPV;
    input.target_language_version = GLSLANG_TARGET_SPV_1_3;
    input.code = glsl_source;
    input.default_version = 450;
    input.default_profile = GLSLANG_NO_PROFILE;
    input.force_default_version_and_profile = 0;
    input.forward_compatible = 0;
    input.messages = GLSLANG_MSG_DEFAULT_BIT;
    input.resource = glslang_default_resource();

    glslang_shader_t* shader = glslang_shader_create(&input);
    if (!shader) throw std::runtime_error("glslang_shader_create failed");
    struct ShaderGuard {
        glslang_shader_t* s;
        ~ShaderGuard() { if (s) glslang_shader_delete(s); }
    } sguard{shader};

    if (!glslang_shader_preprocess(shader, &input)) {
        throw std::runtime_error("GLSL preprocess failed");
    }
    if (!glslang_shader_parse(shader, &input)) {
        throw std::runtime_error("GLSL parse failed");
    }

    glslang_program_t* program = glslang_program_create();
    if (!program) throw std::runtime_error("glslang_program_create failed");
    struct ProgramGuard {
        glslang_program_t* p;
        ~ProgramGuard() { if (p) glslang_program_delete(p); }
    } pguard{program};

    glslang_program_add_shader(program, shader);
    if (!glslang_program_link(program, GLSLANG_MSG_SPV_RULES_BIT | GLSLANG_MSG_VULKAN_RULES_BIT)) {
        throw std::runtime_error("GLSL link failed");
    }
    glslang_program_SPIRV_generate(program, GLSLANG_STAGE_COMPUTE);
    const size_t word_count = glslang_program_SPIRV_get_size(program);
    if (word_count == 0) {
        throw std::runtime_error("GLSL produced empty SPIR-V");
    }
    std::vector<uint32_t> spv(word_count);
    glslang_program_SPIRV_get(program, spv.data());
    return spv;
}

}  // namespace

VulkanContext::VulkanContext() {
    g_context_initialized.store(true, std::memory_order_release);
    try {
        init(preference());
    } catch (...) {
        teardown();
        available_.store(false, std::memory_order_release);
        std::lock_guard<std::mutex> lk(info_mutex_);
        info_ = ComputeBackendInfo{};
    }
}

VulkanContext::~VulkanContext() {
    shutdown();
}

ComputeBackendInfo VulkanContext::backend_info() const {
    if (!available_.load(std::memory_order_acquire) ||
        device_lost_.load(std::memory_order_acquire) ||
        !g_gpu_enabled.load(std::memory_order_acquire)) {
        return ComputeBackendInfo{};
    }
    std::lock_guard<std::mutex> lk(info_mutex_);
    return info_;
}

std::vector<ComputeBackendInfo> VulkanContext::available_devices() const {
    std::lock_guard<std::mutex> lk(info_mutex_);
    return available_devices_;
}

bool VulkanContext::ready() const noexcept {
    return available_.load(std::memory_order_acquire) &&
        !device_lost_.load(std::memory_order_acquire) &&
        g_gpu_enabled.load(std::memory_order_acquire);
}

void VulkanContext::set_enabled(bool enabled) noexcept {
    g_gpu_enabled.store(enabled, std::memory_order_release);
    g_preference.store(
        static_cast<uint8_t>(enabled ? ComputePreference::Auto : ComputePreference::Cpu),
        std::memory_order_release);
}

bool VulkanContext::is_enabled() noexcept {
    return g_gpu_enabled.load(std::memory_order_acquire);
}

ComputePreference VulkanContext::preference() noexcept {
    return static_cast<ComputePreference>(g_preference.load(std::memory_order_acquire));
}

void VulkanContext::set_preference(ComputePreference pref) {
    std::lock_guard<std::mutex> lock(submit_mutex_);
    g_preference.store(static_cast<uint8_t>(pref), std::memory_order_release);
    if (pref == ComputePreference::Cpu) {
        g_gpu_enabled.store(false, std::memory_order_release);
        return;
    }

    g_gpu_enabled.store(true, std::memory_order_release);

    // Check whether the currently active Vulkan physical device already matches `pref`.
    bool already_matches = false;
    if (available_.load(std::memory_order_acquire) && !device_lost_.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> il(info_mutex_);
        if (pref == ComputePreference::VulkanDiscrete) {
            already_matches = (info_.kind == ComputeBackendKind::VulkanDiscrete);
        } else if (pref == ComputePreference::VulkanIntegrated) {
            already_matches = (info_.kind == ComputeBackendKind::VulkanIntegrated);
        } else {
            bool has_discrete = false;
            for (const auto& d : available_devices_) {
                if (d.kind == ComputeBackendKind::VulkanDiscrete) {
                    has_discrete = true;
                    break;
                }
            }
            already_matches = has_discrete
                ? (info_.kind == ComputeBackendKind::VulkanDiscrete)
                : (info_.kind == ComputeBackendKind::VulkanIntegrated);
        }
    }
    if (already_matches) return;

    teardown();
    device_lost_.store(false, std::memory_order_release);
    try {
        init(pref);
    } catch (...) {
        teardown();
        std::lock_guard<std::mutex> il(info_mutex_);
        info_ = ComputeBackendInfo{};
    }
}

void VulkanContext::mark_device_lost() noexcept {
    device_lost_.store(true, std::memory_order_release);
}

namespace {

std::filesystem::path pipeline_cache_path() noexcept {
    try {
#if defined(_WIN32)
        char* local_app = nullptr;
        size_t len = 0;
        if (_dupenv_s(&local_app, &len, "LOCALAPPDATA") == 0 && local_app != nullptr && local_app[0] != '\0') {
            std::filesystem::path dir(local_app);
            std::free(local_app);
            return dir / "Tonemap" / "vk_pipeline.cache";
        }
        if (local_app != nullptr) std::free(local_app);
#else
        if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg && xdg[0] != '\0') {
            return std::filesystem::path(xdg) / "tonemap" / "vk_pipeline.cache";
        }
        if (const char* home = std::getenv("HOME"); home && home[0] != '\0') {
            return std::filesystem::path(home) / ".cache" / "tonemap" / "vk_pipeline.cache";
        }
#endif
    } catch (...) {
    }
    return {};
}

std::vector<uint8_t> load_pipeline_cache_bytes(const std::filesystem::path& p) noexcept {
    if (p.empty()) return {};
    try {
        std::error_code ec;
        const auto sz = std::filesystem::file_size(p, ec);
        if (ec || sz < 16u || sz > 64ULL * 1024ULL * 1024ULL) return {};
        std::ifstream ifs(p, std::ios::binary);
        if (!ifs) return {};
        std::vector<uint8_t> data(static_cast<size_t>(sz));
        if (!ifs.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(sz))) {
            return {};
        }
        return data;
    } catch (...) {
        return {};
    }
}

}  // namespace

void VulkanContext::save_pipeline_cache() const noexcept {
    if (device_ == VK_NULL_HANDLE || pipe_cache_ == VK_NULL_HANDLE) return;
    const auto path = pipeline_cache_path();
    if (path.empty()) return;
    try {
        size_t sz = 0;
        if (vkGetPipelineCacheData(device_, pipe_cache_, &sz, nullptr) != VK_SUCCESS || sz < 16u ||
            sz > 64ULL * 1024ULL * 1024ULL) {
            return;
        }
        std::vector<uint8_t> data(sz);
        if (vkGetPipelineCacheData(device_, pipe_cache_, &sz, data.data()) != VK_SUCCESS || sz < 16u) {
            return;
        }
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) return;
        const auto tmp = path.parent_path() / "vk_pipeline.cache.tmp";
        {
            std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
            if (!ofs) return;
            ofs.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(sz));
            if (!ofs.good()) return;
        }
        std::filesystem::rename(tmp, path, ec);
        if (ec) {
            std::filesystem::remove(path, ec);
            ec.clear();
            std::filesystem::rename(tmp, path, ec);
        }
    } catch (...) {
    }
}

void VulkanContext::prewarm() {
    if (!ready()) return;
    std::lock_guard<std::mutex> lock(submit_mutex_);
    if (!ready()) return;
    try {
        // Pre-allocate persistent host staging buffers so the first song upload & tile readback
        // incur zero driver page-table allocation jitter.
        ensure_staging_in(16ULL * 1024u * 1024u);
        ensure_staging_out(4ULL * 1024u * 1024u);

        // Pre-allocate working FFT buffers so common Wavelet (fine/zoom/coarse) & 2D-Reassigned STFT
        // plans bind to their final VkBuffer handles and never trigger cold glslang compilation.
        ensure_device_buf(bufs.fft_0, 20ULL * 1024u * 1024u);
        ensure_device_buf(bufs.fft_1, 12ULL * 1024u * 1024u);
        ensure_device_buf(bufs.fft_2, 12ULL * 1024u * 1024u);

        // Wavelet fine/zoom (512 & 1024 with 2D halo) + LOD 0 Direct-FFT (48k & 96k)
        (void)get_r2c_plan(1024u, 512u, 0u, bufs.fft_0);
        (void)get_r2c_plan(1024u, 1024u, 0u, bufs.fft_0);
        (void)get_r2c_plan(16384u, 256u, 0u, bufs.fft_0);
        (void)get_r2c_plan(32768u, 128u, 0u, bufs.fft_0);

        // Default 48 kHz STFT 2D Reassignment (3 concurrent g/dg/tg slots) so pressing T is instantaneous
        (void)get_r2c_plan(4096u, 512u, 0u, bufs.fft_0);
        (void)get_r2c_plan(4096u, 512u, 1u, bufs.fft_1);
        (void)get_r2c_plan(4096u, 512u, 2u, bufs.fft_2);

        // Flush newly compiled compute & VkFFT shaders to disk so next launch starts warm immediately.
        save_pipeline_cache();
    } catch (...) {
        // Best-effort pre-warm; any failure is harmless and falls back cleanly on demand.
    }
}

void VulkanContext::shutdown() noexcept {
    std::lock_guard<std::mutex> lock(submit_mutex_);
    teardown();
}

void VulkanContext::init(ComputePreference pref) {
    if (volkInitialize() != VK_SUCCESS) {
        return;
    }

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Tonemap";
    app.applicationVersion = VK_MAKE_VERSION(1, 1, 0);
    app.pEngineName = "TonemapDSP";
    app.engineVersion = VK_MAKE_VERSION(1, 1, 0);
    app.apiVersion = VK_API_VERSION_1_1;

    std::vector<const char*> instance_exts;
    VkInstanceCreateFlags inst_flags = 0;
#ifdef __APPLE__
    uint32_t ext_count = 0;
    if (vkEnumerateInstanceExtensionProperties(nullptr, &ext_count, nullptr) == VK_SUCCESS && ext_count > 0) {
        std::vector<VkExtensionProperties> exts(ext_count);
        vkEnumerateInstanceExtensionProperties(nullptr, &ext_count, exts.data());
        for (const auto& e : exts) {
            if (std::strcmp(e.extensionName, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) == 0) {
                instance_exts.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
                inst_flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
                break;
            }
        }
    }
#endif

    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.flags = inst_flags;
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = static_cast<uint32_t>(instance_exts.size());
    ici.ppEnabledExtensionNames = instance_exts.empty() ? nullptr : instance_exts.data();
    if (vkCreateInstance(&ici, nullptr, &instance_) != VK_SUCCESS) {
        return;
    }
    volkLoadInstanceOnly(instance_);

    uint32_t dev_count = 0;
    if (vkEnumeratePhysicalDevices(instance_, &dev_count, nullptr) != VK_SUCCESS || dev_count == 0) {
        teardown();
        return;
    }
    std::vector<VkPhysicalDevice> devs(dev_count);
    TONEMAP_VK_CHECK(vkEnumeratePhysicalDevices(instance_, &dev_count, devs.data()));

    // Enumerate all eligible hardware GPUs (Discrete > Integrated) and select per `pref`.
    VkPhysicalDevice best_dev = VK_NULL_HANDLE;
    uint32_t best_qf = 0;
    int best_tier = -1;  // 2 = discrete, 1 = integrated
    uint64_t best_vram = 0;
    VkPhysicalDeviceProperties best_props{};
    VkPhysicalDeviceMemoryProperties best_mem{};

    struct FoundDevice {
        int tier = 0;
        uint64_t vram = 0;
        ComputeBackendInfo info{};
    };
    std::vector<FoundDevice> found_devices;

    for (VkPhysicalDevice d : devs) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(d, &props);
        if (is_software_or_wrapper_device(props)) continue;
        if (props.apiVersion < VK_API_VERSION_1_1) continue;
        if (props.limits.maxStorageBufferRange < 128u * 1024u * 1024u) continue;
        if (props.limits.maxComputeWorkGroupInvocations < 256u) continue;
        if (props.limits.maxComputeWorkGroupCount[0] < 65535u) continue;

        uint32_t qf_count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(d, &qf_count, nullptr);
        if (qf_count == 0) continue;
        std::vector<VkQueueFamilyProperties> qfs(qf_count);
        vkGetPhysicalDeviceQueueFamilyProperties(d, &qf_count, qfs.data());

        int chosen_qf = -1;
        for (uint32_t i = 0; i < qf_count; ++i) {
            if ((qfs[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && !(qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                chosen_qf = static_cast<int>(i);
                break;
            }
        }
        if (chosen_qf < 0) {
            for (uint32_t i = 0; i < qf_count; ++i) {
                if (qfs[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
                    chosen_qf = static_cast<int>(i);
                    break;
                }
            }
        }
        if (chosen_qf < 0) continue;

        VkPhysicalDeviceMemoryProperties mp{};
        vkGetPhysicalDeviceMemoryProperties(d, &mp);
        uint64_t dev_vram = 0;
        for (uint32_t h = 0; h < mp.memoryHeapCount; ++h) {
            if (mp.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
                dev_vram = std::max(dev_vram, static_cast<uint64_t>(mp.memoryHeaps[h].size));
            }
        }

        const int tier = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) ? 2 : 1;
        ComputeBackendInfo cand_info{};
        cand_info.kind = (tier == 2) ? ComputeBackendKind::VulkanDiscrete : ComputeBackendKind::VulkanIntegrated;
        cand_info.device_name = props.deviceName;
        cand_info.api_version = std::to_string(VK_API_VERSION_MAJOR(props.apiVersion)) + "." +
            std::to_string(VK_API_VERSION_MINOR(props.apiVersion)) + "." +
            std::to_string(VK_API_VERSION_PATCH(props.apiVersion));
        found_devices.push_back(FoundDevice{tier, dev_vram, std::move(cand_info)});

        const bool allowed =
            (pref == ComputePreference::Auto) ||
            (pref == ComputePreference::VulkanDiscrete && tier == 2) ||
            (pref == ComputePreference::VulkanIntegrated && tier == 1);
        if (!allowed) continue;

        if (tier > best_tier || (tier == best_tier && dev_vram > best_vram)) {
            best_tier = tier;
            best_vram = dev_vram;
            best_dev = d;
            best_qf = static_cast<uint32_t>(chosen_qf);
            best_props = props;
            best_mem = mp;
        }
    }

    // Keep highest-VRAM representative per tier (Discrete first, then Integrated) for Settings UI
    std::sort(found_devices.begin(), found_devices.end(), [](const FoundDevice& a, const FoundDevice& b) {
        return (a.tier != b.tier) ? (a.tier > b.tier) : (a.vram > b.vram);
    });
    {
        std::vector<ComputeBackendInfo> dedup;
        bool seen_discrete = false;
        bool seen_integrated = false;
        for (const auto& fd : found_devices) {
            if (fd.info.kind == ComputeBackendKind::VulkanDiscrete && !seen_discrete) {
                seen_discrete = true;
                dedup.push_back(fd.info);
            } else if (fd.info.kind == ComputeBackendKind::VulkanIntegrated && !seen_integrated) {
                seen_integrated = true;
                dedup.push_back(fd.info);
            }
        }
        std::lock_guard<std::mutex> il(info_mutex_);
        available_devices_ = std::move(dedup);
    }

    if (best_dev == VK_NULL_HANDLE) {
        teardown();
        return;
    }

    phys_ = best_dev;
    queue_family_ = best_qf;
    max_compute_work_group_count_x_ = best_props.limits.maxComputeWorkGroupCount[0];
    mem_props_ = best_mem;

    std::vector<const char*> dev_exts;
#ifdef __APPLE__
    uint32_t dext_count = 0;
    if (vkEnumerateDeviceExtensionProperties(phys_, nullptr, &dext_count, nullptr) == VK_SUCCESS && dext_count > 0) {
        std::vector<VkExtensionProperties> dexts(dext_count);
        vkEnumerateDeviceExtensionProperties(phys_, nullptr, &dext_count, dexts.data());
        for (const auto& e : dexts) {
            if (std::strcmp(e.extensionName, "VK_KHR_portability_subset") == 0) {
                dev_exts.push_back("VK_KHR_portability_subset");
                break;
            }
        }
    }
#endif

    const float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = queue_family_;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;

    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = static_cast<uint32_t>(dev_exts.size());
    dci.ppEnabledExtensionNames = dev_exts.empty() ? nullptr : dev_exts.data();
    TONEMAP_VK_CHECK(vkCreateDevice(phys_, &dci, nullptr, &device_));
    volkLoadDevice(device_);
    vkGetDeviceQueue(device_, queue_family_, 0, &queue_);

    VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT | VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    cpci.queueFamilyIndex = queue_family_;
    TONEMAP_VK_CHECK(vkCreateCommandPool(device_, &cpci, nullptr, &cmd_pool_));

    // Allocate a single persistent primary command buffer once and reuse it across all submissions
    // via vkResetCommandPool, avoiding unbounded per-tile vkAllocateCommandBuffers handle growth.
    VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cbai.commandPool = cmd_pool_;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    TONEMAP_VK_CHECK(vkAllocateCommandBuffers(device_, &cbai, &cmd_));

    VkDescriptorPoolSize dps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2048};
    VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpci.maxSets = 256;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &dps;
    TONEMAP_VK_CHECK(vkCreateDescriptorPool(device_, &dpci, nullptr, &desc_pool_));

    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    TONEMAP_VK_CHECK(vkCreateFence(device_, &fci, nullptr, &fence_));

    // Load persisted Vulkan pipeline cache (driver validates vendorID/deviceID/pipelineCacheUUID automatically).
    {
        const auto cache_bytes = load_pipeline_cache_bytes(pipeline_cache_path());
        VkPipelineCacheCreateInfo pcci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        pcci.initialDataSize = cache_bytes.size();
        pcci.pInitialData = cache_bytes.empty() ? nullptr : cache_bytes.data();
        if (vkCreatePipelineCache(device_, &pcci, nullptr, &pipe_cache_) != VK_SUCCESS) {
            pcci.initialDataSize = 0;
            pcci.pInitialData = nullptr;
            (void)vkCreatePipelineCache(device_, &pcci, nullptr, &pipe_cache_);
        }
    }

    if (!glslang_initialize_process()) {
        throw std::runtime_error("glslang_initialize_process failed");
    }
    glslang_inited_ = true;

    pipes.stft_win = create_pipe(shader_stft_window_pad_glsl(), 4, 24);
    pipes.stft_mag = create_pipe(shader_stft_mag_mel_glsl(), 3, 36);
    pipes.multires_blend = create_pipe(shader_multires_blend_glsl(), 6, 48);
    pipes.reassign_2d = create_pipe(shader_stft_reassign_2d_glsl(), 6, 64);
    pipes.mel_fin = create_pipe(shader_mel_finalize_glsl(), 5, 28);
    pipes.decimate2 = create_pipe(shader_decimate2_glsl(), 3, 8);
    pipes.morlet_win = create_pipe(shader_morlet_window_glsl(), 4, 20);
    pipes.morlet_eval = create_pipe(shader_morlet_eval_glsl(), 7, 56);
    pipes.pcm_mix_slice = create_pipe(shader_pcm_mix_slice_glsl(), 2, 16);

    // Pre-upload constant 31-tap zero-phase FIR taps + tiny 256-byte dummy buffer
    const auto taps = tonemap::dsp::detail::make_decimate_fir_taps();
    ensure_device_buf(bufs.fir_taps, taps.size() * sizeof(float));
    ensure_device_buf(bufs.dummy, 256);
    {
        VkCommandBuffer cmd = begin_cmd();
        upload_buf(cmd, bufs.fir_taps, taps.data(), taps.size() * sizeof(float));
        vkCmdFillBuffer(cmd, bufs.dummy.buf, 0, bufs.dummy.size, 0u);
        submit_wait(cmd);
    }

    {
        std::lock_guard<std::mutex> il(info_mutex_);
        info_.kind = (best_tier == 2) ? ComputeBackendKind::VulkanDiscrete : ComputeBackendKind::VulkanIntegrated;
        info_.device_name = best_props.deviceName;
        info_.api_version = std::to_string(VK_API_VERSION_MAJOR(best_props.apiVersion)) + "." +
            std::to_string(VK_API_VERSION_MINOR(best_props.apiVersion)) + "." +
            std::to_string(VK_API_VERSION_PATCH(best_props.apiVersion));
    }
    available_.store(true, std::memory_order_release);
}

void VulkanContext::teardown() noexcept {
    available_.store(false, std::memory_order_release);
    if (device_ != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(device_);
        if (!device_lost_.load(std::memory_order_acquire)) {
            save_pipeline_cache();
        }
        for (auto& [_, plan] : fft_plans_) {
            if (plan && plan->initialized) {
                deleteVkFFT(&plan->app);
                plan->initialized = false;
            }
        }
        fft_plans_.clear();

        auto destroy_p = [this](ComputePipe& p) {
            if (p.pipe) vkDestroyPipeline(device_, p.pipe, nullptr);
            if (p.layout) vkDestroyPipelineLayout(device_, p.layout, nullptr);
            if (p.dsl) vkDestroyDescriptorSetLayout(device_, p.dsl, nullptr);
            p = {};
        };
        destroy_p(pipes.stft_win);
        destroy_p(pipes.stft_mag);
        destroy_p(pipes.multires_blend);
        destroy_p(pipes.reassign_2d);
        destroy_p(pipes.mel_fin);
        destroy_p(pipes.decimate2);
        destroy_p(pipes.morlet_win);
        destroy_p(pipes.morlet_eval);
        destroy_p(pipes.pcm_mix_slice);

        destroy_buf(bufs.fir_taps);
        destroy_buf(bufs.dummy);
        destroy_buf(bufs.stg_in);
        destroy_buf(bufs.stg_out);
        destroy_buf(bufs.pcm);
        for (auto& entry : resident_pcm_lru_) destroy_buf(entry.buf);
        resident_pcm_lru_.clear();
        resident_pcm_used_bytes_ = 0;
        destroy_buf(bufs.win);
        destroy_buf(bufs.win_dg);
        destroy_buf(bufs.win_tg);
        destroy_buf(bufs.starts);
        destroy_buf(bufs.mel_lut);
        destroy_buf(bufs.blend_lut);
        destroy_buf(bufs.band_w);
        destroy_buf(bufs.inv_e);
        destroy_buf(bufs.out_q);
        destroy_buf(bufs.fft_0);
        destroy_buf(bufs.fft_1);
        destroy_buf(bufs.fft_2);
        destroy_buf(bufs.sq);
        destroy_buf(bufs.raw);
        destroy_buf(bufs.tukey);
        destroy_buf(bufs.kern_meta);
        destroy_buf(bufs.kern_w);
        destroy_buf(bufs.kern_dw);
        destroy_buf(bufs.col_to_fft);
        for (auto& ob : bufs.oct) destroy_buf(ob);

        if (fence_) vkDestroyFence(device_, fence_, nullptr);
        if (pipe_cache_) vkDestroyPipelineCache(device_, pipe_cache_, nullptr);
        if (desc_pool_) vkDestroyDescriptorPool(device_, desc_pool_, nullptr);
        if (cmd_pool_) vkDestroyCommandPool(device_, cmd_pool_, nullptr);
        vkDestroyDevice(device_, nullptr);
        fence_ = VK_NULL_HANDLE;
        pipe_cache_ = VK_NULL_HANDLE;
        desc_pool_ = VK_NULL_HANDLE;
        cmd_ = VK_NULL_HANDLE;
        cmd_pool_ = VK_NULL_HANDLE;
        device_ = VK_NULL_HANDLE;
    }
    if (glslang_inited_) {
        glslang_finalize_process();
        glslang_inited_ = false;
    }
    if (instance_ != VK_NULL_HANDLE) {
        vkDestroyInstance(instance_, nullptr);
        instance_ = VK_NULL_HANDLE;
    }
    phys_ = VK_NULL_HANDLE;
    queue_ = VK_NULL_HANDLE;
    queue_family_ = 0;
    dir_kern = DirectKernCache{};
    {
        std::lock_guard<std::mutex> il(info_mutex_);
        info_ = ComputeBackendInfo{};
    }
    available_.store(false, std::memory_order_release);
}

uint32_t VulkanContext::find_mem_type(
    uint32_t bits,
    VkMemoryPropertyFlags req,
    VkMemoryPropertyFlags prefer) const {
    if (prefer != 0) {
        for (uint32_t i = 0; i < mem_props_.memoryTypeCount; ++i) {
            if ((bits & (1u << i)) && ((mem_props_.memoryTypes[i].propertyFlags & (req | prefer)) == (req | prefer))) {
                return i;
            }
        }
    }
    for (uint32_t i = 0; i < mem_props_.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) && ((mem_props_.memoryTypes[i].propertyFlags & req) == req)) {
            return i;
        }
    }
    throw std::runtime_error("No matching Vulkan memory type");
}

void VulkanContext::destroy_buf(GpuBuf& b) noexcept {
    if (device_ == VK_NULL_HANDLE) return;
    if (b.mapped && b.mem) {
        vkUnmapMemory(device_, b.mem);
        b.mapped = nullptr;
    }
    if (b.buf) vkDestroyBuffer(device_, b.buf, nullptr);
    if (b.mem) vkFreeMemory(device_, b.mem, nullptr);
    b = {};
}

void VulkanContext::ensure_buf(
    GpuBuf& b,
    VkDeviceSize need_sz,
    VkBufferUsageFlags usage,
    VkMemoryPropertyFlags req,
    bool map,
    VkMemoryPropertyFlags prefer) {
    if (device_ == VK_NULL_HANDLE) {
        throw std::runtime_error("Vulkan device unavailable");
    }
    const VkDeviceSize aligned = std::max<VkDeviceSize>(256, (need_sz + 255u) & ~VkDeviceSize{255u});
    if (b.buf != VK_NULL_HANDLE && b.size >= aligned) return;
    const VkDeviceSize prev_size = b.size;
    destroy_buf(b);

    const VkDeviceSize alloc_sz = (prev_size == 0) ? aligned : std::max(aligned, prev_size * 3 / 2);
    try {
        VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        ci.size = alloc_sz;
        ci.usage = usage;
        ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        TONEMAP_VK_CHECK(vkCreateBuffer(device_, &ci, nullptr, &b.buf));

        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(device_, b.buf, &mr);

        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = mr.size;
        ai.memoryTypeIndex = find_mem_type(mr.memoryTypeBits, req, prefer);
        TONEMAP_VK_CHECK(vkAllocateMemory(device_, &ai, nullptr, &b.mem));
        TONEMAP_VK_CHECK(vkBindBufferMemory(device_, b.buf, b.mem, 0));
        b.size = alloc_sz;
        if (map) {
            TONEMAP_VK_CHECK(vkMapMemory(device_, b.mem, 0, alloc_sz, 0, &b.mapped));
        }
    } catch (...) {
        destroy_buf(b);
        throw;
    }
}

void VulkanContext::ensure_device_buf(GpuBuf& b, VkDeviceSize sz) {
    ensure_buf(
        b, sz,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
}

void VulkanContext::ensure_staging_in(VkDeviceSize sz) {
    ensure_buf(
        bufs.stg_in, sz,
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
        true);
}

void VulkanContext::ensure_staging_out(VkDeviceSize sz) {
    ensure_buf(
        bufs.stg_out, sz,
        VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
        true,
        VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
}

ComputePipe VulkanContext::create_pipe(const char* glsl_source, uint32_t num_bindings, uint32_t push_bytes) {
    const auto spv = compile_glsl_compute_to_spv(glsl_source);
    ComputePipe cp{};

    std::vector<VkDescriptorSetLayoutBinding> bindings(num_bindings);
    for (uint32_t i = 0; i < num_bindings; ++i) {
        bindings[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    }
    VkDescriptorSetLayoutCreateInfo dci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dci.bindingCount = num_bindings;
    dci.pBindings = bindings.data();
    TONEMAP_VK_CHECK(vkCreateDescriptorSetLayout(device_, &dci, nullptr, &cp.dsl));

    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, push_bytes};
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &cp.dsl;
    plci.pushConstantRangeCount = push_bytes > 0 ? 1u : 0u;
    plci.pPushConstantRanges = push_bytes > 0 ? &pcr : nullptr;
    TONEMAP_VK_CHECK(vkCreatePipelineLayout(device_, &plci, nullptr, &cp.layout));

    VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smci.codeSize = spv.size() * sizeof(uint32_t);
    smci.pCode = spv.data();
    VkShaderModule sm = VK_NULL_HANDLE;
    TONEMAP_VK_CHECK(vkCreateShaderModule(device_, &smci, nullptr, &sm));

    VkComputePipelineCreateInfo pci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
        VK_SHADER_STAGE_COMPUTE_BIT, sm, "main", nullptr};
    pci.layout = cp.layout;
    const VkResult pr = vkCreateComputePipelines(device_, pipe_cache_, 1, &pci, nullptr, &cp.pipe);
    vkDestroyShaderModule(device_, sm, nullptr);
    if (pr != VK_SUCCESS) throw VkError("vkCreateComputePipelines", pr);
    return cp;
}

VkDescriptorSet VulkanContext::alloc_ds(const ComputePipe& cp, const std::vector<const GpuBuf*>& bufs_list) {
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = desc_pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &cp.dsl;
    VkDescriptorSet ds = VK_NULL_HANDLE;
    TONEMAP_VK_CHECK(vkAllocateDescriptorSets(device_, &ai, &ds));

    std::vector<VkDescriptorBufferInfo> infos(bufs_list.size());
    std::vector<VkWriteDescriptorSet> writes(bufs_list.size());
    for (size_t i = 0; i < bufs_list.size(); ++i) {
        const GpuBuf* b = bufs_list[i] ? bufs_list[i] : &bufs.dummy;
        infos[i] = {b->buf, 0, b->size};
        writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds,
            static_cast<uint32_t>(i), 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &infos[i], nullptr};
    }
    vkUpdateDescriptorSets(device_, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
    return ds;
}

VkCommandBuffer VulkanContext::begin_cmd() {
    if (device_ == VK_NULL_HANDLE) {
        throw std::runtime_error("Vulkan device unavailable");
    }
    TONEMAP_VK_CHECK(vkResetCommandPool(device_, cmd_pool_, 0));
    TONEMAP_VK_CHECK(vkResetDescriptorPool(device_, desc_pool_, 0));
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    TONEMAP_VK_CHECK(vkBeginCommandBuffer(cmd_, &bi));
    return cmd_;
}

void VulkanContext::submit_wait(VkCommandBuffer cmd) {
    TONEMAP_VK_CHECK(vkEndCommandBuffer(cmd));
    TONEMAP_VK_CHECK(vkResetFences(device_, 1, &fence_));
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    TONEMAP_VK_CHECK(vkQueueSubmit(queue_, 1, &si, fence_));
    // Bounded 3-second fence timeout so a hung GPU triggers fast fallback to CPU FFT.
    constexpr uint64_t kFenceTimeoutNs = 3'000'000'000ULL;
    const VkResult wr = vkWaitForFences(device_, 1, &fence_, VK_TRUE, kFenceTimeoutNs);
    if (wr != VK_SUCCESS) {
        if (wr == VK_TIMEOUT || wr == VK_ERROR_DEVICE_LOST) {
            mark_device_lost();
        }
        throw VkError("vkWaitForFences", wr);
    }
}

void VulkanContext::barrier_compute(VkCommandBuffer cmd) noexcept {
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
        VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(
        cmd,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 1, &mb, 0, nullptr, 0, nullptr);
}

void VulkanContext::clear_r2c_unused_batches(
    VkCommandBuffer cmd,
    const GpuBuf& fft_buf,
    uint32_t fft_size,
    uint32_t used_batches,
    uint32_t total_batches) noexcept {
    if (fft_buf.buf == VK_NULL_HANDLE || used_batches >= total_batches) return;
    const VkDeviceSize stride_bytes = static_cast<VkDeviceSize>(fft_size + 2u) * sizeof(float);
    const VkDeviceSize tail_off = static_cast<VkDeviceSize>(used_batches) * stride_bytes;
    if (tail_off >= fft_buf.size) return;
    const VkDeviceSize tail_bytes = std::min<VkDeviceSize>(
        static_cast<VkDeviceSize>(total_batches - used_batches) * stride_bytes,
        fft_buf.size - tail_off);
    if (tail_bytes > 0u) {
        vkCmdFillBuffer(cmd, fft_buf.buf, tail_off, tail_bytes, 0u);
    }
}

void VulkanContext::upload_buf(
    VkCommandBuffer cmd,
    GpuBuf& dst,
    const void* src_data,
    size_t bytes,
    VkDeviceSize& stg_cursor) {
    if (bytes == 0) return;
    const VkDeviceSize off = (stg_cursor + 15u) & ~VkDeviceSize{15u};
    std::memcpy(static_cast<uint8_t*>(bufs.stg_in.mapped) + off, src_data, bytes);
    VkBufferCopy cp{off, 0, bytes};
    vkCmdCopyBuffer(cmd, bufs.stg_in.buf, dst.buf, 1, &cp);
    stg_cursor = off + bytes;
}

void VulkanContext::upload_buf(VkCommandBuffer cmd, GpuBuf& dst, const void* src_data, size_t bytes) {
    ensure_staging_in(bytes + 64u);
    VkDeviceSize cur = 0;
    upload_buf(cmd, dst, src_data, bytes, cur);
}

CachedFftPlan& VulkanContext::get_r2c_plan(
    uint32_t fft_size,
    uint32_t batch_count,
    uint32_t slot,
    const GpuBuf& buf) {
    const PlanKey key{fft_size, batch_count, slot};
    auto it = fft_plans_.find(key);
    if (it != fft_plans_.end()) {
        auto& entry = *it->second;
        if (entry.bound_buf == buf.buf && entry.buf_size == static_cast<uint64_t>(buf.size)) {
            entry.lru_tick = ++fft_lru_clock_;
            return entry;
        }
        // Buffer was grown/reallocated: destroy old plan bound to stale VkBuffer handle
        vkDeviceWaitIdle(device_);
        if (entry.initialized) {
            deleteVkFFT(&entry.app);
            entry.initialized = false;
        }
        fft_plans_.erase(it);
    }
    if (fft_plans_.size() >= kMaxCachedFftPlans) {
        auto oldest = fft_plans_.begin();
        for (auto p = fft_plans_.begin(); p != fft_plans_.end(); ++p) {
            if (p->second->lru_tick < oldest->second->lru_tick) oldest = p;
        }
        vkDeviceWaitIdle(device_);
        if (oldest->second && oldest->second->initialized) {
            deleteVkFFT(&oldest->second->app);
            oldest->second->initialized = false;
        }
        fft_plans_.erase(oldest);
    }

    std::unique_ptr<CachedFftPlan, CachedFftPlanDeleter> entry(new CachedFftPlan());
    entry->bound_buf = buf.buf;
    entry->buf_size = static_cast<uint64_t>(buf.size);

    VkFFTConfiguration cfg{};
    cfg.FFTdim = 1;
    cfg.size[0] = fft_size;
    cfg.numberBatches = batch_count;
    cfg.performR2C = 1;
    cfg.physicalDevice = &phys_;
    cfg.device = &device_;
    cfg.queue = &queue_;
    cfg.commandPool = &cmd_pool_;
    cfg.fence = &fence_;
    cfg.isCompilerInitialized = 1;
    if (pipe_cache_ != VK_NULL_HANDLE) cfg.pipelineCache = &pipe_cache_;
    cfg.buffer = &entry->bound_buf;
    cfg.bufferSize = &entry->buf_size;

    const VkFFTResult r = initializeVkFFT(&entry->app, cfg);
    if (r != VKFFT_SUCCESS) {
        throw std::runtime_error("initializeVkFFT failed: " + std::to_string(static_cast<int>(r)));
    }
    entry->initialized = true;
    entry->lru_tick = ++fft_lru_clock_;
    auto& ref = *entry;
    fft_plans_[key] = std::move(entry);
    return ref;
}

void VulkanContext::record_r2c(VkCommandBuffer cmd, CachedFftPlan& plan) {
    VkFFTLaunchParams lp{};
    lp.commandBuffer = &cmd;
    lp.buffer = &plan.bound_buf;
    const VkFFTResult r = VkFFTAppend(&plan.app, -1, &lp);
    if (r != VKFFT_SUCCESS) {
        throw std::runtime_error("VkFFTAppend failed: " + std::to_string(static_cast<int>(r)));
    }
}

void VulkanContext::readback_tile_u16(uint32_t width, uint32_t out_rows, RenderedTile& out_tile) const {
    const uint32_t out_half_w = (width + 1u) / 2u;
    const uint32_t stride_u16 = out_half_w * 2u;
    out_tile.quantized_db.resize(static_cast<size_t>(width) * static_cast<size_t>(out_rows));
    const auto* src = static_cast<const uint16_t*>(bufs.stg_out.mapped);
    if (stride_u16 == width) {
        std::memcpy(out_tile.quantized_db.data(), src, out_tile.quantized_db.size() * sizeof(uint16_t));
    } else {
        for (uint32_t y = 0; y < out_rows; ++y) {
            std::memcpy(
                out_tile.quantized_db.data() + static_cast<size_t>(y) * width,
                src + static_cast<size_t>(y) * stride_u16,
                static_cast<size_t>(width) * sizeof(uint16_t));
        }
    }
}

namespace {
constexpr uint8_t kSharedStereoChannelKey = 0xFFu;

uint32_t stereo_pcm_mode_for_channel(ChannelMode mode) noexcept {
    switch (mode) {
        case ChannelMode::Left: return 1u;
        case ChannelMode::Right: return 2u;
        case ChannelMode::Side: return 4u;
        case ChannelMode::MonoMix:
        case ChannelMode::Mid:
        case ChannelMode::StereoPan:
        default:
            return 3u;
    }
}

ResidentPcmKey make_shared_stereo_key(const AudioDecoder& decoder) noexcept {
    return ResidentPcmKey{
        decoder.instance_id(),
        decoder.active_stream_index(),
        kSharedStereoChannelKey,
        0u,
    };
}

ResidentPcmKey make_mono_pcm_key(const AudioDecoder& decoder, const SpectrogramConfig& cfg) noexcept {
    ChannelMode norm_mode = cfg.channel_mode;
    if (norm_mode == ChannelMode::StereoPan ||
        (norm_mode == ChannelMode::Mid && decoder.channels() <= 2u)) {
        norm_mode = ChannelMode::MonoMix;
    }
    return ResidentPcmKey{
        decoder.instance_id(),
        decoder.active_stream_index(),
        static_cast<uint8_t>(norm_mode),
        (norm_mode == ChannelMode::ChannelIndex) ? cfg.channel_index : 0u,
    };
}

VkDeviceSize compute_vram_pcm_budget(const VkPhysicalDeviceMemoryProperties& props) noexcept {
    VkDeviceSize max_dev_local = 0;
    for (uint32_t i = 0; i < props.memoryHeapCount; ++i) {
        if ((props.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0) {
            max_dev_local = std::max(max_dev_local, props.memoryHeaps[i].size);
        }
    }
    if (max_dev_local == 0) return 128ULL * 1024ULL * 1024ULL;
    // Cap at 512 MB and never exceed 25% of device-local VRAM so small/integrated GPUs stay safe.
    return std::min<VkDeviceSize>(kMaxResidentGpuPcmBudgetBytes, max_dev_local / 4u);
}
}  // namespace

const GpuBuf* VulkanContext::find_resident_pcm_locked(
    const AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    size_t& out_sample_count,
    uint32_t& out_pcm_mode) noexcept {
    if (decoder.channels() == 2u && cfg.channel_mode != ChannelMode::ChannelIndex) {
        const ResidentPcmKey skey = make_shared_stereo_key(decoder);
        for (auto& entry : resident_pcm_lru_) {
            if (entry.key == skey && entry.is_stereo_interleaved &&
                entry.buf.buf != VK_NULL_HANDLE && entry.sample_count > 0) {
                entry.last_used = ++resident_pcm_clock_;
                out_sample_count = entry.sample_count;
                out_pcm_mode = stereo_pcm_mode_for_channel(cfg.channel_mode);
                return &entry.buf;
            }
        }
    }
    const ResidentPcmKey key = make_mono_pcm_key(decoder, cfg);
    for (auto& entry : resident_pcm_lru_) {
        if (entry.key == key && !entry.is_stereo_interleaved &&
            entry.buf.buf != VK_NULL_HANDLE && entry.sample_count > 0) {
            entry.last_used = ++resident_pcm_clock_;
            out_sample_count = entry.sample_count;
            out_pcm_mode = 0u;
            return &entry.buf;
        }
    }
    return nullptr;
}

void VulkanContext::invalidate_resident_pcm(uint64_t decoder_id) noexcept {
    std::lock_guard<std::mutex> slock(submit_mutex_);
    if (resident_pcm_lru_.empty()) return;
    auto it = resident_pcm_lru_.begin();
    while (it != resident_pcm_lru_.end()) {
        if (decoder_id == 0 || it->key.decoder_id == decoder_id) {
            if (it->buf.size <= resident_pcm_used_bytes_) {
                resident_pcm_used_bytes_ -= it->buf.size;
            } else {
                resident_pcm_used_bytes_ = 0;
            }
            if (device_ != VK_NULL_HANDLE) {
                destroy_buf(it->buf);
            }
            it = resident_pcm_lru_.erase(it);
        } else {
            ++it;
        }
    }
}

bool VulkanContext::ensure_resident_pcm(
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const std::function<bool()>& is_cancelled,
    size_t& out_sample_count) {
    if (!ready() || decoder.exceeds_pcm_cache()) return false;

    const VkDeviceSize budget = compute_vram_pcm_budget(mem_props_);
    const int64_t est_total = decoder.total_samples();
    if (est_total <= 0) return false;

    const uint64_t max_mono_samples = static_cast<uint64_t>(budget / sizeof(float));
    if (static_cast<uint64_t>(est_total) > max_mono_samples) return false;

    // Prefer a single shared interleaved stereo buffer in VRAM when 2ch stereo fits in budget,
    // so switching W/A/S/D/X/Pan performs GPU in-shader mixing with 0 bytes PCIe upload.
    const bool use_shared_stereo =
        (decoder.channels() == 2u) &&
        (cfg.channel_mode != ChannelMode::ChannelIndex) &&
        (static_cast<uint64_t>(est_total) * 2ULL * sizeof(float) <= budget);

    uint32_t unused_mode = 0u;
    // Fast path: already resident in VRAM LRU (zero decoding, zero PCIe traffic).
    {
        std::lock_guard<std::mutex> slock(submit_mutex_);
        if (find_resident_pcm_locked(decoder, cfg, out_sample_count, unused_mode) != nullptr) {
            return true;
        }
    }

    // Serialize cold full-track decode + upload across worker threads.
    std::lock_guard<std::mutex> ulock(pcm_upload_mutex_);
    if (is_cancelled && is_cancelled()) return false;

    {
        std::lock_guard<std::mutex> slock(submit_mutex_);
        if (find_resident_pcm_locked(decoder, cfg, out_sample_count, unused_mode) != nullptr) {
            return true;
        }
    }

    const int64_t read_n = decoder.total_samples();
    if (read_n <= 0 || static_cast<uint64_t>(read_n) > max_mono_samples) return false;

    const bool stereo_now =
        use_shared_stereo && (static_cast<uint64_t>(read_n) * 2ULL * sizeof(float) <= budget);

    std::vector<float> full_pcm;
    size_t frame_count = 0;

    if (stereo_now) {
        full_pcm.resize(static_cast<size_t>(read_n) * 2u, 0.0f);
        frame_count = decoder.read_stereo_interleaved(0, static_cast<size_t>(read_n), full_pcm.data());
        if (is_cancelled && is_cancelled()) return false;
        full_pcm.resize(frame_count * 2u);

        const int64_t exact_total = decoder.total_samples();
        if (exact_total > static_cast<int64_t>(frame_count)) {
            if (static_cast<uint64_t>(exact_total) * 2ULL * sizeof(float) > budget) return false;
            const size_t tail_req = static_cast<size_t>(exact_total - static_cast<int64_t>(frame_count));
            std::vector<float> tail(tail_req * 2u, 0.0f);
            const size_t tail_got = decoder.read_stereo_interleaved(
                static_cast<int64_t>(frame_count), tail_req, tail.data());
            if (is_cancelled && is_cancelled()) return false;
            if (tail_got > 0) {
                full_pcm.insert(full_pcm.end(), tail.begin(), tail.begin() + static_cast<ptrdiff_t>(tail_got * 2u));
                frame_count += tail_got;
            }
        }
    } else {
        decoder.read_mono(0, static_cast<size_t>(read_n), cfg.channel_mode, cfg.channel_index, full_pcm);
        if (is_cancelled && is_cancelled()) return false;

        // Handle VBR containers whose exact total_samples() grew slightly upon reaching EOF.
        const int64_t exact_total = decoder.total_samples();
        if (exact_total > read_n) {
            if (static_cast<uint64_t>(exact_total) > max_mono_samples) return false;
            std::vector<float> tail;
            decoder.read_mono(read_n, static_cast<size_t>(exact_total - read_n), cfg.channel_mode, cfg.channel_index, tail);
            if (is_cancelled && is_cancelled()) return false;
            full_pcm.insert(full_pcm.end(), tail.begin(), tail.end());
        }
        frame_count = full_pcm.size();
    }

    const VkDeviceSize total_bytes = full_pcm.size() * sizeof(float);
    if (frame_count == 0 || total_bytes > budget) return false;

    std::lock_guard<std::mutex> slock(submit_mutex_);
    if (!ready() || (is_cancelled && is_cancelled())) return false;

    // Evict least-recently-used entries until the new track/channel fits inside the VRAM budget.
    while (!resident_pcm_lru_.empty() && resident_pcm_used_bytes_ + total_bytes > budget) {
        auto victim = std::min_element(
            resident_pcm_lru_.begin(),
            resident_pcm_lru_.end(),
            [](const ResidentPcmEntry& a, const ResidentPcmEntry& b) { return a.last_used < b.last_used; });
        if (victim->buf.size <= resident_pcm_used_bytes_) {
            resident_pcm_used_bytes_ -= victim->buf.size;
        } else {
            resident_pcm_used_bytes_ = 0;
        }
        destroy_buf(victim->buf);
        resident_pcm_lru_.erase(victim);
    }

    ResidentPcmEntry entry{};
    entry.key = stereo_now ? make_shared_stereo_key(decoder) : make_mono_pcm_key(decoder, cfg);
    entry.sample_count = frame_count;
    entry.last_used = ++resident_pcm_clock_;
    entry.is_stereo_interleaved = stereo_now;

    constexpr VkDeviceSize kUploadChunkBytes = 16ULL * 1024ULL * 1024ULL;
    const VkDeviceSize stg_chunk = std::min(total_bytes, kUploadChunkBytes);
    ensure_staging_in(stg_chunk);

    try {
        ensure_device_buf(entry.buf, total_bytes);
        VkDeviceSize offset = 0;
        while (offset < total_bytes) {
            const VkDeviceSize chunk = std::min(kUploadChunkBytes, total_bytes - offset);
            std::memcpy(bufs.stg_in.mapped, reinterpret_cast<const uint8_t*>(full_pcm.data()) + offset, static_cast<size_t>(chunk));
            VkCommandBuffer cmd = begin_cmd();
            VkBufferCopy cp{0, offset, chunk};
            vkCmdCopyBuffer(cmd, bufs.stg_in.buf, entry.buf.buf, 1, &cp);
            submit_wait(cmd);
            offset += chunk;
        }
    } catch (...) {
        destroy_buf(entry.buf);
        throw;
    }

    resident_pcm_used_bytes_ += entry.buf.size;
    resident_pcm_lru_.push_back(std::move(entry));
    out_sample_count = frame_count;
    return true;
}

bool is_context_initialized() noexcept {
    return g_context_initialized.load(std::memory_order_acquire);
}

VulkanContext& get_context() {
    static VulkanContext ctx;
    return ctx;
}

}  // namespace tonemap::dsp::vk::detail

#else

namespace tonemap::dsp::vk {
// Empty translation unit guard for CPU-only builds.
}  // namespace tonemap::dsp::vk

#endif  // defined(TONEMAP_ENABLE_VULKAN)
