#pragma once

namespace tonemap::dsp::vk {

const char* shader_stft_window_pad_glsl() noexcept;
const char* shader_stft_mag_mel_glsl() noexcept;
const char* shader_multires_blend_glsl() noexcept;
const char* shader_stft_reassign_2d_glsl() noexcept;
const char* shader_mel_finalize_glsl() noexcept;
const char* shader_decimate2_glsl() noexcept;
const char* shader_morlet_window_glsl() noexcept;
const char* shader_morlet_eval_glsl() noexcept;
const char* shader_pcm_mix_slice_glsl() noexcept;

}  // namespace tonemap::dsp::vk
