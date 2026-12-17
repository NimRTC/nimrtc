# Slice: e-p1-embedded-audio

## 目的
为嵌入式 Linux/SoC 补一个直接的 ALSA 音频设备后端（I2S 麦克风/扬声器），
不依赖 PortAudio 的桌面栈。

## 现状核实（写规格时的树状态，main @ db4f5ae）

- **已在**：`audio_device` 有 PortAudio（WASAPI/ALSA/JACK/CoreAudio）与 synthetic 后端。
- **缺**：不经过 PortAudio 的轻量 ALSA 后端（嵌入式常见无 PulseAudio/无桌面栈），
  以及 I2S 采样率/缓冲区可配置。

## 范围
要改的：
- `src/modules/audio_device/**`

只读参考：
- 只读 `src/modules/audio_device/include/nimrtc/audio_device/audio_device.hpp`（现有公共 API）
- 只读 `src/modules/audio_device/src/portaudio_backend.cpp`（现有后端的接缝用法）

## 需求
1. 新增 ALSA 直连后端（id `alsa-direct`），实现现有音频设备 seam；
2. 采样率、声道、周期大小可配置；
3. 无 ALSA 开发库时该后端不编译（CMake 探测），其它后端不受影响；
4. 默认仍用现有后端，行为不变。

## 验收标准
1. 无 ALSA 库时不注册 `alsa-direct`，build 绿；验证方式：配置 + 构建。
2. 有 ALSA 时，synthetic 设备往返一段 PCM，采样数一致；
   验证方式：单测（无设备时 `test.skip`）。
3. 默认后端不变；验证方式：回归单测。

## 设计

**分层**：libasound 调用全部收在私有接口 `detail::AlsaPcmDevice` 之后
（`src/modules/audio_device/src/alsa_device.hpp`）。`AlsaDirectSource` /
`AlsaDirectSink` 只面对这个接口，因此周期尺寸、环形缓冲、统计这些逻辑
可以在任意主机上被合成 PCM 驱动测试；`alsa_pcm_linux.cpp` 才是真正的
`snd_pcm_*` 实现（含 FLOAT_LE → S16_LE 的诚实降级），非 Linux 或未探测到
ALSA 头文件时是返回 `nullptr` / 空列表的桩。

**配置面**：采样率、声道、周期大小复用现有的 `plugins::AudioDeviceFormat`
字段（`sample_rate_hz` / `channels` / `frames_per_buffer`），不新增词汇。
`frames_per_buffer` 就是延迟旋钮：48 kHz 下 480 帧是 10 ms，128 帧是低延迟调法。
`open()` 之后 `config()` 报告的是硬件**授予**的值，而不是请求值。

**CMake 探测**：`find_path(alsa/asoundlib.h)` + `find_library(asound)`，
两者都在才定义 `NIMRTC_HAS_ALSA=1` 并链接；否则保持默认的 0。
libasound 是平台自带的库（与 Android 的 `aaudio`、OHOS 的 `ohaudio` 同类），
不是需要 vendor 的三方依赖，L5 不受影响。

**注册**：工厂在 `audio_device.cpp` 里以 id `"alsa-direct"` 注册进
`core::PluginRegistry` 的 audio-source / audio-sink 槽位，且只在
`alsa_direct_available()` 为真时注册。既有后端（portaudio / synthetic /
system-audio …）的注册顺序与默认行为完全不变。

**公共头**：`src/modules/audio_device/include/nimrtc/audio_device/alsa_direct.hpp`
进入 ADR-015 清单，基线计数 216 → 217。

## 风险
1. 交叉编译时需要目标 Sysroot；应对：CMake 探测，缺失即关闭。
