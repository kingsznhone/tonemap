#include "vulkan/vulkan_compute.hpp"
#include "dsp_internal.hpp"

#ifndef TONEMAP_ENABLE_VULKAN

namespace tonemap::dsp::vk {

ComputeBackendInfo backend_info() {
    return ComputeBackendInfo{};
}

void prewarm() {}

void set_enabled(bool) noexcept {}
bool is_enabled() noexcept { return false; }

DispatchResult try_compute_tile(
    AudioDecoder&,
    const SpectrogramConfig&,
    const LodInfo&,
    uint32_t,
    uint32_t,
    const std::function<bool()>&,
    RenderedTile&) {
    return DispatchResult::FallbackCpu;
}

}  // namespace tonemap::dsp::vk

#else

#include "vulkan/embedded_shaders.hpp"

#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#define VK_NO_PROTOTYPES
#define VKFFT_BACKEND 0
#include <volk.h>
#include <VkFFT/vkFFT.h>
#include <glslang/Include/glslang_c_interface.h>
#include <glslang/Public/resource_limits_c.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tonemap::dsp::vk {

namespace {

using detail::kPi;
using detail::kTwoPi;
using detail::MelProjectionLut;
using detail::MultiResBandPlan;
using detail::ReassignWindowSet;
using detail::hz_to_mel;
using detail::make_decimate_fir_taps;
using detail::make_reassign_windows;
using detail::make_tukey_window_shared;
using detail::mel_to_hz;
using detail::plan_multires_bands;
using detail::smoothstep_log;

constexpr size_t kMaxGpuPcmSamples = 12u * 1024u * 1024u;  // 48 MB; covers normal 4-6 min 96 kHz LOD 0 while multi-hour tiles stay on CPU sparse path
constexpr VkDeviceSize kMaxFftChunkBytes = 64ULL * 1024u * 1024u;
constexpr size_t kMaxCachedFftPlans = 32u;

std::atomic<bool> g_gpu_enabled{true};

struct VkError : std::runtime_error {
    VkResult result = VK_SUCCESS;
    VkError(const char* expr, VkResult r)
        : std::runtime_error(std::string(expr) + " failed (" + std::to_string(static_cast<int>(r)) + ")"),
          result(r) {}
};

#define TONEMAP_VK_CHECK(expr) \
    do { \
        const VkResult _vk_r = (expr); \
        if (_vk_r != VK_SUCCESS) throw VkError(#expr, _vk_r); \
    } while (0)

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

uint32_t next_pow2_clamped(uint32_t v, uint32_t min_pow2 = 32u) noexcept {
    uint32_t p = min_pow2;
    while (p < v && p < (1u << 20u)) p <<= 1u;
    return std::max(p, v);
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

struct GpuBuf {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    void* mapped = nullptr;
};

struct ComputePipe {
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;
    uint32_t num_bindings = 0;
};

struct MelRowSpanGpu {
    uint32_t k0 = 0;
    uint32_t k1 = 0;
    float frac = 0.0f;
    uint32_t pool = 0;
};

struct BlendRowGpu {
    uint32_t b0 = 0;
    uint32_t b1 = 0;
    float t = 0.0f;
    float pos0 = 0.0f;
    float pos1 = 0.0f;
    uint32_t pad0 = 0;
    uint32_t pad1 = 0;
    uint32_t pad2 = 0;
};

struct MorletKernMetaGpu {
    uint32_t row = 0;
    uint32_t m_lo = 0;
    uint32_t m_hi = 0;
    uint32_t w_offset = 0;
    float max_row_shift = 0.0f;
    float max_col_shift = 0.0f;
    uint32_t pad0 = 0;
    uint32_t pad1 = 0;
};

std::vector<MelRowSpanGpu> pack_mel_lut_gpu(const MelProjectionLut& lut) {
    std::vector<MelRowSpanGpu> out(lut.spans.size());
    for (size_t i = 0; i < lut.spans.size(); ++i) {
        out[i] = {lut.spans[i].k0, lut.spans[i].k1, lut.spans[i].frac, lut.spans[i].pool ? 1u : 0u};
    }
    return out;
}

struct CachedFftPlan {
    VkFFTApplication app{};
    VkBuffer bound_buf = VK_NULL_HANDLE;
    uint64_t buf_size = 0;
    uint64_t lru_tick = 0;
    bool initialized = false;
};

class VulkanComputeEngine {
public:
    VulkanComputeEngine() {
        try {
            init();
        } catch (...) {
            teardown();
            available_ = false;
            info_ = ComputeBackendInfo{};
        }
    }

    ~VulkanComputeEngine() {
        std::lock_guard<std::mutex> lock(submit_mutex_);
        teardown();
    }

    VulkanComputeEngine(const VulkanComputeEngine&) = delete;
    VulkanComputeEngine& operator=(const VulkanComputeEngine&) = delete;

    ComputeBackendInfo info() const {
        if (!available_ || device_lost_.load(std::memory_order_acquire) || !g_gpu_enabled.load(std::memory_order_acquire)) {
            return ComputeBackendInfo{};
        }
        return info_;
    }

    bool ready() const noexcept {
        return available_ && !device_lost_.load(std::memory_order_acquire) && g_gpu_enabled.load(std::memory_order_acquire);
    }

    void prewarm_plans() {
        if (!ready()) return;
        std::lock_guard<std::mutex> lock(submit_mutex_);
        if (!ready()) return;
        try {
            // Pre-allocate 20 MB fft_buf_0_ once so common Wavelet fine & LOD 0 Direct-FFT plans
            // bind to the final VkBuffer handle and never trigger cold glslang compilation on open.
            ensure_device_buf(fft_buf_0_, 20ULL * 1024u * 1024u);
            (void)get_r2c_plan(1024u, 512u, 0u, fft_buf_0_);
            (void)get_r2c_plan(16384u, 256u, 0u, fft_buf_0_);
            (void)get_r2c_plan(32768u, 128u, 0u, fft_buf_0_);
        } catch (...) {
            // Best-effort pre-warm; any failure is harmless and falls back cleanly on demand.
        }
    }

    DispatchResult compute_tile(
        AudioDecoder& decoder,
        const SpectrogramConfig& eff_cfg,
        const LodInfo& info,
        uint32_t generation_id,
        uint32_t tile_x,
        const std::function<bool()>& is_cancelled,
        RenderedTile& out_tile) {
        if (!ready()) return DispatchResult::FallbackCpu;

        try {
            if (eff_cfg.transform_mode == TransformMode::Wavelet) {
                return run_morlet(decoder, eff_cfg, info, generation_id, tile_x,
                    eff_cfg.reassigned_2d, eff_cfg.reassigned_2d, is_cancelled, out_tile);
            }
            if (eff_cfg.transform_mode == TransformMode::Reassigned) {
                return run_morlet(decoder, eff_cfg, info, generation_id, tile_x,
                    true, eff_cfg.reassigned_2d, is_cancelled, out_tile);
            }
            if (eff_cfg.transform_mode == TransformMode::MultiRes) {
                if (eff_cfg.reassigned_2d) {
                    return run_multires_reassigned(decoder, eff_cfg, info, generation_id, tile_x, is_cancelled, out_tile);
                }
                return run_multires_smooth(decoder, eff_cfg, info, generation_id, tile_x, is_cancelled, out_tile);
            }
            if (eff_cfg.reassigned_2d) {
                return run_stft_reassigned(decoder, eff_cfg, info, generation_id, tile_x, is_cancelled, out_tile);
            }
            return run_stft_smooth(decoder, eff_cfg, info, generation_id, tile_x, is_cancelled, out_tile);
        } catch (const VkError& e) {
            if (e.result == VK_ERROR_DEVICE_LOST) {
                device_lost_.store(true, std::memory_order_release);
            }
            return DispatchResult::FallbackCpu;
        } catch (...) {
            return DispatchResult::FallbackCpu;
        }
    }

private:
    bool available_ = false;
    std::atomic<bool> device_lost_{false};
    ComputeBackendInfo info_{};

    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice phys_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    uint32_t queue_family_ = 0;
    VkQueue queue_ = VK_NULL_HANDLE;
    VkCommandPool cmd_pool_ = VK_NULL_HANDLE;
    VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties mem_props_{};
    VkPhysicalDeviceProperties dev_props_{};
    bool glslang_inited_ = false;

    ComputePipe pipe_stft_win_{};
    ComputePipe pipe_stft_mag_{};
    ComputePipe pipe_multires_blend_{};
    ComputePipe pipe_reassign_2d_{};
    ComputePipe pipe_mel_fin_{};
    ComputePipe pipe_decimate2_{};
    ComputePipe pipe_morlet_win_{};
    ComputePipe pipe_morlet_eval_{};

    // Reusable persistent GPU buffers (grow-only, reset on teardown)
    GpuBuf fir_taps_buf_{};
    GpuBuf dummy_buf_{};
    GpuBuf stg_in_{};
    GpuBuf stg_out_{};
    GpuBuf pcm_buf_{};
    GpuBuf win_buf_{};
    GpuBuf win_dg_buf_{};
    GpuBuf win_tg_buf_{};
    GpuBuf starts_buf_{};
    GpuBuf mel_lut_buf_{};
    GpuBuf blend_lut_buf_{};
    GpuBuf band_w_buf_{};
    GpuBuf inv_e_buf_{};
    GpuBuf out_q_buf_{};
    GpuBuf fft_buf_0_{};
    GpuBuf fft_buf_1_{};
    GpuBuf fft_buf_2_{};
    GpuBuf sq_buf_{};
    GpuBuf raw_buf_{};
    GpuBuf tukey_buf_{};
    GpuBuf kern_meta_buf_{};
    GpuBuf kern_w_buf_{};
    GpuBuf kern_dw_buf_{};
    GpuBuf col_to_fft_buf_{};
    std::array<GpuBuf, 12> oct_bufs_{};

    struct PlanKey {
        uint32_t fft_size = 0;
        uint32_t batch_count = 0;
        uint32_t slot = 0;
        bool operator==(const PlanKey& o) const noexcept {
            return fft_size == o.fft_size && batch_count == o.batch_count && slot == o.slot;
        }
    };
    struct PlanKeyHash {
        size_t operator()(const PlanKey& k) const noexcept {
            uint64_t h = (static_cast<uint64_t>(k.fft_size) << 32u) ^ static_cast<uint64_t>(k.batch_count);
            h ^= static_cast<uint64_t>(k.slot) * 0x9e3779b97f4a7c15ULL;
            return static_cast<size_t>(h);
        }
    };

    // Cached Direct-FFT Morlet kernel table for coarse LOD 0/1 (avoids recomputing ~200k exp() per tile)
    struct DirectKernCacheKey {
        uint32_t sr = 0, rows = 0, n_fft = 0;
        double f_min = 0.0, f_max = 0.0, q = 0.0, gamma = 0.0;
        bool operator==(const DirectKernCacheKey& o) const noexcept {
            return sr == o.sr && rows == o.rows && n_fft == o.n_fft &&
                f_min == o.f_min && f_max == o.f_max && q == o.q && gamma == o.gamma;
        }
    };
    DirectKernCacheKey dir_kern_key_{};
    std::vector<MorletKernMetaGpu> dir_kern_metas_;
    std::vector<float> dir_kern_weights_;
    std::vector<float> dir_tukey_;

    std::mutex submit_mutex_;
    uint64_t fft_lru_clock_ = 0;
    std::unordered_map<PlanKey, std::unique_ptr<CachedFftPlan>, PlanKeyHash> fft_plans_;

    void init() {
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

        // Auto-select strictly hardware GPUs: Discrete GPU > Integrated GPU; reject CPU/software/wrappers
        VkPhysicalDevice best_dev = VK_NULL_HANDLE;
        uint32_t best_qf = 0;
        int best_tier = -1;  // 2 = discrete, 1 = integrated
        uint64_t best_vram = 0;
        VkPhysicalDeviceProperties best_props{};
        VkPhysicalDeviceMemoryProperties best_mem{};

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
            if (tier > best_tier || (tier == best_tier && dev_vram > best_vram)) {
                best_tier = tier;
                best_vram = dev_vram;
                best_dev = d;
                best_qf = static_cast<uint32_t>(chosen_qf);
                best_props = props;
                best_mem = mp;
            }
        }

        if (best_dev == VK_NULL_HANDLE) {
            teardown();
            return;
        }

        phys_ = best_dev;
        queue_family_ = best_qf;
        dev_props_ = best_props;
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

        VkDescriptorPoolSize dps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2048};
        VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpci.maxSets = 256;
        dpci.poolSizeCount = 1;
        dpci.pPoolSizes = &dps;
        TONEMAP_VK_CHECK(vkCreateDescriptorPool(device_, &dpci, nullptr, &desc_pool_));

        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        TONEMAP_VK_CHECK(vkCreateFence(device_, &fci, nullptr, &fence_));

        if (!glslang_initialize_process()) {
            throw std::runtime_error("glslang_initialize_process failed");
        }
        glslang_inited_ = true;

        pipe_stft_win_ = create_pipe(shader_stft_window_pad_glsl(), 4, 20);
        pipe_stft_mag_ = create_pipe(shader_stft_mag_mel_glsl(), 3, 36);
        pipe_multires_blend_ = create_pipe(shader_multires_blend_glsl(), 6, 48);
        pipe_reassign_2d_ = create_pipe(shader_stft_reassign_2d_glsl(), 6, 64);
        pipe_mel_fin_ = create_pipe(shader_mel_finalize_glsl(), 5, 28);
        pipe_decimate2_ = create_pipe(shader_decimate2_glsl(), 3, 8);
        pipe_morlet_win_ = create_pipe(shader_morlet_window_glsl(), 4, 16);
        pipe_morlet_eval_ = create_pipe(shader_morlet_eval_glsl(), 7, 56);

        // Pre-upload constant 31-tap zero-phase FIR taps + tiny 256-byte dummy buffer
        const auto taps = make_decimate_fir_taps();
        ensure_device_buf(fir_taps_buf_, taps.size() * sizeof(float));
        ensure_device_buf(dummy_buf_, 256);
        {
            VkCommandBuffer cmd = begin_cmd();
            upload_buf(cmd, fir_taps_buf_, taps.data(), taps.size() * sizeof(float));
            vkCmdFillBuffer(cmd, dummy_buf_.buf, 0, dummy_buf_.size, 0u);
            submit_wait(cmd);
        }

        info_.kind = (best_tier == 2) ? ComputeBackendKind::VulkanDiscrete : ComputeBackendKind::VulkanIntegrated;
        info_.device_name = dev_props_.deviceName;
        info_.api_version = std::to_string(VK_API_VERSION_MAJOR(dev_props_.apiVersion)) + "." +
            std::to_string(VK_API_VERSION_MINOR(dev_props_.apiVersion)) + "." +
            std::to_string(VK_API_VERSION_PATCH(dev_props_.apiVersion));
        available_ = true;
    }

    void teardown() noexcept {
        if (device_ != VK_NULL_HANDLE) {
            vkDeviceWaitIdle(device_);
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
            destroy_p(pipe_stft_win_);
            destroy_p(pipe_stft_mag_);
            destroy_p(pipe_multires_blend_);
            destroy_p(pipe_reassign_2d_);
            destroy_p(pipe_mel_fin_);
            destroy_p(pipe_decimate2_);
            destroy_p(pipe_morlet_win_);
            destroy_p(pipe_morlet_eval_);

            destroy_buf(fir_taps_buf_);
            destroy_buf(dummy_buf_);
            destroy_buf(stg_in_);
            destroy_buf(stg_out_);
            destroy_buf(pcm_buf_);
            destroy_buf(win_buf_);
            destroy_buf(win_dg_buf_);
            destroy_buf(win_tg_buf_);
            destroy_buf(starts_buf_);
            destroy_buf(mel_lut_buf_);
            destroy_buf(blend_lut_buf_);
            destroy_buf(band_w_buf_);
            destroy_buf(inv_e_buf_);
            destroy_buf(out_q_buf_);
            destroy_buf(fft_buf_0_);
            destroy_buf(fft_buf_1_);
            destroy_buf(fft_buf_2_);
            destroy_buf(sq_buf_);
            destroy_buf(raw_buf_);
            destroy_buf(tukey_buf_);
            destroy_buf(kern_meta_buf_);
            destroy_buf(kern_w_buf_);
            destroy_buf(kern_dw_buf_);
            destroy_buf(col_to_fft_buf_);
            for (auto& ob : oct_bufs_) destroy_buf(ob);

            if (fence_) vkDestroyFence(device_, fence_, nullptr);
            if (desc_pool_) vkDestroyDescriptorPool(device_, desc_pool_, nullptr);
            if (cmd_pool_) vkDestroyCommandPool(device_, cmd_pool_, nullptr);
            vkDestroyDevice(device_, nullptr);
            fence_ = VK_NULL_HANDLE;
            desc_pool_ = VK_NULL_HANDLE;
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
        available_ = false;
    }

    uint32_t find_mem_type(uint32_t bits, VkMemoryPropertyFlags req, VkMemoryPropertyFlags prefer = 0) const {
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

    void destroy_buf(GpuBuf& b) noexcept {
        if (device_ == VK_NULL_HANDLE) return;
        if (b.mapped && b.mem) {
            vkUnmapMemory(device_, b.mem);
            b.mapped = nullptr;
        }
        if (b.buf) vkDestroyBuffer(device_, b.buf, nullptr);
        if (b.mem) vkFreeMemory(device_, b.mem, nullptr);
        b = {};
    }

    void ensure_buf(
        GpuBuf& b,
        VkDeviceSize need_sz,
        VkBufferUsageFlags usage,
        VkMemoryPropertyFlags req,
        bool map = false,
        VkMemoryPropertyFlags prefer = 0) {
        const VkDeviceSize aligned = std::max<VkDeviceSize>(256, (need_sz + 255u) & ~VkDeviceSize{255u});
        if (b.buf != VK_NULL_HANDLE && b.size >= aligned) return;
        destroy_buf(b);

        const VkDeviceSize alloc_sz = (b.size == 0) ? aligned : std::max(aligned, b.size * 3 / 2);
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
    }

    void ensure_device_buf(GpuBuf& b, VkDeviceSize sz) {
        ensure_buf(
            b, sz,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    }

    void ensure_staging_in(VkDeviceSize sz) {
        ensure_buf(
            stg_in_, sz,
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
            true);
    }

    void ensure_staging_out(VkDeviceSize sz) {
        ensure_buf(
            stg_out_, sz,
            VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
            true,
            VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    }

    ComputePipe create_pipe(const char* glsl_source, uint32_t num_bindings, uint32_t push_bytes) {
        const auto spv = compile_glsl_compute_to_spv(glsl_source);
        ComputePipe cp{};
        cp.num_bindings = num_bindings;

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
        const VkResult pr = vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pci, nullptr, &cp.pipe);
        vkDestroyShaderModule(device_, sm, nullptr);
        if (pr != VK_SUCCESS) throw VkError("vkCreateComputePipelines", pr);
        return cp;
    }

    VkDescriptorSet alloc_ds(const ComputePipe& cp, const std::vector<const GpuBuf*>& bufs) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = desc_pool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &cp.dsl;
        VkDescriptorSet ds = VK_NULL_HANDLE;
        TONEMAP_VK_CHECK(vkAllocateDescriptorSets(device_, &ai, &ds));

        std::vector<VkDescriptorBufferInfo> infos(bufs.size());
        std::vector<VkWriteDescriptorSet> writes(bufs.size());
        for (size_t i = 0; i < bufs.size(); ++i) {
            const GpuBuf* b = bufs[i] ? bufs[i] : &dummy_buf_;
            infos[i] = {b->buf, 0, b->size};
            writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds,
                static_cast<uint32_t>(i), 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &infos[i], nullptr};
        }
        vkUpdateDescriptorSets(device_, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
        return ds;
    }

    VkCommandBuffer begin_cmd() {
        TONEMAP_VK_CHECK(vkResetCommandPool(device_, cmd_pool_, 0));
        TONEMAP_VK_CHECK(vkResetDescriptorPool(device_, desc_pool_, 0));
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = cmd_pool_;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        TONEMAP_VK_CHECK(vkAllocateCommandBuffers(device_, &ai, &cmd));
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        TONEMAP_VK_CHECK(vkBeginCommandBuffer(cmd, &bi));
        return cmd;
    }

    void submit_wait(VkCommandBuffer cmd) {
        TONEMAP_VK_CHECK(vkEndCommandBuffer(cmd));
        TONEMAP_VK_CHECK(vkResetFences(device_, 1, &fence_));
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        TONEMAP_VK_CHECK(vkQueueSubmit(queue_, 1, &si, fence_));
        TONEMAP_VK_CHECK(vkWaitForFences(device_, 1, &fence_, VK_TRUE, UINT64_MAX));
    }

    static void barrier_compute(VkCommandBuffer cmd) noexcept {
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(
            cmd,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 1, &mb, 0, nullptr, 0, nullptr);
    }

    void upload_buf(VkCommandBuffer cmd, GpuBuf& dst, const void* src_data, size_t bytes, VkDeviceSize& stg_cursor) {
        if (bytes == 0) return;
        const VkDeviceSize off = (stg_cursor + 15u) & ~VkDeviceSize{15u};
        std::memcpy(static_cast<uint8_t*>(stg_in_.mapped) + off, src_data, bytes);
        VkBufferCopy cp{off, 0, bytes};
        vkCmdCopyBuffer(cmd, stg_in_.buf, dst.buf, 1, &cp);
        stg_cursor = off + bytes;
    }

    void upload_buf(VkCommandBuffer cmd, GpuBuf& dst, const void* src_data, size_t bytes) {
        ensure_staging_in(bytes + 64u);
        VkDeviceSize cur = 0;
        upload_buf(cmd, dst, src_data, bytes, cur);
    }

    CachedFftPlan& get_r2c_plan(uint32_t fft_size, uint32_t batch_count, uint32_t slot, const GpuBuf& buf) {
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

        auto entry = std::make_unique<CachedFftPlan>();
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

    void record_r2c(VkCommandBuffer cmd, CachedFftPlan& plan) {
        VkFFTLaunchParams lp{};
        lp.commandBuffer = &cmd;
        lp.buffer = &plan.bound_buf;
        const VkFFTResult r = VkFFTAppend(&plan.app, -1, &lp);
        if (r != VKFFT_SUCCESS) {
            throw std::runtime_error("VkFFTAppend failed: " + std::to_string(static_cast<int>(r)));
        }
    }

    void readback_tile_u16(uint32_t width, uint32_t out_rows, RenderedTile& out_tile) const {
        const uint32_t out_half_w = (width + 1u) / 2u;
        const uint32_t stride_u16 = out_half_w * 2u;
        out_tile.quantized_db.resize(static_cast<size_t>(width) * static_cast<size_t>(out_rows));
        const auto* src = static_cast<const uint16_t*>(stg_out_.mapped);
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

    // =========================================================================
    // 1. Standard STFT Smooth (Linear & Mel, sub_frames >= 1, chunked for huge FFT)
    // =========================================================================
    DispatchResult run_stft_smooth(
        AudioDecoder& decoder,
        const SpectrogramConfig& cfg,
        const LodInfo& info,
        uint32_t generation_id,
        uint32_t tile_x,
        const std::function<bool()>& is_cancelled,
        RenderedTile& out_tile) {
        const uint32_t sr = std::max(1u, decoder.sample_rate());
        const uint32_t fft_size = cfg.fft_size();
        const uint32_t bins = cfg.num_bins();
        const uint32_t win_len = cfg.window_size;
        const int64_t half_win = static_cast<int64_t>(win_len / 2u);

        const uint64_t col_start = static_cast<uint64_t>(tile_x) * static_cast<uint64_t>(info.tile_width);
        if (col_start >= info.total_columns) return DispatchResult::Cancelled;
        const uint32_t width = static_cast<uint32_t>(
            std::min<uint64_t>(info.tile_width, info.total_columns - col_start));
        const int64_t step_samples = std::max<int64_t>(
            1, static_cast<int64_t>(std::llround(info.step_sec * static_cast<double>(sr))));

        const double hop_min_d = std::floor(static_cast<double>(win_len) * (1.0 - static_cast<double>(cfg.overlap_ratio)));
        const int64_t hop_min = std::max<int64_t>(8, static_cast<int64_t>(hop_min_d));
        uint32_t sub_frames = 1u;
        if (step_samples > 2 * hop_min) {
            const int64_t ratio = step_samples / std::max<int64_t>(hop_min, static_cast<int64_t>(win_len / 2u));
            sub_frames = static_cast<uint32_t>(std::clamp<int64_t>(ratio, 2, 6));
        }

        const int64_t first_center = static_cast<int64_t>(col_start) * step_samples;
        const int64_t last_center = static_cast<int64_t>(col_start + width - 1u) * step_samples +
            (sub_frames > 1u ? step_samples : 0);
        const int64_t read_start = first_center - half_win;
        const int64_t read_end = last_center + static_cast<int64_t>(win_len) - half_win;
        const size_t read_count = static_cast<size_t>(std::max<int64_t>(win_len, read_end - read_start));
        if (read_count > kMaxGpuPcmSamples) return DispatchResult::FallbackCpu;

        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;

        // Decode PCM & prepare tiny CPU metadata outside GPU lock
        std::vector<float> pcm;
        decoder.read_mono(read_start, read_count, cfg.channel_mode, cfg.channel_index, pcm);
        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;

        const WindowData win = make_window(cfg.window_fn, win_len, cfg.kaiser_beta);
        const bool use_mel = (info.freq_axis == FreqAxisMapping::Mel);
        const uint32_t out_rows = use_mel ? info.tile_height : bins;
        std::vector<MelRowSpanGpu> mel_gpu;
        if (use_mel) {
            mel_gpu = pack_mel_lut_gpu(MelProjectionLut::build(out_rows, bins, static_cast<double>(sr) * 0.5));
        }

        std::vector<int32_t> starts(static_cast<size_t>(width) * sub_frames);
        for (uint32_t x = 0; x < width; ++x) {
            const int64_t col_center = static_cast<int64_t>(col_start + x) * step_samples;
            if (sub_frames == 1u) {
                starts[x] = static_cast<int32_t>((col_center - half_win) - read_start);
            } else {
                for (uint32_t s = 0; s < sub_frames; ++s) {
                    const double frac = (static_cast<double>(s) + 0.5) / static_cast<double>(sub_frames) - 0.5;
                    const int64_t sub_center = col_center + static_cast<int64_t>(std::llround(frac * static_cast<double>(step_samples)));
                    starts[static_cast<size_t>(x) * sub_frames + s] =
                        static_cast<int32_t>((sub_center - half_win) - read_start);
                }
            }
        }

        // Compute VRAM-safe even column chunk size (must be even so 2-px packing aligns cleanly)
        const VkDeviceSize bytes_per_col = static_cast<VkDeviceSize>(sub_frames) *
            static_cast<VkDeviceSize>(fft_size + 2u) * sizeof(float);
        uint32_t max_cols = static_cast<uint32_t>(std::max<VkDeviceSize>(2, kMaxFftChunkBytes / std::max<VkDeviceSize>(bytes_per_col, 1)));
        max_cols = std::max(2u, max_cols & ~1u);
        const uint32_t chunk_cols = std::min(width, max_cols);

        std::lock_guard<std::mutex> lock(submit_mutex_);
        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
        if (!ready()) return DispatchResult::FallbackCpu;

        const uint32_t out_half_w = (width + 1u) / 2u;
        const VkDeviceSize out_bytes = static_cast<VkDeviceSize>(out_half_w) * out_rows * sizeof(uint32_t);
        const VkDeviceSize stg_need =
            pcm.size() * sizeof(float) + win.weights.size() * sizeof(float) +
            starts.size() * sizeof(int32_t) + mel_gpu.size() * sizeof(MelRowSpanGpu) + 256u;

        ensure_staging_in(stg_need);
        ensure_staging_out(out_bytes);
        ensure_device_buf(pcm_buf_, pcm.size() * sizeof(float));
        ensure_device_buf(win_buf_, win.weights.size() * sizeof(float));
        ensure_device_buf(starts_buf_, starts.size() * sizeof(int32_t));
        if (use_mel) ensure_device_buf(mel_lut_buf_, mel_gpu.size() * sizeof(MelRowSpanGpu));
        ensure_device_buf(out_q_buf_, out_bytes);

        const uint32_t max_fft_batch = next_pow2_clamped(chunk_cols * sub_frames, 32u);
        ensure_device_buf(fft_buf_0_, static_cast<VkDeviceSize>(max_fft_batch) * (fft_size + 2u) * sizeof(float));

        // Upload static inputs once, then run chunked FFT + mag/Mel projection
        for (uint32_t col_base = 0; col_base < width; col_base += chunk_cols) {
            if (col_base > 0 && is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
            const uint32_t bcols = std::min(chunk_cols, width - col_base);
            const uint32_t num_ffts = bcols * sub_frames;
            const uint32_t fft_batch = next_pow2_clamped(num_ffts, 32u);
            auto& plan = get_r2c_plan(fft_size, fft_batch, 0u, fft_buf_0_);

            VkCommandBuffer cmd = begin_cmd();
            if (col_base == 0) {
                VkDeviceSize cur = 0;
                upload_buf(cmd, pcm_buf_, pcm.data(), pcm.size() * sizeof(float), cur);
                upload_buf(cmd, win_buf_, win.weights.data(), win.weights.size() * sizeof(float), cur);
                upload_buf(cmd, starts_buf_, starts.data(), starts.size() * sizeof(int32_t), cur);
                if (use_mel) upload_buf(cmd, mel_lut_buf_, mel_gpu.data(), mel_gpu.size() * sizeof(MelRowSpanGpu), cur);
                barrier_compute(cmd);
            }

            // Window + zero-pad
            {
                struct Pc { uint32_t numFfts, winLen, fftSize, pcmLen, centerBase; } pc{
                    num_ffts, win_len, fft_size, static_cast<uint32_t>(pcm.size()), col_base * sub_frames};
                VkDescriptorSet ds = alloc_ds(pipe_stft_win_, {&pcm_buf_, &win_buf_, &starts_buf_, &fft_buf_0_});
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_stft_win_.pipe);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_stft_win_.layout, 0, 1, &ds, 0, nullptr);
                vkCmdPushConstants(cmd, pipe_stft_win_.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
                vkCmdDispatch(cmd, (num_ffts * fft_size + 255u) / 256u, 1, 1);
                barrier_compute(cmd);
            }

            // Batched R2C FFT
            record_r2c(cmd, plan);
            barrier_compute(cmd);

            // Magnitude -> dB (+ optional Mel LUT) -> packed uint16
            {
                const float inv_gc = static_cast<float>(1.0 / std::max(win.coherent_gain, 1e-12));
                struct Pc {
                    uint32_t width, colBase, batchCols, subFrames, srcBins, outRows, useMel;
                    float invGc, invGcTwo;
                } pc{width, col_base, bcols, sub_frames, bins, out_rows, use_mel ? 1u : 0u, inv_gc, 2.0f * inv_gc};
                VkDescriptorSet ds = alloc_ds(pipe_stft_mag_, {&fft_buf_0_, use_mel ? &mel_lut_buf_ : &dummy_buf_, &out_q_buf_});
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_stft_mag_.pipe);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_stft_mag_.layout, 0, 1, &ds, 0, nullptr);
                vkCmdPushConstants(cmd, pipe_stft_mag_.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
                const uint32_t bhalf = (bcols + 1u) / 2u;
                vkCmdDispatch(cmd, (bhalf + 15u) / 16u, (out_rows + 15u) / 16u, 1);
            }

            if (col_base + bcols >= width) {
                barrier_compute(cmd);
                VkBufferCopy cp{0, 0, out_bytes};
                vkCmdCopyBuffer(cmd, out_q_buf_.buf, stg_out_.buf, 1, &cp);
            }
            submit_wait(cmd);
        }

        out_tile.header.generation_id = generation_id;
        out_tile.header.width = width;
        out_tile.header.height = out_rows;
        out_tile.header.start_sec = static_cast<double>(first_center) / static_cast<double>(sr);
        out_tile.header.step_sec = info.step_sec;
        out_tile.stereo_pan.clear();
        readback_tile_u16(width, out_rows, out_tile);
        return DispatchResult::Rendered;
    }

    // =========================================================================
    // 2. STFT 2D Reassignment (Linear & Mel, chunked for huge FFT up to 262144)
    // =========================================================================
    DispatchResult run_stft_reassigned(
        AudioDecoder& decoder,
        const SpectrogramConfig& cfg,
        const LodInfo& info,
        uint32_t generation_id,
        uint32_t tile_x,
        const std::function<bool()>& is_cancelled,
        RenderedTile& out_tile) {
        const uint32_t sr = std::max(1u, decoder.sample_rate());
        const uint32_t win_len = cfg.window_size;
        const uint32_t fft_size = cfg.fft_size();
        const uint32_t bins = cfg.num_bins();
        const int64_t half_win = static_cast<int64_t>(win_len / 2u);

        const uint64_t col_start = static_cast<uint64_t>(tile_x) * static_cast<uint64_t>(info.tile_width);
        if (col_start >= info.total_columns) return DispatchResult::Cancelled;
        const uint32_t width = static_cast<uint32_t>(
            std::min<uint64_t>(info.tile_width, info.total_columns - col_start));
        const int64_t step_samples = std::max<int64_t>(
            1, static_cast<int64_t>(std::llround(info.step_sec * static_cast<double>(sr))));

        const double hop_min_d = std::floor(static_cast<double>(win_len) * (1.0 - static_cast<double>(cfg.overlap_ratio)));
        const int64_t hop_min = std::max<int64_t>(8, static_cast<int64_t>(hop_min_d));
        if (step_samples > 2 * hop_min) {
            // Coarse LOD: CPU path falls back to smooth STFT peak pooling
            return run_stft_smooth(decoder, cfg, info, generation_id, tile_x, is_cancelled, out_tile);
        }

        const double zp = static_cast<double>(fft_size) / static_cast<double>(std::max(1u, win_len));
        const double max_dk = std::max(2.5, 2.5 * zp);
        const double max_dx = std::clamp(0.35 * static_cast<double>(win_len) / static_cast<double>(step_samples), 1.0, 8.0);
        const int64_t halo = std::clamp<int64_t>(static_cast<int64_t>(std::ceil(max_dx)), 1, 8);

        const int64_t first_center = static_cast<int64_t>(col_start) * step_samples;
        const int64_t halo_first = (static_cast<int64_t>(col_start) - halo) * step_samples;
        const int64_t halo_last = (static_cast<int64_t>(col_start + width - 1u) + halo) * step_samples;
        const int64_t read_start = halo_first - half_win;
        const int64_t read_end = halo_last + static_cast<int64_t>(win_len) - half_win;
        const size_t read_count = static_cast<size_t>(std::max<int64_t>(win_len, read_end - read_start));
        if (read_count > kMaxGpuPcmSamples) return DispatchResult::FallbackCpu;

        // Guard sq/raw accumulator buffer size (width * bins * 4 bytes <= 128 MB -> up to 65536 FFT = 67 MB)
        const VkDeviceSize grid_bytes = static_cast<VkDeviceSize>(width) * bins * sizeof(float);
        if (grid_bytes > 160ULL * 1024u * 1024u) {
            return DispatchResult::FallbackCpu;
        }

        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
        std::vector<float> pcm;
        decoder.read_mono(read_start, read_count, cfg.channel_mode, cfg.channel_index, pcm);
        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;

        const ReassignWindowSet rwin = make_reassign_windows(cfg.window_fn, win_len, fft_size, cfg.kaiser_beta);
        const bool use_mel = (info.freq_axis == FreqAxisMapping::Mel);
        const uint32_t out_rows = use_mel ? info.tile_height : bins;
        std::vector<MelRowSpanGpu> mel_gpu;
        std::vector<float> inv_e;
        if (use_mel) {
            mel_gpu = pack_mel_lut_gpu(MelProjectionLut::build(out_rows, bins, static_cast<double>(sr) * 0.5));
        } else {
            inv_e.assign(out_rows, 1.0f);
        }

        const uint32_t total_cols = width + static_cast<uint32_t>(2 * halo);
        std::vector<int32_t> starts(total_cols);
        for (uint32_t c = 0; c < total_cols; ++c) {
            const int64_t rel_x = static_cast<int64_t>(c) - halo;
            const int64_t center = (static_cast<int64_t>(col_start) + rel_x) * step_samples;
            starts[c] = static_cast<int32_t>((center - half_win) - read_start);
        }

        // Chunk columns so 3 * chunk * (fft_size + 2) * 4 <= 96 MB
        const VkDeviceSize per_col_3 = 3ULL * static_cast<VkDeviceSize>(fft_size + 2u) * sizeof(float);
        const uint32_t chunk_cols = std::min(
            total_cols,
            static_cast<uint32_t>(std::max<VkDeviceSize>(16, (96ULL * 1024u * 1024u) / std::max<VkDeviceSize>(per_col_3, 1))));

        std::lock_guard<std::mutex> lock(submit_mutex_);
        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
        if (!ready()) return DispatchResult::FallbackCpu;

        const uint32_t out_half_w = (width + 1u) / 2u;
        const VkDeviceSize out_bytes = static_cast<VkDeviceSize>(out_half_w) * out_rows * sizeof(uint32_t);
        const VkDeviceSize stg_need =
            pcm.size() * sizeof(float) + 3u * win_len * sizeof(float) +
            starts.size() * sizeof(int32_t) + mel_gpu.size() * sizeof(MelRowSpanGpu) +
            inv_e.size() * sizeof(float) + 256u;

        ensure_staging_in(stg_need);
        ensure_staging_out(out_bytes);
        ensure_device_buf(pcm_buf_, pcm.size() * sizeof(float));
        ensure_device_buf(win_buf_, win_len * sizeof(float));
        ensure_device_buf(win_dg_buf_, win_len * sizeof(float));
        ensure_device_buf(win_tg_buf_, win_len * sizeof(float));
        ensure_device_buf(starts_buf_, starts.size() * sizeof(int32_t));
        if (use_mel) ensure_device_buf(mel_lut_buf_, mel_gpu.size() * sizeof(MelRowSpanGpu));
        else ensure_device_buf(inv_e_buf_, inv_e.size() * sizeof(float));
        ensure_device_buf(sq_buf_, grid_bytes);
        ensure_device_buf(raw_buf_, grid_bytes);
        ensure_device_buf(out_q_buf_, out_bytes);

        const uint32_t max_batch = next_pow2_clamped(chunk_cols, 32u);
        const VkDeviceSize fft_bytes = static_cast<VkDeviceSize>(max_batch) * (fft_size + 2u) * sizeof(float);
        ensure_device_buf(fft_buf_0_, fft_bytes);
        ensure_device_buf(fft_buf_1_, fft_bytes);
        ensure_device_buf(fft_buf_2_, fft_bytes);

        const float inv_gc = static_cast<float>(1.0 / std::max(rwin.base.coherent_gain, 1e-12));
        const float pow_edge = inv_gc * inv_gc;
        const float pow_int = 4.0f * pow_edge;
        const float dk_factor = static_cast<float>(static_cast<double>(fft_size) / kTwoPi);
        const float inv_step = static_cast<float>(1.0 / static_cast<double>(step_samples));

        for (uint32_t c_base = 0; c_base < total_cols; c_base += chunk_cols) {
            if (c_base > 0 && is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
            const uint32_t bcols = std::min(chunk_cols, total_cols - c_base);
            const uint32_t fft_batch = next_pow2_clamped(bcols, 32u);
            auto& plan0 = get_r2c_plan(fft_size, fft_batch, 0u, fft_buf_0_);
            auto& plan1 = get_r2c_plan(fft_size, fft_batch, 1u, fft_buf_1_);
            auto& plan2 = get_r2c_plan(fft_size, fft_batch, 2u, fft_buf_2_);
            CachedFftPlan* plans[3] = {&plan0, &plan1, &plan2};

            VkCommandBuffer cmd = begin_cmd();
            if (c_base == 0) {
                VkDeviceSize cur = 0;
                upload_buf(cmd, pcm_buf_, pcm.data(), pcm.size() * sizeof(float), cur);
                upload_buf(cmd, win_buf_, rwin.base.weights.data(), win_len * sizeof(float), cur);
                upload_buf(cmd, win_dg_buf_, rwin.deriv.data(), win_len * sizeof(float), cur);
                upload_buf(cmd, win_tg_buf_, rwin.ramp.data(), win_len * sizeof(float), cur);
                upload_buf(cmd, starts_buf_, starts.data(), starts.size() * sizeof(int32_t), cur);
                if (use_mel) upload_buf(cmd, mel_lut_buf_, mel_gpu.data(), mel_gpu.size() * sizeof(MelRowSpanGpu), cur);
                else upload_buf(cmd, inv_e_buf_, inv_e.data(), inv_e.size() * sizeof(float), cur);
                vkCmdFillBuffer(cmd, sq_buf_.buf, 0, grid_bytes, 0u);
                vkCmdFillBuffer(cmd, raw_buf_.buf, 0, grid_bytes, 0u);
                barrier_compute(cmd);
            }

            // Pack 3 windows (g, dg, tg)
            struct WinPc { uint32_t numFfts, winLen, fftSize, pcmLen, centerBase; } wpc{
                bcols, win_len, fft_size, static_cast<uint32_t>(pcm.size()), c_base};
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_stft_win_.pipe);
            vkCmdPushConstants(cmd, pipe_stft_win_.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(wpc), &wpc);
            const uint32_t wg_win = (bcols * fft_size + 255u) / 256u;
            const GpuBuf* wins[3] = {&win_buf_, &win_dg_buf_, &win_tg_buf_};
            GpuBuf* ffts[3] = {&fft_buf_0_, &fft_buf_1_, &fft_buf_2_};
            for (int w = 0; w < 3; ++w) {
                VkDescriptorSet ds = alloc_ds(pipe_stft_win_, {&pcm_buf_, wins[w], &starts_buf_, ffts[w]});
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_stft_win_.layout, 0, 1, &ds, 0, nullptr);
                vkCmdDispatch(cmd, wg_win, 1, 1);
            }
            barrier_compute(cmd);

            for (int w = 0; w < 3; ++w) record_r2c(cmd, *plans[w]);
            barrier_compute(cmd);

            // 2D Reassignment scatter
            {
                struct RPc {
                    uint32_t width, numCols;
                    int32_t colStartRel;
                    uint32_t srcBins, outBins, kBegin, kEnd;
                    float powScaleEdge, powScaleInt, dkFactor, invStepSamples, invEnbw, maxDk, maxDx, yScale;
                    uint32_t useBandW;
                } rpc{
                    width, bcols, static_cast<int32_t>(c_base) - static_cast<int32_t>(halo),
                    bins, bins, 0u, bins,
                    pow_edge, pow_int, dk_factor, inv_step, static_cast<float>(rwin.inv_enbw),
                    static_cast<float>(max_dk), static_cast<float>(max_dx), 1.0f, 0u};
                VkDescriptorSet ds = alloc_ds(pipe_reassign_2d_,
                    {&fft_buf_0_, &fft_buf_1_, &fft_buf_2_, &dummy_buf_, &sq_buf_, &raw_buf_});
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_reassign_2d_.pipe);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_reassign_2d_.layout, 0, 1, &ds, 0, nullptr);
                vkCmdPushConstants(cmd, pipe_reassign_2d_.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(rpc), &rpc);
                vkCmdDispatch(cmd, (bcols + 15u) / 16u, (bins + 15u) / 16u, 1);
            }

            if (c_base + bcols >= total_cols) {
                barrier_compute(cmd);
                struct FPc { uint32_t width, subFrames, srcBins, outRows, useMel; float wSq, wRaw; } fpc{
                    width, 1u, bins, out_rows, use_mel ? 1u : 0u, 0.88f, 0.12f};
                VkDescriptorSet ds = alloc_ds(pipe_mel_fin_,
                    {&sq_buf_, &raw_buf_, use_mel ? &mel_lut_buf_ : &dummy_buf_, use_mel ? &dummy_buf_ : &inv_e_buf_, &out_q_buf_});
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_mel_fin_.pipe);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_mel_fin_.layout, 0, 1, &ds, 0, nullptr);
                vkCmdPushConstants(cmd, pipe_mel_fin_.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(fpc), &fpc);
                vkCmdDispatch(cmd, (out_half_w + 15u) / 16u, (out_rows + 15u) / 16u, 1);
                barrier_compute(cmd);
                VkBufferCopy cp{0, 0, out_bytes};
                vkCmdCopyBuffer(cmd, out_q_buf_.buf, stg_out_.buf, 1, &cp);
            }
            submit_wait(cmd);
        }

        out_tile.header.generation_id = generation_id;
        out_tile.header.width = width;
        out_tile.header.height = out_rows;
        out_tile.header.start_sec = static_cast<double>(first_center) / static_cast<double>(sr);
        out_tile.header.step_sec = info.step_sec;
        out_tile.stereo_pan.clear();
        readback_tile_u16(width, out_rows, out_tile);
        return DispatchResult::Rendered;
    }

    // =========================================================================
    // 3. Multi-Res 3-Band Smooth (Linear & Mel, sub_frames >= 1)
    // =========================================================================
    DispatchResult run_multires_smooth(
        AudioDecoder& decoder,
        const SpectrogramConfig& cfg,
        const LodInfo& info,
        uint32_t generation_id,
        uint32_t tile_x,
        const std::function<bool()>& is_cancelled,
        RenderedTile& out_tile) {
        const uint32_t sr = std::max(1u, decoder.sample_rate());
        const MultiResBandPlan bplan = plan_multires_bands(cfg);
        const auto& band_wins = bplan.win_sizes;
        const auto& band_ffts = bplan.fft_sizes;
        const uint32_t max_win = bplan.max_win;
        const uint32_t max_fft = bplan.max_fft;
        const uint32_t bins = bplan.raw_bins;
        const bool use_mel = (info.freq_axis == FreqAxisMapping::Mel);
        const uint32_t out_rows = use_mel ? info.tile_height : bins;

        const uint64_t col_start = static_cast<uint64_t>(tile_x) * static_cast<uint64_t>(info.tile_width);
        if (col_start >= info.total_columns) return DispatchResult::Cancelled;
        const uint32_t width = static_cast<uint32_t>(
            std::min<uint64_t>(info.tile_width, info.total_columns - col_start));
        const int64_t step_samples = std::max<int64_t>(
            1, static_cast<int64_t>(std::llround(info.step_sec * static_cast<double>(sr))));

        const int64_t fine_hop = std::max<int64_t>(
            8, static_cast<int64_t>(std::floor(static_cast<double>(bplan.short_win) * (1.0 - static_cast<double>(cfg.overlap_ratio)))));
        uint32_t sub_frames = 1u;
        if (step_samples > 2 * fine_hop) {
            const int64_t ratio = step_samples / std::max<int64_t>(fine_hop, static_cast<int64_t>(bplan.short_win / 2u));
            sub_frames = static_cast<uint32_t>(std::clamp<int64_t>(ratio, 2, 6));
        }

        const int64_t half_max = static_cast<int64_t>(max_win / 2u);
        const int64_t first_center = static_cast<int64_t>(col_start) * step_samples;
        const int64_t last_center = static_cast<int64_t>(col_start + width - 1u) * step_samples +
            (sub_frames > 1u ? step_samples : 0);
        const int64_t read_start = first_center - half_max;
        const int64_t read_end = last_center + static_cast<int64_t>(max_win) - half_max;
        const size_t read_count = static_cast<size_t>(std::max<int64_t>(max_win, read_end - read_start));
        if (read_count > kMaxGpuPcmSamples) return DispatchResult::FallbackCpu;

        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
        std::vector<float> pcm;
        decoder.read_mono(read_start, read_count, cfg.channel_mode, cfg.channel_index, pcm);
        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;

        std::array<WindowData, 3> wins;
        for (size_t b = 0; b < 3; ++b) {
            wins[b] = make_window(cfg.window_fn, band_wins[b], cfg.kaiser_beta);
        }

        // Build per-band starts buffers (3 * width * sub_frames)
        const uint32_t total_ffts = width * sub_frames;
        std::array<std::vector<int32_t>, 3> band_starts;
        for (size_t b = 0; b < 3; ++b) {
            band_starts[b].resize(total_ffts);
            const int64_t hw = static_cast<int64_t>(band_wins[b] / 2u);
            for (uint32_t x = 0; x < width; ++x) {
                const int64_t col_center = static_cast<int64_t>(col_start + x) * step_samples;
                if (sub_frames == 1u) {
                    band_starts[b][x] = static_cast<int32_t>((col_center - hw) - read_start);
                } else {
                    for (uint32_t s = 0; s < sub_frames; ++s) {
                        const double frac = (static_cast<double>(s) + 0.5) / static_cast<double>(sub_frames) - 0.5;
                        const int64_t sc = col_center + static_cast<int64_t>(std::llround(frac * static_cast<double>(step_samples)));
                        band_starts[b][static_cast<size_t>(x) * sub_frames + s] =
                            static_cast<int32_t>((sc - hw) - read_start);
                    }
                }
            }
        }

        std::vector<MelRowSpanGpu> mel_all;
        std::vector<BlendRowGpu> blend_rows(out_rows);
        if (use_mel) {
            mel_all.resize(static_cast<size_t>(out_rows) * 3u);
            for (size_t b = 0; b < 3; ++b) {
                auto packed = pack_mel_lut_gpu(MelProjectionLut::build(out_rows, band_ffts[b] / 2u + 1u, static_cast<double>(sr) * 0.5));
                std::memcpy(mel_all.data() + b * out_rows, packed.data(), out_rows * sizeof(MelRowSpanGpu));
            }
            const double m_max = hz_to_mel(static_cast<double>(sr) * 0.5);
            const double inv_m1 = 1.0 / static_cast<double>(std::max(1u, out_rows - 1u));
            for (uint32_t y = 0; y < out_rows; ++y) {
                const double f = mel_to_hz(m_max * static_cast<double>(y) * inv_m1);
                if (f < 560.0) blend_rows[y] = {0, 0, 0.0f, 0.0f, 0.0f, 0, 0, 0};
                else if (f < 1000.0) blend_rows[y] = {0, 1, smoothstep_log(f, 560.0, 1000.0), 0.0f, 0.0f, 0, 0, 0};
                else if (f < 2250.0) blend_rows[y] = {1, 1, 0.0f, 0.0f, 0.0f, 0, 0, 0};
                else if (f < 4000.0) blend_rows[y] = {1, 2, smoothstep_log(f, 2250.0, 4000.0), 0.0f, 0.0f, 0, 0, 0};
                else blend_rows[y] = {2, 2, 0.0f, 0.0f, 0.0f, 0, 0, 0};
            }
        } else {
            const double hz_per_bin = static_cast<double>(sr) / static_cast<double>(max_fft);
            for (uint32_t k = 0; k < bins; ++k) {
                const double f = static_cast<double>(k) * hz_per_bin;
                uint32_t b0 = 0, b1 = 0;
                float t = 0.0f;
                if (f < 560.0) { b0 = 0; b1 = 0; }
                else if (f < 1000.0) { b0 = 0; b1 = 1; t = smoothstep_log(f, 560.0, 1000.0); }
                else if (f < 2250.0) { b0 = 1; b1 = 1; }
                else if (f < 4000.0) { b0 = 1; b1 = 2; t = smoothstep_log(f, 2250.0, 4000.0); }
                else { b0 = 2; b1 = 2; }
                const float r0 = static_cast<float>(band_ffts[b0]) / static_cast<float>(max_fft);
                const float r1 = static_cast<float>(band_ffts[b1]) / static_cast<float>(max_fft);
                blend_rows[k] = {b0, b1, t, static_cast<float>(k) * r0, static_cast<float>(k) * r1, 0, 0, 0};
            }
        }

        const VkDeviceSize bytes_per_col = static_cast<VkDeviceSize>(sub_frames) *
            static_cast<VkDeviceSize>(band_ffts[0] + band_ffts[1] + band_ffts[2] + 6u) * sizeof(float);
        uint32_t max_cols = static_cast<uint32_t>(std::max<VkDeviceSize>(2, (96ULL * 1024u * 1024u) / std::max<VkDeviceSize>(bytes_per_col, 1)));
        max_cols = std::max(2u, max_cols & ~1u);
        const uint32_t chunk_cols = std::min(width, max_cols);

        std::lock_guard<std::mutex> lock(submit_mutex_);
        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
        if (!ready()) return DispatchResult::FallbackCpu;

        const uint32_t out_half_w = (width + 1u) / 2u;
        const VkDeviceSize out_bytes = static_cast<VkDeviceSize>(out_half_w) * out_rows * sizeof(uint32_t);
        const VkDeviceSize stg_need =
            pcm.size() * sizeof(float) +
            (band_wins[0] + band_wins[1] + band_wins[2]) * sizeof(float) +
            3u * total_ffts * sizeof(int32_t) +
            mel_all.size() * sizeof(MelRowSpanGpu) +
            blend_rows.size() * sizeof(BlendRowGpu) + 512u;

        ensure_staging_in(stg_need);
        ensure_staging_out(out_bytes);
        ensure_device_buf(pcm_buf_, pcm.size() * sizeof(float));
        ensure_device_buf(win_buf_, band_wins[0] * sizeof(float));
        ensure_device_buf(win_dg_buf_, band_wins[1] * sizeof(float));
        ensure_device_buf(win_tg_buf_, band_wins[2] * sizeof(float));
        ensure_device_buf(starts_buf_, 3u * total_ffts * sizeof(int32_t));
        if (use_mel) ensure_device_buf(mel_lut_buf_, mel_all.size() * sizeof(MelRowSpanGpu));
        ensure_device_buf(blend_lut_buf_, blend_rows.size() * sizeof(BlendRowGpu));
        ensure_device_buf(out_q_buf_, out_bytes);

        const uint32_t max_batch = next_pow2_clamped(chunk_cols * sub_frames, 32u);
        ensure_device_buf(fft_buf_0_, static_cast<VkDeviceSize>(max_batch) * (band_ffts[0] + 2u) * sizeof(float));
        ensure_device_buf(fft_buf_1_, static_cast<VkDeviceSize>(max_batch) * (band_ffts[1] + 2u) * sizeof(float));
        ensure_device_buf(fft_buf_2_, static_cast<VkDeviceSize>(max_batch) * (band_ffts[2] + 2u) * sizeof(float));

        std::vector<int32_t> flat_starts(3u * total_ffts);
        for (size_t b = 0; b < 3; ++b) {
            std::memcpy(flat_starts.data() + b * total_ffts, band_starts[b].data(), total_ffts * sizeof(int32_t));
        }

        const GpuBuf* win_bufs[3] = {&win_buf_, &win_dg_buf_, &win_tg_buf_};
        GpuBuf* fft_bufs[3] = {&fft_buf_0_, &fft_buf_1_, &fft_buf_2_};

        for (uint32_t col_base = 0; col_base < width; col_base += chunk_cols) {
            if (col_base > 0 && is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
            const uint32_t bcols = std::min(chunk_cols, width - col_base);
            const uint32_t num_ffts = bcols * sub_frames;
            const uint32_t fft_batch = next_pow2_clamped(num_ffts, 32u);
            auto& plan0 = get_r2c_plan(band_ffts[0], fft_batch, 0u, fft_buf_0_);
            auto& plan1 = get_r2c_plan(band_ffts[1], fft_batch, 1u, fft_buf_1_);
            auto& plan2 = get_r2c_plan(band_ffts[2], fft_batch, 2u, fft_buf_2_);
            CachedFftPlan* plans[3] = {&plan0, &plan1, &plan2};

            VkCommandBuffer cmd = begin_cmd();
            if (col_base == 0) {
                VkDeviceSize cur = 0;
                upload_buf(cmd, pcm_buf_, pcm.data(), pcm.size() * sizeof(float), cur);
                upload_buf(cmd, win_buf_, wins[0].weights.data(), band_wins[0] * sizeof(float), cur);
                upload_buf(cmd, win_dg_buf_, wins[1].weights.data(), band_wins[1] * sizeof(float), cur);
                upload_buf(cmd, win_tg_buf_, wins[2].weights.data(), band_wins[2] * sizeof(float), cur);
                upload_buf(cmd, starts_buf_, flat_starts.data(), flat_starts.size() * sizeof(int32_t), cur);
                if (use_mel) upload_buf(cmd, mel_lut_buf_, mel_all.data(), mel_all.size() * sizeof(MelRowSpanGpu), cur);
                upload_buf(cmd, blend_lut_buf_, blend_rows.data(), blend_rows.size() * sizeof(BlendRowGpu), cur);
                barrier_compute(cmd);
            }

            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_stft_win_.pipe);
            for (uint32_t b = 0; b < 3; ++b) {
                struct Pc { uint32_t numFfts, winLen, fftSize, pcmLen, centerBase; } pc{
                    num_ffts, band_wins[b], band_ffts[b], static_cast<uint32_t>(pcm.size()),
                    b * total_ffts + col_base * sub_frames};
                VkDescriptorSet ds = alloc_ds(pipe_stft_win_, {&pcm_buf_, win_bufs[b], &starts_buf_, fft_bufs[b]});
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_stft_win_.layout, 0, 1, &ds, 0, nullptr);
                vkCmdPushConstants(cmd, pipe_stft_win_.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
                vkCmdDispatch(cmd, (num_ffts * band_ffts[b] + 255u) / 256u, 1, 1);
            }
            barrier_compute(cmd);

            for (uint32_t b = 0; b < 3; ++b) record_r2c(cmd, *plans[b]);
            barrier_compute(cmd);

            {
                struct BPc {
                    uint32_t width, colBase, batchCols, subFrames, outRows, useMel;
                    uint32_t bins0, bins1, bins2;
                    float invGc0, invGc1, invGc2;
                } bpc{
                    width, col_base, bcols, sub_frames, out_rows, use_mel ? 1u : 0u,
                    band_ffts[0] / 2u + 1u, band_ffts[1] / 2u + 1u, band_ffts[2] / 2u + 1u,
                    static_cast<float>(1.0 / std::max(wins[0].coherent_gain, 1e-12)),
                    static_cast<float>(1.0 / std::max(wins[1].coherent_gain, 1e-12)),
                    static_cast<float>(1.0 / std::max(wins[2].coherent_gain, 1e-12))};
                VkDescriptorSet ds = alloc_ds(pipe_multires_blend_,
                    {&fft_buf_0_, &fft_buf_1_, &fft_buf_2_, use_mel ? &mel_lut_buf_ : &dummy_buf_, &blend_lut_buf_, &out_q_buf_});
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_multires_blend_.pipe);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_multires_blend_.layout, 0, 1, &ds, 0, nullptr);
                vkCmdPushConstants(cmd, pipe_multires_blend_.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(bpc), &bpc);
                const uint32_t bhalf = (bcols + 1u) / 2u;
                vkCmdDispatch(cmd, (bhalf + 15u) / 16u, (out_rows + 15u) / 16u, 1);
            }

            if (col_base + bcols >= width) {
                barrier_compute(cmd);
                VkBufferCopy cp{0, 0, out_bytes};
                vkCmdCopyBuffer(cmd, out_q_buf_.buf, stg_out_.buf, 1, &cp);
            }
            submit_wait(cmd);
        }

        out_tile.header.generation_id = generation_id;
        out_tile.header.width = width;
        out_tile.header.height = out_rows;
        out_tile.header.start_sec = static_cast<double>(first_center) / static_cast<double>(sr);
        out_tile.header.step_sec = info.step_sec;
        out_tile.stereo_pan.clear();
        readback_tile_u16(width, out_rows, out_tile);
        return DispatchResult::Rendered;
    }

    // =========================================================================
    // 4. Multi-Res 3-Band 2D Reassignment (28x faster than CPU on RTX 3070 Ti!)
    // =========================================================================
    DispatchResult run_multires_reassigned(
        AudioDecoder& decoder,
        const SpectrogramConfig& cfg,
        const LodInfo& info,
        uint32_t generation_id,
        uint32_t tile_x,
        const std::function<bool()>& is_cancelled,
        RenderedTile& out_tile) {
        const uint32_t sr = std::max(1u, decoder.sample_rate());
        const MultiResBandPlan bplan = plan_multires_bands(cfg);
        const auto& band_wins = bplan.win_sizes;
        const auto& band_ffts = bplan.fft_sizes;
        const uint32_t max_win = bplan.max_win;
        const uint32_t max_fft = bplan.max_fft;
        const uint32_t bins = bplan.raw_bins;
        const bool use_mel = (info.freq_axis == FreqAxisMapping::Mel);
        const uint32_t out_rows = use_mel ? info.tile_height : bins;

        const uint64_t col_start = static_cast<uint64_t>(tile_x) * static_cast<uint64_t>(info.tile_width);
        if (col_start >= info.total_columns) return DispatchResult::Cancelled;
        const uint32_t width = static_cast<uint32_t>(
            std::min<uint64_t>(info.tile_width, info.total_columns - col_start));
        const int64_t step_samples = std::max<int64_t>(
            1, static_cast<int64_t>(std::llround(info.step_sec * static_cast<double>(sr))));

        const int64_t fine_hop = std::max<int64_t>(
            8, static_cast<int64_t>(std::floor(static_cast<double>(bplan.short_win) * (1.0 - static_cast<double>(cfg.overlap_ratio)))));
        if (step_samples > 2 * fine_hop) {
            return run_multires_smooth(decoder, cfg, info, generation_id, tile_x, is_cancelled, out_tile);
        }

        const double max_dx_global = std::clamp(0.35 * static_cast<double>(max_win) / static_cast<double>(step_samples), 1.0, 8.0);
        const int64_t halo = std::clamp<int64_t>(static_cast<int64_t>(std::ceil(max_dx_global)), 1, 8);

        const int64_t half_max = static_cast<int64_t>(max_win / 2u);
        const int64_t first_center = static_cast<int64_t>(col_start) * step_samples;
        const int64_t halo_first = (static_cast<int64_t>(col_start) - halo) * step_samples;
        const int64_t halo_last = (static_cast<int64_t>(col_start + width - 1u) + halo) * step_samples;
        const int64_t read_start = halo_first - half_max;
        const int64_t read_end = halo_last + static_cast<int64_t>(max_win) - half_max;
        const size_t read_count = static_cast<size_t>(std::max<int64_t>(max_win, read_end - read_start));
        if (read_count > kMaxGpuPcmSamples) return DispatchResult::FallbackCpu;

        const VkDeviceSize grid_bytes = static_cast<VkDeviceSize>(width) * bins * sizeof(float);
        if (grid_bytes > 160ULL * 1024u * 1024u) return DispatchResult::FallbackCpu;

        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
        std::vector<float> pcm;
        decoder.read_mono(read_start, read_count, cfg.channel_mode, cfg.channel_index, pcm);
        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;

        std::array<ReassignWindowSet, 3> rwins;
        std::array<std::vector<float>, 3> band_w;
        std::array<uint32_t, 3> k_begin{};
        std::array<uint32_t, 3> k_end{};
        for (size_t b = 0; b < 3; ++b) {
            rwins[b] = make_reassign_windows(cfg.window_fn, band_wins[b], band_ffts[b], cfg.kaiser_beta);
            const uint32_t b_bins = band_ffts[b] / 2u + 1u;
            const double b_hz = static_cast<double>(sr) / static_cast<double>(band_ffts[b]);
            band_w[b].resize(b_bins, 0.0f);
            uint32_t lo = b_bins, hi = 0u;
            for (uint32_t k = 0; k < b_bins; ++k) {
                const double f = static_cast<double>(k) * b_hz;
                float w = 0.0f;
                if (b == 0u) w = (f < 560.0) ? 1.0f : (f < 1000.0 ? (1.0f - smoothstep_log(f, 560.0, 1000.0)) : 0.0f);
                else if (b == 1u) {
                    if (f >= 560.0 && f < 1000.0) w = smoothstep_log(f, 560.0, 1000.0);
                    else if (f >= 1000.0 && f < 2250.0) w = 1.0f;
                    else if (f >= 2250.0 && f < 4000.0) w = 1.0f - smoothstep_log(f, 2250.0, 4000.0);
                } else {
                    w = (f >= 4000.0) ? 1.0f : (f >= 2250.0 ? smoothstep_log(f, 2250.0, 4000.0) : 0.0f);
                }
                band_w[b][k] = w;
                if (w > 1e-5f) { lo = std::min(lo, k); hi = k + 1u; }
            }
            k_begin[b] = lo;
            k_end[b] = hi;
        }

        std::vector<MelRowSpanGpu> mel_gpu;
        std::vector<float> inv_e;
        if (use_mel) mel_gpu = pack_mel_lut_gpu(MelProjectionLut::build(out_rows, bins, static_cast<double>(sr) * 0.5));
        else inv_e.assign(out_rows, 1.0f);

        const uint32_t total_cols = width + static_cast<uint32_t>(2 * halo);
        const uint32_t out_half_w = (width + 1u) / 2u;
        const VkDeviceSize out_bytes = static_cast<VkDeviceSize>(out_half_w) * out_rows * sizeof(uint32_t);
        const float inv_step = static_cast<float>(1.0 / static_cast<double>(step_samples));

        std::lock_guard<std::mutex> lock(submit_mutex_);
        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
        if (!ready()) return DispatchResult::FallbackCpu;

        ensure_staging_in(std::max<VkDeviceSize>(pcm.size() * sizeof(float) + 256u * 1024u, 2ULL * 1024u * 1024u));
        ensure_staging_out(out_bytes);
        ensure_device_buf(pcm_buf_, pcm.size() * sizeof(float));
        ensure_device_buf(sq_buf_, grid_bytes);
        ensure_device_buf(raw_buf_, grid_bytes);
        ensure_device_buf(out_q_buf_, out_bytes);
        if (use_mel) ensure_device_buf(mel_lut_buf_, mel_gpu.size() * sizeof(MelRowSpanGpu));
        else ensure_device_buf(inv_e_buf_, inv_e.size() * sizeof(float));

        // Upload PCM + clear grids once
        {
            VkCommandBuffer cmd = begin_cmd();
            VkDeviceSize cur = 0;
            upload_buf(cmd, pcm_buf_, pcm.data(), pcm.size() * sizeof(float), cur);
            if (use_mel) upload_buf(cmd, mel_lut_buf_, mel_gpu.data(), mel_gpu.size() * sizeof(MelRowSpanGpu), cur);
            else upload_buf(cmd, inv_e_buf_, inv_e.data(), inv_e.size() * sizeof(float), cur);
            vkCmdFillBuffer(cmd, sq_buf_.buf, 0, grid_bytes, 0u);
            vkCmdFillBuffer(cmd, raw_buf_.buf, 0, grid_bytes, 0u);
            submit_wait(cmd);
        }

        // Process each band sequentially (3 bands), chunked for huge FFTs
        for (uint32_t b = 0; b < 3; ++b) {
            if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
            if (k_begin[b] >= k_end[b]) continue;

            const uint32_t wlen = band_wins[b];
            const uint32_t bfft = band_ffts[b];
            const uint32_t b_bins = bfft / 2u + 1u;
            const int64_t hw = static_cast<int64_t>(wlen / 2u);
            std::vector<int32_t> starts(total_cols);
            for (uint32_t c = 0; c < total_cols; ++c) {
                const int64_t rel_x = static_cast<int64_t>(c) - halo;
                const int64_t center = (static_cast<int64_t>(col_start) + rel_x) * step_samples;
                starts[c] = static_cast<int32_t>((center - hw) - read_start);
            }

            const VkDeviceSize per_col_3 = 3ULL * static_cast<VkDeviceSize>(bfft + 2u) * sizeof(float);
            const uint32_t chunk_cols = std::min(
                total_cols,
                static_cast<uint32_t>(std::max<VkDeviceSize>(16, (96ULL * 1024u * 1024u) / std::max<VkDeviceSize>(per_col_3, 1))));
            const uint32_t max_batch = next_pow2_clamped(chunk_cols, 32u);
            const VkDeviceSize fft_bytes = static_cast<VkDeviceSize>(max_batch) * (bfft + 2u) * sizeof(float);

            ensure_device_buf(win_buf_, wlen * sizeof(float));
            ensure_device_buf(win_dg_buf_, wlen * sizeof(float));
            ensure_device_buf(win_tg_buf_, wlen * sizeof(float));
            ensure_device_buf(starts_buf_, starts.size() * sizeof(int32_t));
            ensure_device_buf(band_w_buf_, band_w[b].size() * sizeof(float));
            ensure_device_buf(fft_buf_0_, fft_bytes);
            ensure_device_buf(fft_buf_1_, fft_bytes);
            ensure_device_buf(fft_buf_2_, fft_bytes);

            const float inv_gc = static_cast<float>(1.0 / std::max(rwins[b].base.coherent_gain, 1e-12));
            const float pow_edge = inv_gc * inv_gc;
            const float pow_int = 4.0f * pow_edge;
            const float dk_factor = static_cast<float>(static_cast<double>(bfft) / kTwoPi);
            const double zp_b = static_cast<double>(bfft) / static_cast<double>(std::max(1u, wlen));
            const float max_dk = static_cast<float>(std::max(2.5, 2.5 * zp_b));
            const float max_dx = static_cast<float>(std::clamp(0.35 * static_cast<double>(wlen) / static_cast<double>(step_samples), 1.0, 8.0));
            const float y_scale = static_cast<float>(static_cast<double>(max_fft) / static_cast<double>(bfft));

            for (uint32_t c_base = 0; c_base < total_cols; c_base += chunk_cols) {
                const uint32_t bcols = std::min(chunk_cols, total_cols - c_base);
                const uint32_t fft_batch = next_pow2_clamped(bcols, 32u);
                auto& plan0 = get_r2c_plan(bfft, fft_batch, 0u, fft_buf_0_);
                auto& plan1 = get_r2c_plan(bfft, fft_batch, 1u, fft_buf_1_);
                auto& plan2 = get_r2c_plan(bfft, fft_batch, 2u, fft_buf_2_);
                CachedFftPlan* plans[3] = {&plan0, &plan1, &plan2};

                VkCommandBuffer cmd = begin_cmd();
                if (c_base == 0) {
                    VkDeviceSize cur = 0;
                    upload_buf(cmd, win_buf_, rwins[b].base.weights.data(), wlen * sizeof(float), cur);
                    upload_buf(cmd, win_dg_buf_, rwins[b].deriv.data(), wlen * sizeof(float), cur);
                    upload_buf(cmd, win_tg_buf_, rwins[b].ramp.data(), wlen * sizeof(float), cur);
                    upload_buf(cmd, starts_buf_, starts.data(), starts.size() * sizeof(int32_t), cur);
                    upload_buf(cmd, band_w_buf_, band_w[b].data(), band_w[b].size() * sizeof(float), cur);
                    barrier_compute(cmd);
                }

                struct WinPc { uint32_t numFfts, winLen, fftSize, pcmLen, centerBase; } wpc{
                    bcols, wlen, bfft, static_cast<uint32_t>(pcm.size()), c_base};
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_stft_win_.pipe);
                vkCmdPushConstants(cmd, pipe_stft_win_.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(wpc), &wpc);
                const uint32_t wg_win = (bcols * bfft + 255u) / 256u;
                const GpuBuf* wins[3] = {&win_buf_, &win_dg_buf_, &win_tg_buf_};
                GpuBuf* ffts[3] = {&fft_buf_0_, &fft_buf_1_, &fft_buf_2_};
                for (int w = 0; w < 3; ++w) {
                    VkDescriptorSet ds = alloc_ds(pipe_stft_win_, {&pcm_buf_, wins[w], &starts_buf_, ffts[w]});
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_stft_win_.layout, 0, 1, &ds, 0, nullptr);
                    vkCmdDispatch(cmd, wg_win, 1, 1);
                }
                barrier_compute(cmd);

                for (int w = 0; w < 3; ++w) record_r2c(cmd, *plans[w]);
                barrier_compute(cmd);

                struct RPc {
                    uint32_t width, numCols;
                    int32_t colStartRel;
                    uint32_t srcBins, outBins, kBegin, kEnd;
                    float powScaleEdge, powScaleInt, dkFactor, invStepSamples, invEnbw, maxDk, maxDx, yScale;
                    uint32_t useBandW;
                } rpc{
                    width, bcols, static_cast<int32_t>(c_base) - static_cast<int32_t>(halo),
                    b_bins, bins, k_begin[b], k_end[b],
                    pow_edge, pow_int, dk_factor, inv_step, static_cast<float>(rwins[b].inv_enbw),
                    max_dk, max_dx, y_scale, 1u};
                VkDescriptorSet ds = alloc_ds(pipe_reassign_2d_,
                    {&fft_buf_0_, &fft_buf_1_, &fft_buf_2_, &band_w_buf_, &sq_buf_, &raw_buf_});
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_reassign_2d_.pipe);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_reassign_2d_.layout, 0, 1, &ds, 0, nullptr);
                vkCmdPushConstants(cmd, pipe_reassign_2d_.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(rpc), &rpc);
                vkCmdDispatch(cmd, (bcols + 15u) / 16u, (k_end[b] - k_begin[b] + 15u) / 16u, 1);
                submit_wait(cmd);
            }
        }

        // Finalize + readback
        {
            VkCommandBuffer cmd = begin_cmd();
            struct FPc { uint32_t width, subFrames, srcBins, outRows, useMel; float wSq, wRaw; } fpc{
                width, 1u, bins, out_rows, use_mel ? 1u : 0u, 0.88f, 0.12f};
            VkDescriptorSet ds = alloc_ds(pipe_mel_fin_,
                {&sq_buf_, &raw_buf_, use_mel ? &mel_lut_buf_ : &dummy_buf_, use_mel ? &dummy_buf_ : &inv_e_buf_, &out_q_buf_});
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_mel_fin_.pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_mel_fin_.layout, 0, 1, &ds, 0, nullptr);
            vkCmdPushConstants(cmd, pipe_mel_fin_.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(fpc), &fpc);
            vkCmdDispatch(cmd, (out_half_w + 15u) / 16u, (out_rows + 15u) / 16u, 1);
            barrier_compute(cmd);
            VkBufferCopy cp{0, 0, out_bytes};
            vkCmdCopyBuffer(cmd, out_q_buf_.buf, stg_out_.buf, 1, &cp);
            submit_wait(cmd);
        }

        out_tile.header.generation_id = generation_id;
        out_tile.header.width = width;
        out_tile.header.height = out_rows;
        out_tile.header.start_sec = static_cast<double>(first_center) / static_cast<double>(sr);
        out_tile.header.step_sec = info.step_sec;
        out_tile.stereo_pan.clear();
        readback_tile_u16(width, out_rows, out_tile);
        return DispatchResult::Rendered;
    }

    // =========================================================================
    // 5. Wavelet VQT Smooth / SSWT 1D / 2D Reassignment (with sub_frames >= 1!)
    // =========================================================================
    DispatchResult run_morlet(
        AudioDecoder& decoder,
        const SpectrogramConfig& cfg,
        const LodInfo& info,
        uint32_t generation_id,
        uint32_t tile_x,
        bool synchrosqueeze,
        bool reassign_time,
        const std::function<bool()>& is_cancelled,
        RenderedTile& out_tile) {
        const uint32_t sr = std::max(1u, decoder.sample_rate());
        const uint32_t rows = info.tile_height;
        const double f_min = std::max(10.0, info.freq_min_hz);
        const double f_max = std::max(f_min * 2.0, info.freq_max_hz);
        const double q = std::clamp(static_cast<double>(cfg.wavelet_q), 4.0, 48.0);

        const uint64_t col_start = static_cast<uint64_t>(tile_x) * static_cast<uint64_t>(info.tile_width);
        if (col_start >= info.total_columns) return DispatchResult::Cancelled;
        const uint32_t width = static_cast<uint32_t>(
            std::min<uint64_t>(info.tile_width, info.total_columns - col_start));
        const int64_t step_samples = std::max<int64_t>(
            1, static_cast<int64_t>(std::llround(info.step_sec * static_cast<double>(sr))));

        constexpr double kFwhmFactor = 2.3548200450309493;
        const double gamma_hz = std::max(0.0, static_cast<double>(cfg.wavelet_vqt_gamma));
        const uint32_t n_oct = dsp::detail::choose_vqt_octave_fft(q, gamma_hz, sr);
        const uint32_t half_n = n_oct / 2u;

        uint32_t num_octaves = 1;
        while (num_octaves < 12u) {
            const double sr_oct = static_cast<double>(sr) / static_cast<double>(1u << (num_octaves - 1u));
            if (0.175 * sr_oct <= f_min) break;
            ++num_octaves;
        }

        const int64_t fine_hop = std::max<int64_t>(32, static_cast<int64_t>(sr / 250u));
        uint32_t sub_frames = 1u;
        if (step_samples > 2 * fine_hop) {
            const int64_t ratio = step_samples / fine_hop;
            // Cap coarse overview LODs (> 50 ms/col) at 2 sub-frames to keep LOD 0 cold load snappy
            // and reuse small cached VkFFT batch plans (<= 1024) instead of compiling 4096-batch plans.
            const int64_t max_subs = (step_samples > static_cast<int64_t>(sr / 20u)) ? 2 : 6;
            sub_frames = static_cast<uint32_t>(std::clamp<int64_t>(ratio, 2, max_subs));
        }

        const bool enable_2d = synchrosqueeze && reassign_time && (sub_frames == 1u);
        const uint32_t mode = enable_2d ? 2u : (synchrosqueeze ? 1u : 0u);
        constexpr double kMaxMorletShiftSec = 0.045;
        constexpr int64_t kMaxMorletHaloCols = 200;

        const double log_ratio = std::log(f_max / f_min);
        const double inv_log_ratio = 1.0 / std::max(log_ratio, 1e-12);
        const double inv_rows_m1 = (rows > 1u) ? (1.0 / static_cast<double>(rows - 1u)) : 0.0;
        const double bins_per_oct = (rows > 1u) ? (static_cast<double>(rows - 1u) / std::log2(f_max / f_min)) : 48.0;
        const double max_shift_cap = std::max(3.0, 0.85 * bins_per_oct);
        const double max_col_cap = std::min(
            kMaxMorletShiftSec / std::max(info.step_sec, 1e-9),
            static_cast<double>(kMaxMorletHaloCols));

        struct OctKernPack {
            std::vector<MorletKernMetaGpu> metas;
            std::vector<float> weights;
            std::vector<float> dweights;
            int64_t halo = 0;
        };
        std::vector<OctKernPack> oct_packs(num_octaves);
        std::vector<double> row_freq_hz(rows, f_min);
        std::vector<double> row_sigma_hz(rows, 1.0);
        std::vector<double> row_max_shift(rows, 2.0);
        int64_t global_halo = 0;

        for (uint32_t row = 0; row < rows; ++row) {
            const double f_hz = f_min * std::exp(log_ratio * static_cast<double>(row) * inv_rows_m1);
            const double sigma_ideal = dsp::detail::compute_vqt_fwhm_ideal_hz(f_hz, q, gamma_hz) / kFwhmFactor;

            uint32_t chosen_oct = 0;
            for (uint32_t o = 1; o < num_octaves; ++o) {
                const double sr_oct_cand = static_cast<double>(sr) / static_cast<double>(1u << o);
                if (f_hz <= 0.35 * sr_oct_cand && (f_hz + 3.5 * sigma_ideal) <= 0.45 * sr_oct_cand) chosen_oct = o;
                else break;
            }
            const double sr_oct = static_cast<double>(sr) / static_cast<double>(1u << chosen_oct);
            const double fwhm_hz = dsp::detail::compute_vqt_fwhm_hz(f_hz, q, gamma_hz, sr, sr_oct, n_oct);
            const double sigma_hz = fwhm_hz / kFwhmFactor;
            row_freq_hz[row] = f_hz;
            row_sigma_hz[row] = sigma_hz;

            const double sigma_rel = sigma_hz / std::max(f_hz, 1.0);
            const double max_shift = std::clamp(2.8 * (bins_per_oct / std::log(2.0)) * sigma_rel, 2.0, max_shift_cap);
            row_max_shift[row] = max_shift;

            double col_shift_cap = 0.0;
            if (enable_2d) {
                const double sigma_t_sec = 1.0 / std::max(kTwoPi * sigma_hz, 1e-6);
                col_shift_cap = std::clamp(2.4 * sigma_t_sec / std::max(info.step_sec, 1e-9), 0.5, std::max(1.0, max_col_cap));
            }
            if (enable_2d) {
                const int64_t h_row = std::clamp<int64_t>(static_cast<int64_t>(std::ceil(col_shift_cap)), 1, kMaxMorletHaloCols);
                oct_packs[chosen_oct].halo = std::max(oct_packs[chosen_oct].halo, h_row);
                global_halo = std::max(global_halo, h_row);
            }

            const double u = f_hz / sr_oct;
            const double sigma = std::max(sigma_hz / sr_oct, 0.75 / static_cast<double>(n_oct));
            const int m_lo_r = static_cast<int>(std::floor((u - 4.2 * sigma) * static_cast<double>(n_oct)));
            const int m_hi_r = static_cast<int>(std::ceil((u + 4.2 * sigma) * static_cast<double>(n_oct)));
            const uint32_t m_lo = static_cast<uint32_t>(std::clamp(m_lo_r, 1, static_cast<int>(half_n - 1u)));
            const uint32_t m_hi = static_cast<uint32_t>(std::clamp(m_hi_r, static_cast<int>(m_lo), static_cast<int>(half_n - 1u)));

            auto& pack = oct_packs[chosen_oct];
            const uint32_t w_off = static_cast<uint32_t>(pack.weights.size());
            pack.metas.push_back({row, m_lo, m_hi, w_off, static_cast<float>(max_shift), static_cast<float>(col_shift_cap), 0u, 0u});

            const double inv_sig2 = 1.0 / (sigma * sigma);
            const double inv_2sig2 = 0.5 * inv_sig2;
            const double dc_corr = std::exp(-u * u * inv_2sig2);
            const double peak_gain = (dc_corr > 1e-6) ? std::max(1e-6, 1.0 - dc_corr * dc_corr) : 1.0;
            const double inv_pg = 1.0 / peak_gain;
            for (uint32_t m = m_lo; m <= m_hi; ++m) {
                const double fm = static_cast<double>(m) / static_cast<double>(n_oct);
                const double df = fm - u;
                const double e_main = std::exp(-df * df * inv_2sig2);
                double g = e_main;
                double dg = -df * inv_sig2 * e_main;
                if (dc_corr > 1e-6) {
                    const double e_dc = dc_corr * std::exp(-fm * fm * inv_2sig2);
                    g = (g - e_dc) * inv_pg;
                    dg = (dg + fm * inv_sig2 * e_dc) * inv_pg;
                }
                pack.weights.push_back(static_cast<float>(g));
                if (enable_2d) pack.dweights.push_back(static_cast<float>(dg));
            }
        }

        const int64_t halo = enable_2d ? global_halo : 0;
        const int64_t max_decim = 1LL << (num_octaves - 1u);
        const int64_t margin_samples = (static_cast<int64_t>(half_n) + 32) * max_decim;
        const int64_t first_center = static_cast<int64_t>(col_start) * step_samples;
        const int64_t halo_first = (static_cast<int64_t>(col_start) - halo) * step_samples;
        const int64_t halo_last = (static_cast<int64_t>(col_start + width - 1u) + halo) * step_samples +
            (sub_frames > 1u ? step_samples : 0);

        auto floor_align = [](int64_t v, int64_t align) noexcept -> int64_t {
            const int64_t r = v % align;
            return r < 0 ? (v - r - align) : (v - r);
        };
        const int64_t read_start = floor_align(halo_first - margin_samples, max_decim);
        const int64_t read_end = halo_last + margin_samples + max_decim;
        const size_t read_count = static_cast<size_t>(std::max<int64_t>(n_oct, read_end - read_start));

        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;

        std::vector<float> inv_e(rows, 1.0f);
        if (synchrosqueeze) {
            std::vector<double> target_energy(rows, 0.0);
            for (uint32_t r = 0; r < rows; ++r) {
                const double fr = row_freq_hz[r];
                const double sr_hz = std::max(row_sigma_hz[r], 1e-6);
                const double inv_2sig2_hz = 0.5 / (sr_hz * sr_hz);
                const double dc_r = std::exp(-fr * fr * inv_2sig2_hz);
                const double inv_pg_r = (dc_r > 1e-6) ? (1.0 / std::max(1e-6, 1.0 - dc_r * dc_r)) : 1.0;
                const int span = static_cast<int>(std::ceil(row_max_shift[r]));
                const int y0 = std::max(0, static_cast<int>(r) - span);
                const int y1 = std::min(static_cast<int>(rows) - 1, static_cast<int>(r) + span);
                for (int y = y0; y <= y1; ++y) {
                    const double fy = row_freq_hz[static_cast<size_t>(y)];
                    const double df = fy - fr;
                    double g = std::exp(-df * df * inv_2sig2_hz);
                    if (dc_r > 1e-6) g = (g - dc_r * std::exp(-fy * fy * inv_2sig2_hz)) * inv_pg_r;
                    target_energy[static_cast<size_t>(y)] += g * g;
                }
            }
            for (uint32_t y = 0; y < rows; ++y) {
                inv_e[y] = static_cast<float>(1.0 / std::max(target_energy[y], 1.0));
            }
        }

        // GPU Direct-FFT Sparse Coarse-LOD Fast Path:
        // Whenever a coarse overview tile spans > 4M samples (e.g. LOD 0 of a 4-min 44.1/96 kHz song
        // or a 3-hour live recording), skip the 10-stage FIR octave pyramid completely and evaluate
        // VQT Morlet / 1D SSWT directly on GPU using compact centered Tukey FFT frames (~10-25 ms/tile!).
        constexpr size_t kMaxOctaveBatchPcm = 4u * 1024u * 1024u;
        if (!enable_2d && read_count > kMaxOctaveBatchPcm) {
            const uint32_t n_fft = (sr <= 48000u) ? 16384u : ((sr <= 96000u) ? 32768u : 65536u);
            const uint32_t half_fft = n_fft / 2u;
            const uint32_t coarse_subs =
                (step_samples <= static_cast<int64_t>(n_fft) || step_samples > static_cast<int64_t>(sr))
                    ? 1u
                    : std::min<uint32_t>(sub_frames, 2u);
            const uint32_t virtual_w = width * coarse_subs;
            const double sr_d = static_cast<double>(sr);
            const double inv_n_fft = 1.0 / static_cast<double>(n_fft);

            // Pick VRAM-bounded chunk size (<= 16 MB per FFT batch -> fits inside pre-warmed 20 MB fft_buf_0_)
            const uint32_t max_chunk_ffts = (n_fft <= 16384u) ? 256u : ((n_fft <= 32768u) ? 128u : 64u);
            const uint32_t chunk_cols = std::max(1u, std::min(width, max_chunk_ffts / coarse_subs));

            // Gather PCM outside GPU lock:
            // - Normal songs (<= 48 MB tile span): ONE direct batch read uploaded ONCE to oct_bufs_[0] (ZERO 64 MB repacking!)
            // - Multi-hour recordings (> 48 MB span): sparse per-column reads packed compactly.
            const int64_t span_first = first_center - static_cast<int64_t>(half_fft);
            const int64_t span_last = static_cast<int64_t>(col_start + width - 1u) * step_samples +
                (coarse_subs > 1u ? step_samples : 0) + static_cast<int64_t>(half_fft);
            const size_t span_samples = static_cast<size_t>(std::max<int64_t>(n_fft, span_last - span_first));
            const bool direct_pcm_upload = !decoder.exceeds_pcm_cache() && (span_samples <= kMaxGpuPcmSamples);

            std::vector<float> full_pcm;
            std::vector<int32_t> all_centers(virtual_w, 0);
            std::vector<float> packed_frames;

            if (direct_pcm_upload) {
                decoder.read_mono(span_first, span_samples, cfg.channel_mode, cfg.channel_index, full_pcm);
                if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
                for (uint32_t x = 0; x < width; ++x) {
                    const int64_t col_center = static_cast<int64_t>(col_start + x) * step_samples;
                    for (uint32_t s = 0; s < coarse_subs; ++s) {
                        const int64_t center = (coarse_subs == 1u)
                            ? col_center
                            : (col_center + static_cast<int64_t>(std::llround(
                                  ((static_cast<double>(s) + 0.5) / static_cast<double>(coarse_subs) - 0.5) *
                                  static_cast<double>(step_samples))));
                        all_centers[x * coarse_subs + s] = static_cast<int32_t>(center - span_first);
                    }
                }
            } else {
                packed_frames.assign(static_cast<size_t>(virtual_w) * n_fft, 0.0f);
                std::vector<float> tmp_frame;
                for (uint32_t x = 0; x < width; ++x) {
                    if ((x & 15u) == 0u && is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
                    const int64_t col_center = static_cast<int64_t>(col_start + x) * step_samples;
                    for (uint32_t s = 0; s < coarse_subs; ++s) {
                        const int64_t center = (coarse_subs == 1u)
                            ? col_center
                            : (col_center + static_cast<int64_t>(std::llround(
                                  ((static_cast<double>(s) + 0.5) / static_cast<double>(coarse_subs) - 0.5) *
                                  static_cast<double>(step_samples))));
                        const int64_t f_start = center - static_cast<int64_t>(half_fft);
                        decoder.read_mono(f_start, n_fft, cfg.channel_mode, cfg.channel_index, tmp_frame);
                        float* dst = packed_frames.data() + static_cast<size_t>(x * coarse_subs + s) * n_fft;
                        std::memcpy(dst, tmp_frame.data(), std::min<size_t>(tmp_frame.size(), n_fft) * sizeof(float));
                    }
                }
            }

            const uint32_t max_b_ffts = chunk_cols * coarse_subs;
            std::vector<int32_t> chunk_centers(max_b_ffts);
            std::vector<uint32_t> chunk_col_to_fft(max_b_ffts);
            for (uint32_t i = 0; i < max_b_ffts; ++i) {
                chunk_centers[i] = static_cast<int32_t>(i * n_fft + half_fft);
                chunk_col_to_fft[i] = i;
            }

            const uint32_t out_half_w = (width + 1u) / 2u;
            const VkDeviceSize out_bytes = static_cast<VkDeviceSize>(out_half_w) * rows * sizeof(uint32_t);
            const VkDeviceSize grid_bytes = static_cast<VkDeviceSize>(virtual_w) * rows * sizeof(float);

            std::lock_guard<std::mutex> lock(submit_mutex_);
            if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
            if (!ready()) return DispatchResult::FallbackCpu;

            // Build or reuse cached Direct-FFT Morlet kernels (eliminates ~200k exp() per tile)
            const DirectKernCacheKey dkey{sr, rows, n_fft, f_min, f_max, q, gamma_hz};
            if (!(dir_kern_key_ == dkey)) {
                dir_kern_metas_.clear();
                dir_kern_weights_.clear();
                dir_kern_metas_.reserve(rows);
                for (uint32_t row = 0; row < rows; ++row) {
                    const double f_hz = row_freq_hz[row];
                    const double sigma_hz = row_sigma_hz[row];
                    const double u = f_hz / sr_d;
                    const double sigma = std::max(sigma_hz / sr_d, 0.75 * inv_n_fft);
                    const int m_lo_r = static_cast<int>(std::floor((u - 4.2 * sigma) * static_cast<double>(n_fft)));
                    const int m_hi_r = static_cast<int>(std::ceil((u + 4.2 * sigma) * static_cast<double>(n_fft)));
                    const uint32_t m_lo = static_cast<uint32_t>(std::clamp(m_lo_r, 1, static_cast<int>(half_fft - 1u)));
                    const uint32_t m_hi = static_cast<uint32_t>(std::clamp(m_hi_r, static_cast<int>(m_lo), static_cast<int>(half_fft - 1u)));

                    const uint32_t w_off = static_cast<uint32_t>(dir_kern_weights_.size());
                    dir_kern_metas_.push_back({row, m_lo, m_hi, w_off, static_cast<float>(row_max_shift[row]), 0.0f, 0u, 0u});

                    const double inv_2sig2 = 0.5 / (sigma * sigma);
                    const double dc_corr = std::exp(-u * u * inv_2sig2);
                    const double peak_gain = (dc_corr > 1e-6) ? std::max(1e-6, 1.0 - dc_corr * dc_corr) : 1.0;
                    const double inv_pg = 1.0 / peak_gain;
                    for (uint32_t m = m_lo; m <= m_hi; ++m) {
                        const double fm = static_cast<double>(m) * inv_n_fft;
                        const double df = fm - u;
                        double g = std::exp(-df * df * inv_2sig2);
                        if (dc_corr > 1e-6) g = (g - dc_corr * std::exp(-fm * fm * inv_2sig2)) * inv_pg;
                        dir_kern_weights_.push_back(static_cast<float>(g));
                    }
                }
                dir_tukey_ = make_tukey_window_shared(n_fft, 0.25);
                dir_kern_key_ = dkey;
            }

            const VkDeviceSize pcm_upload_bytes = direct_pcm_upload
                ? (full_pcm.size() * sizeof(float))
                : (static_cast<VkDeviceSize>(max_b_ffts) * n_fft * sizeof(float));
            const VkDeviceSize meta_bytes =
                dir_tukey_.size() * sizeof(float) + inv_e.size() * sizeof(float) +
                dir_kern_metas_.size() * sizeof(MorletKernMetaGpu) + dir_kern_weights_.size() * sizeof(float) +
                max_b_ffts * sizeof(int32_t) + chunk_col_to_fft.size() * sizeof(uint32_t) + 512u;

            ensure_staging_in(pcm_upload_bytes + meta_bytes);
            ensure_staging_out(out_bytes);
            ensure_device_buf(oct_bufs_[0], pcm_upload_bytes);
            ensure_device_buf(tukey_buf_, dir_tukey_.size() * sizeof(float));
            ensure_device_buf(inv_e_buf_, inv_e.size() * sizeof(float));
            ensure_device_buf(kern_meta_buf_, dir_kern_metas_.size() * sizeof(MorletKernMetaGpu));
            ensure_device_buf(kern_w_buf_, dir_kern_weights_.size() * sizeof(float));
            ensure_device_buf(starts_buf_, max_b_ffts * sizeof(int32_t));
            ensure_device_buf(col_to_fft_buf_, chunk_col_to_fft.size() * sizeof(uint32_t));
            ensure_device_buf(sq_buf_, grid_bytes);
            ensure_device_buf(raw_buf_, grid_bytes);
            ensure_device_buf(out_q_buf_, out_bytes);

            // Always reuse the single fixed batch plan (max_chunk_ffts = 256 / 128 / 64) even on partial
            // last tiles so partial chunks NEVER trigger a ~250 ms cold glslang VkFFT plan compilation!
            const uint32_t fixed_fft_batch = max_chunk_ffts;
            ensure_device_buf(fft_buf_0_, static_cast<VkDeviceSize>(fixed_fft_batch) * (n_fft + 2u) * sizeof(float));
            auto& plan = get_r2c_plan(n_fft, fixed_fft_batch, 0u, fft_buf_0_);

            const float amp_s = 2.0f / static_cast<float>(n_fft);
            const float pow_s = amp_s * amp_s;
            const uint32_t dir_mode = synchrosqueeze ? 1u : 0u;

            for (uint32_t col_base = 0; col_base < width; col_base += chunk_cols) {
                if (col_base > 0 && is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
                const uint32_t bcols = std::min(chunk_cols, width - col_base);
                const uint32_t b_ffts = bcols * coarse_subs;

                VkCommandBuffer cmd = begin_cmd();
                VkDeviceSize cur = 0;
                if (col_base == 0) {
                    upload_buf(cmd, tukey_buf_, dir_tukey_.data(), dir_tukey_.size() * sizeof(float), cur);
                    upload_buf(cmd, inv_e_buf_, inv_e.data(), inv_e.size() * sizeof(float), cur);
                    upload_buf(cmd, kern_meta_buf_, dir_kern_metas_.data(), dir_kern_metas_.size() * sizeof(MorletKernMetaGpu), cur);
                    upload_buf(cmd, kern_w_buf_, dir_kern_weights_.data(), dir_kern_weights_.size() * sizeof(float), cur);
                    upload_buf(cmd, col_to_fft_buf_, chunk_col_to_fft.data(), chunk_col_to_fft.size() * sizeof(uint32_t), cur);
                    if (direct_pcm_upload) {
                        upload_buf(cmd, oct_bufs_[0], full_pcm.data(), full_pcm.size() * sizeof(float), cur);
                    } else {
                        upload_buf(cmd, starts_buf_, chunk_centers.data(), chunk_centers.size() * sizeof(int32_t), cur);
                    }
                    vkCmdFillBuffer(cmd, sq_buf_.buf, 0, grid_bytes, 0u);
                    vkCmdFillBuffer(cmd, raw_buf_.buf, 0, grid_bytes, 0u);
                }
                if (direct_pcm_upload) {
                    upload_buf(cmd, starts_buf_, all_centers.data() + col_base * coarse_subs, b_ffts * sizeof(int32_t), cur);
                } else {
                    const float* chunk_src = packed_frames.data() + static_cast<size_t>(col_base * coarse_subs) * n_fft;
                    upload_buf(cmd, oct_bufs_[0], chunk_src, static_cast<size_t>(b_ffts) * n_fft * sizeof(float), cur);
                }
                barrier_compute(cmd);

                {
                    const uint32_t pcm_len_u = direct_pcm_upload
                        ? static_cast<uint32_t>(full_pcm.size())
                        : (b_ffts * n_fft);
                    struct MPc { uint32_t numFfts, nOct, halfN, pcmLen; } mpc{b_ffts, n_fft, half_fft, pcm_len_u};
                    VkDescriptorSet ds = alloc_ds(pipe_morlet_win_, {&oct_bufs_[0], &starts_buf_, &tukey_buf_, &fft_buf_0_});
                    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_morlet_win_.pipe);
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_morlet_win_.layout, 0, 1, &ds, 0, nullptr);
                    vkCmdPushConstants(cmd, pipe_morlet_win_.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(mpc), &mpc);
                    vkCmdDispatch(cmd, (b_ffts * n_fft + 255u) / 256u, 1, 1);
                    barrier_compute(cmd);
                }

                record_r2c(cmd, plan);
                barrier_compute(cmd);

                {
                    struct EPc {
                        uint32_t width, rows, numCols;
                        int32_t oHalo;
                        uint32_t numKernels, specBins, mode;
                        float powScale, invNOct, fMin, fMax, invLogRatio, srOct, decimInvStep;
                    } epc{
                        virtual_w, rows, b_ffts, -static_cast<int32_t>(col_base * coarse_subs),
                        rows, half_fft + 1u, dir_mode,
                        pow_s, static_cast<float>(inv_n_fft), static_cast<float>(f_min), static_cast<float>(f_max),
                        static_cast<float>(inv_log_ratio), static_cast<float>(sr_d), 0.0f};
                    VkDescriptorSet ds = alloc_ds(pipe_morlet_eval_,
                        {&fft_buf_0_, &col_to_fft_buf_, &kern_meta_buf_, &kern_w_buf_,
                         &dummy_buf_, &sq_buf_, &raw_buf_});
                    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_morlet_eval_.pipe);
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_morlet_eval_.layout, 0, 1, &ds, 0, nullptr);
                    vkCmdPushConstants(cmd, pipe_morlet_eval_.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(epc), &epc);
                    vkCmdDispatch(cmd, (b_ffts + 15u) / 16u, (rows + 15u) / 16u, 1);
                }

                if (col_base + bcols >= width) {
                    barrier_compute(cmd);
                    const float w_sq = synchrosqueeze ? 0.94f : 0.0f;
                    const float w_raw = synchrosqueeze ? 0.06f : 1.0f;
                    struct FPc { uint32_t width, subFrames, srcBins, outRows, useMel; float wSq, wRaw; } fpc{
                        width, coarse_subs, rows, rows, 0u, w_sq, w_raw};
                    VkDescriptorSet ds = alloc_ds(pipe_mel_fin_,
                        {&sq_buf_, &raw_buf_, &dummy_buf_, &inv_e_buf_, &out_q_buf_});
                    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_mel_fin_.pipe);
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_mel_fin_.layout, 0, 1, &ds, 0, nullptr);
                    vkCmdPushConstants(cmd, pipe_mel_fin_.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(fpc), &fpc);
                    vkCmdDispatch(cmd, (out_half_w + 15u) / 16u, (rows + 15u) / 16u, 1);
                    barrier_compute(cmd);
                    VkBufferCopy cp{0, 0, out_bytes};
                    vkCmdCopyBuffer(cmd, out_q_buf_.buf, stg_out_.buf, 1, &cp);
                }
                submit_wait(cmd);
            }

            out_tile.header.generation_id = generation_id;
            out_tile.header.width = width;
            out_tile.header.height = rows;
            out_tile.header.start_sec = static_cast<double>(first_center) / static_cast<double>(sr);
            out_tile.header.step_sec = info.step_sec;
            out_tile.stereo_pan.clear();
            readback_tile_u16(width, rows, out_tile);
            return DispatchResult::Rendered;
        }

        if (read_count > kMaxGpuPcmSamples) return DispatchResult::FallbackCpu;

        std::vector<float> pcm;
        decoder.read_mono(read_start, read_count, cfg.channel_mode, cfg.channel_index, pcm);
        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;

        const std::vector<float> tukey = make_tukey_window_shared(n_oct, 0.25);
        const uint32_t virtual_width = width * sub_frames;

        // Precompute full-rate sample centers for all virtual columns (including halo for 2D)
        // Note: when enable_2d == true, sub_frames == 1 so virtual_width == width!
        struct OctDispatch {
            uint32_t oct = 0;
            uint32_t num_cols = 0;
            int64_t o_halo = 0;
            std::vector<int32_t> unique_centers;
            std::vector<uint32_t> col_to_fft;
        };
        std::vector<OctDispatch> dispatches;
        size_t max_unique_ffts = 0;
        size_t max_col_to_fft = 0;
        size_t max_kern_metas = 0;
        size_t max_kern_w = 0;

        for (uint32_t o = 0; o < num_octaves; ++o) {
            if (oct_packs[o].metas.empty()) continue;
            const int64_t decim = 1LL << o;
            const int64_t o_halo = enable_2d ? oct_packs[o].halo : 0;
            const uint32_t n_cols = virtual_width + static_cast<uint32_t>(2 * o_halo);

            OctDispatch od;
            od.oct = o;
            od.num_cols = n_cols;
            od.o_halo = o_halo;
            od.col_to_fft.resize(n_cols);
            od.unique_centers.reserve(n_cols);

            int64_t last_c = std::numeric_limits<int64_t>::min();
            for (uint32_t ci = 0; ci < n_cols; ++ci) {
                int64_t sample_center = 0;
                if (sub_frames == 1u) {
                    const int64_t rel_x = static_cast<int64_t>(ci) - o_halo;
                    sample_center = (static_cast<int64_t>(col_start) + rel_x) * step_samples;
                } else {
                    const uint32_t x = ci / sub_frames;
                    const uint32_t s = ci - x * sub_frames;
                    const double frac = (static_cast<double>(s) + 0.5) / static_cast<double>(sub_frames) - 0.5;
                    sample_center = static_cast<int64_t>(col_start + x) * step_samples +
                        static_cast<int64_t>(std::llround(frac * static_cast<double>(step_samples)));
                }
                const int64_t c = (sample_center - read_start + (decim / 2)) / decim;
                if (c != last_c) {
                    last_c = c;
                    od.unique_centers.push_back(static_cast<int32_t>(c));
                }
                od.col_to_fft[ci] = static_cast<uint32_t>(od.unique_centers.size() - 1u);
            }

            max_unique_ffts = std::max(max_unique_ffts, od.unique_centers.size());
            max_col_to_fft = std::max(max_col_to_fft, od.col_to_fft.size());
            max_kern_metas = std::max(max_kern_metas, oct_packs[o].metas.size());
            max_kern_w = std::max(max_kern_w, oct_packs[o].weights.size());
            dispatches.push_back(std::move(od));
        }

        const uint32_t out_half_w = (width + 1u) / 2u;
        const VkDeviceSize out_bytes = static_cast<VkDeviceSize>(out_half_w) * rows * sizeof(uint32_t);
        const VkDeviceSize grid_bytes = static_cast<VkDeviceSize>(virtual_width) * rows * sizeof(float);

        std::lock_guard<std::mutex> lock(submit_mutex_);
        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
        if (!ready()) return DispatchResult::FallbackCpu;

        const VkDeviceSize max_stg = std::max<VkDeviceSize>(
            pcm.size() * sizeof(float) + tukey.size() * sizeof(float) + inv_e.size() * sizeof(float) + 256u,
            max_unique_ffts * sizeof(int32_t) + max_col_to_fft * sizeof(uint32_t) +
                max_kern_metas * sizeof(MorletKernMetaGpu) + 2u * max_kern_w * sizeof(float) + 512u);

        ensure_staging_in(max_stg);
        ensure_staging_out(out_bytes);
        ensure_device_buf(tukey_buf_, tukey.size() * sizeof(float));
        ensure_device_buf(inv_e_buf_, inv_e.size() * sizeof(float));
        ensure_device_buf(sq_buf_, grid_bytes);
        ensure_device_buf(raw_buf_, grid_bytes);
        ensure_device_buf(out_q_buf_, out_bytes);
        ensure_device_buf(starts_buf_, std::max<size_t>(1, max_unique_ffts) * sizeof(int32_t));
        ensure_device_buf(col_to_fft_buf_, std::max<size_t>(1, max_col_to_fft) * sizeof(uint32_t));
        ensure_device_buf(kern_meta_buf_, std::max<size_t>(1, max_kern_metas) * sizeof(MorletKernMetaGpu));
        ensure_device_buf(kern_w_buf_, std::max<size_t>(1, max_kern_w) * sizeof(float));
        if (enable_2d) ensure_device_buf(kern_dw_buf_, std::max<size_t>(1, max_kern_w) * sizeof(float));

        const uint32_t max_fft_batch = next_pow2_clamped(static_cast<uint32_t>(max_unique_ffts), 32u);
        ensure_device_buf(fft_buf_0_, static_cast<VkDeviceSize>(max_fft_batch) * (n_oct + 2u) * sizeof(float));

        std::vector<uint32_t> oct_lens(num_octaves);
        oct_lens[0] = static_cast<uint32_t>(pcm.size());
        ensure_device_buf(oct_bufs_[0], pcm.size() * sizeof(float));
        for (uint32_t o = 1; o < num_octaves; ++o) {
            oct_lens[o] = (oct_lens[o - 1] + 1u) / 2u;
            ensure_device_buf(oct_bufs_[o], static_cast<VkDeviceSize>(oct_lens[o]) * sizeof(float));
        }

        // Step A: upload PCM + tukey + inv_e, clear grids, run GPU 31-tap FIR octave decimation pyramid
        {
            VkCommandBuffer cmd = begin_cmd();
            VkDeviceSize cur = 0;
            upload_buf(cmd, oct_bufs_[0], pcm.data(), pcm.size() * sizeof(float), cur);
            upload_buf(cmd, tukey_buf_, tukey.data(), tukey.size() * sizeof(float), cur);
            upload_buf(cmd, inv_e_buf_, inv_e.data(), inv_e.size() * sizeof(float), cur);
            vkCmdFillBuffer(cmd, sq_buf_.buf, 0, grid_bytes, 0u);
            vkCmdFillBuffer(cmd, raw_buf_.buf, 0, grid_bytes, 0u);
            barrier_compute(cmd);

            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_decimate2_.pipe);
            for (uint32_t o = 1; o < num_octaves; ++o) {
                struct DPc { uint32_t nIn, nOut; } dpc{oct_lens[o - 1], oct_lens[o]};
                VkDescriptorSet ds = alloc_ds(pipe_decimate2_, {&oct_bufs_[o - 1], &fir_taps_buf_, &oct_bufs_[o]});
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_decimate2_.layout, 0, 1, &ds, 0, nullptr);
                vkCmdPushConstants(cmd, pipe_decimate2_.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(dpc), &dpc);
                vkCmdDispatch(cmd, (oct_lens[o] + 255u) / 256u, 1, 1);
                barrier_compute(cmd);
            }
            submit_wait(cmd);
        }

        // Step B: per-octave deduplicated Tukey FFT + Morlet / SSWT / 2D Reassignment kernel eval
        const float amp_scale = 2.0f / static_cast<float>(n_oct);
        const float pow_scale = amp_scale * amp_scale;
        const float inv_n_oct = static_cast<float>(1.0 / static_cast<double>(n_oct));
        const double inv_step_samples = 1.0 / static_cast<double>(step_samples);

        for (size_t di = 0; di < dispatches.size(); ++di) {
            if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
            const auto& od = dispatches[di];
            const auto& pack = oct_packs[od.oct];
            const uint32_t num_ffts = static_cast<uint32_t>(od.unique_centers.size());
            const uint32_t fft_batch = next_pow2_clamped(num_ffts, 32u);
            auto& plan = get_r2c_plan(n_oct, fft_batch, 0u, fft_buf_0_);

            VkCommandBuffer cmd = begin_cmd();
            VkDeviceSize cur = 0;
            upload_buf(cmd, starts_buf_, od.unique_centers.data(), od.unique_centers.size() * sizeof(int32_t), cur);
            upload_buf(cmd, col_to_fft_buf_, od.col_to_fft.data(), od.col_to_fft.size() * sizeof(uint32_t), cur);
            upload_buf(cmd, kern_meta_buf_, pack.metas.data(), pack.metas.size() * sizeof(MorletKernMetaGpu), cur);
            upload_buf(cmd, kern_w_buf_, pack.weights.data(), pack.weights.size() * sizeof(float), cur);
            if (enable_2d) upload_buf(cmd, kern_dw_buf_, pack.dweights.data(), pack.dweights.size() * sizeof(float), cur);
            barrier_compute(cmd);

            // Morlet centered-phase Tukey window
            {
                struct MPc { uint32_t numFfts, nOct, halfN, pcmLen; } mpc{num_ffts, n_oct, half_n, oct_lens[od.oct]};
                VkDescriptorSet ds = alloc_ds(pipe_morlet_win_, {&oct_bufs_[od.oct], &starts_buf_, &tukey_buf_, &fft_buf_0_});
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_morlet_win_.pipe);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_morlet_win_.layout, 0, 1, &ds, 0, nullptr);
                vkCmdPushConstants(cmd, pipe_morlet_win_.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(mpc), &mpc);
                vkCmdDispatch(cmd, (num_ffts * n_oct + 255u) / 256u, 1, 1);
                barrier_compute(cmd);
            }

            // Batched R2C FFT
            record_r2c(cmd, plan);
            barrier_compute(cmd);

            // Morlet / SSWT / 2D eval
            {
                const double sr_oct = static_cast<double>(sr) / static_cast<double>(1u << od.oct);
                const float decim_inv_step = static_cast<float>(static_cast<double>(1LL << od.oct) * inv_step_samples);
                struct EPc {
                    uint32_t width, rows, numCols;
                    int32_t oHalo;
                    uint32_t numKernels, specBins, mode;
                    float powScale, invNOct, fMin, fMax, invLogRatio, srOct, decimInvStep;
                } epc{
                    virtual_width, rows, od.num_cols, static_cast<int32_t>(od.o_halo),
                    static_cast<uint32_t>(pack.metas.size()), half_n + 1u, mode,
                    pow_scale, inv_n_oct, static_cast<float>(f_min), static_cast<float>(f_max),
                    static_cast<float>(inv_log_ratio), static_cast<float>(sr_oct), decim_inv_step};
                VkDescriptorSet ds = alloc_ds(pipe_morlet_eval_,
                    {&fft_buf_0_, &col_to_fft_buf_, &kern_meta_buf_, &kern_w_buf_,
                     enable_2d ? &kern_dw_buf_ : &dummy_buf_, &sq_buf_, &raw_buf_});
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_morlet_eval_.pipe);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_morlet_eval_.layout, 0, 1, &ds, 0, nullptr);
                vkCmdPushConstants(cmd, pipe_morlet_eval_.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(epc), &epc);
                vkCmdDispatch(cmd, (od.num_cols + 15u) / 16u, (static_cast<uint32_t>(pack.metas.size()) + 15u) / 16u, 1);
            }

            if (di + 1u == dispatches.size()) {
                barrier_compute(cmd);
                const float w_sq = (mode == 2u) ? 0.88f : ((mode == 1u) ? 0.94f : 0.0f);
                const float w_raw = (mode == 2u) ? 0.12f : ((mode == 1u) ? 0.06f : 1.0f);
                struct FPc { uint32_t width, subFrames, srcBins, outRows, useMel; float wSq, wRaw; } fpc{
                    width, sub_frames, rows, rows, 0u, w_sq, w_raw};
                VkDescriptorSet ds = alloc_ds(pipe_mel_fin_,
                    {&sq_buf_, &raw_buf_, &dummy_buf_, &inv_e_buf_, &out_q_buf_});
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_mel_fin_.pipe);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_mel_fin_.layout, 0, 1, &ds, 0, nullptr);
                vkCmdPushConstants(cmd, pipe_mel_fin_.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(fpc), &fpc);
                vkCmdDispatch(cmd, (out_half_w + 15u) / 16u, (rows + 15u) / 16u, 1);
                barrier_compute(cmd);
                VkBufferCopy cp{0, 0, out_bytes};
                vkCmdCopyBuffer(cmd, out_q_buf_.buf, stg_out_.buf, 1, &cp);
            }
            submit_wait(cmd);
        }

        out_tile.header.generation_id = generation_id;
        out_tile.header.width = width;
        out_tile.header.height = rows;
        out_tile.header.start_sec = static_cast<double>(first_center) / static_cast<double>(sr);
        out_tile.header.step_sec = info.step_sec;
        out_tile.stereo_pan.clear();
        readback_tile_u16(width, rows, out_tile);
        return DispatchResult::Rendered;
    }
};

VulkanComputeEngine& singleton_engine() {
    static VulkanComputeEngine eng;
    return eng;
}

}  // namespace

ComputeBackendInfo backend_info() {
    return singleton_engine().info();
}

void prewarm() {
    if (!g_gpu_enabled.load(std::memory_order_acquire)) return;
    singleton_engine().prewarm_plans();
}

void set_enabled(bool enabled) noexcept {
    g_gpu_enabled.store(enabled, std::memory_order_release);
}

bool is_enabled() noexcept {
    return g_gpu_enabled.load(std::memory_order_acquire);
}

DispatchResult try_compute_tile(
    AudioDecoder& decoder,
    const SpectrogramConfig& eff_cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled,
    RenderedTile& out_tile) {
    if (!g_gpu_enabled.load(std::memory_order_acquire)) {
        return DispatchResult::FallbackCpu;
    }
    return singleton_engine().compute_tile(decoder, eff_cfg, info, generation_id, tile_x, is_cancelled, out_tile);
}

}  // namespace tonemap::dsp::vk

#endif  // TONEMAP_ENABLE_VULKAN
