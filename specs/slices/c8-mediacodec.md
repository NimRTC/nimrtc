# Slice: c8-mediacodec

## Spec

**C7 留下的最后一块 Android 平台后端：把 MediaCodec 从诚实桩变成真实实现。**
C7 已把 Android 变成「能配置、能编译、有 CI」的一条腿，但
`src/modules/h264/src/hw_backends.cpp` 里的 MediaCodec 行仍是桩：
`available()` 恒 false、`create()` 恒 nullptr。本片用 NDK 的
`AMediaCodec`（`<media/NdkMediaCodec.h>`）实现真正的 H.264 编解码器，
让 Android 上的硬件编解码走同一条 `plugins::IVideoEncoder` /
`plugins::IVideoDecoder` 接缝。

来源：只读 `docs/plan/mobile-platform.md`、只读
`docs/plan/v1.4x-base-capabilities-plan.md` §1 C6。

## Summary

`mediacodec_encoder.cpp`：AMediaCodec H.264 编码 + 解码；Android 链接
`mediandk`；非 Android 平台导出诚实桩符号（available=false、
create=nullptr），与 VA-API / DXVA 的写法一致。

## 目标

1. 新增 `src/modules/h264/src/mediacodec_encoder.cpp`：
   - `bool mediacodec_h264_available() noexcept;`
   - `std::unique_ptr<plugins::IVideoEncoder> make_mediacodec_h264_encoder(plugins::VideoCodecConfig);`
   - `std::unique_ptr<plugins::IVideoDecoder> make_mediacodec_h264_decoder(plugins::VideoCodecConfig);`
   - Android 分支：`AMediaCodec_createEncoderByType("video/avc")`、
     `AMediaCodec_configure`（宽高/码率/帧率/关键帧间隔）、输入 I420 上传、
     输出 Annex B（从 `AMediaCodec_getOutputBuffer` 取 buf，必要时补 SPS/PPS）、
     解码方向读 NV12 输出并转 I420。
   - 非 Android 分支：三个符号的桩实现。
2. `hw_backends.cpp`：MediaCodec 行改为调用上述符号（照 VA-API 的
   `HAS_VAAPI` 写法用 `HAS_MEDIACODEC`），注册编码器与解码器。
3. `src/modules/h264/CMakeLists.txt`：编译新源文件；`if(ANDROID)`
   时 `target_link_libraries(nimrtc_h264 PRIVATE mediandk log)`。
4. 定向测试：`test_hw_backends` 在非 Android 主机上断言
   MediaCodec 接缝的诚实行为（不存在该行时不崩溃；若注册则 available=false
   且 create=nullptr）。Windows 上现有 h264 测试全部保持通过。

## 与其它片的边界（本片**不做**）

- **不做** 真机运行验证（没有设备；与 C7 边界一致）。
- **不做** H.265 / AV1 的 MediaCodec。
- **不做** 零拷贝 Surface 输出（本片走 ByteBuffer 的 CPU 路径）。

> **只读清单**（分开成条）：
>
> - 只读 `docs/plan/mobile-platform.md` —— 平台计划不改
> - 只读 `docs/plan/v1.4x-base-capabilities-plan.md` §1 C6 —— 计划不改
> - 只读 `CMakePresets.json` —— preset 不改（C7 已建好 android-arm64）

## 范围

- `src/modules/h264/src/mediacodec_encoder.cpp`
- `src/modules/h264/src/hw_backends.cpp`
- `src/modules/h264/CMakeLists.txt`
- `src/modules/h264/tests/test_hw_backends.cpp`
- `tests/acceptance/c8-mediacodec/**`

## 设计

MediaCodec 是 NDK 平台库（`libmediandk`），和 Windows 的 ole32、Android 的
`aaudio` 一样作为系统库链接（L5 不受影响）。编解码器被包进
`plugins::IVideoEncoder` / `IVideoDecoder` 适配器，注册进现有的
`HwVideoBackendRegistry`，优先级 420（Sunshine 的阶梯：NVENC 450 >
NVDEC 430 > MediaCodec 420 > VideoToolbox 400 > …）。

非 Android 平台仍然导出同名符号（桩），这样 `hw_backends.cpp` 的
dispatch 代码在每一平台都能编译，而且「没有这个后端」是显式的
`nullptr` 而不是链接错误。

## 验收标准

1. `mediacodec_encoder.cpp` 存在，且定义了三个入口符号。
   验证方式：验收脚本读源码断言。
2. Android 分支包含 `AMediaCodec_createEncoderByType` 与
   `AMediaCodec_configure`；非 Android 分支返回 nullptr / false。
   验证方式：验收脚本读源码断言。
3. `hw_backends.cpp` 的 MediaCodec 行不再是一个恒 false 的桩，而是调用
   `mediacodec_h264_available()`。
   验证方式：验收脚本读源码断言。
4. `CMakeLists.txt` 在 Android 上链接 `mediandk`。
   验证方式：验收脚本读 CMake 文件断言。
5. 验收文件没有遗留 `test.todo`。

## Checklists

- [ ] `mediacodec_encoder.cpp`（Android 实现 + 非 Android 桩）
- [ ] `hw_backends.cpp` 接线
- [ ] CMake 链接 `mediandk`
- [ ] 测试与验收套件绿

## 归属

**`1.4.x` Track C**（`docs/plan/v1.4x-base-capabilities-plan.md` C6 的收尾）。
