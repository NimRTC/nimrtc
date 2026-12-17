# Slice: e-p1-v4l2m2m

## 目的
给嵌入式 SoC（Rockchip MPP、Jetson、Allwinner 等）补一个 V4L2 Memory-to-Memory
硬件编解码后端，让具身设备能用板载硬件编解码器做低功耗上行，而不是只用 NVENC/NVDEC/VAAPI。

## 现状核实（写规格时的树状态，main @ db4f5ae）

- **已在**：`video_capture` 有 V4L2 摄像头采集（本片不改它）；
  硬件编解码后端有 NVENC/NVDEC/AMF/QSV/VAAPI/DXVA/oneVPL。
- **缺**：V4L2-M2M 编码/解码后端（`/dev/videoX` 的 M2M 接口），
  以及它在 AV1/H.264/H.265 之间的能力探测。

## 范围
要改的：
- `src/modules/video_codec_v4l2m2m/**`（新模块：CMakeLists + include + src + tests）
- `src/modules/CMakeLists.txt`（新增 `NIMRTC_MODULE_VIDEO_CODEC_V4L2M2M` 守卫）
- `CMakeLists.txt`（新增模块选项，默认 OFF）
- `src/core/CMakeLists.txt`（模块开启时给 `nimrtc_core_objects` 定义 `NIMRTC_HAS_V4L2M2M`）
- `src/core/include/nimrtc/core/registry.hpp`（注册器声明，与 VP9 同形）
- `src/core/src/pal_default_registrars.cpp`（注册器表项）
- `tests/acceptance/e-p1-v4l2m2m/**`（本切片的验收套件）

只读参考：
- 只读 `src/modules/video_capture/src/platform/linux/v4l2_camera.cpp`（现有 V4L2 摄像头采集，参考它的 ioctl 用法）
- 只读 `src/modules/h264/`（现有硬件编码器的接口用法）
- 只读 `src/plugins/include/nimrtc/plugins/video_codec.hpp`

## 需求
1. 新模块实现 `plugins::IVideoCodec` 的编码与解码工厂，id 为 `v4l2m2m`；
2. 能力探测：设备不存在或格式不支持时 `open()` 返回 `kErrUnsupported`，不崩溃；
3. 默认 OFF，与其它硬件后端一致；不引入系统加密/SRTP 依赖（L5）；
4. 模块自包含（L3）：自己的 CMakeLists、include、src、tests。

## 验收标准
1. 无 `/dev/video*` M2M 设备时，工厂仍注册但 `open()` 返回 `kErrUnsupported`；
   验证方式：单测在 synthetic 设备上断言。
2. 支持时，一次 H.264 编码往返产出可解码码流；
   验证方式：单测（有设备时跑，无设备时 `test.skip` 并说明原因）。
3. `NIMRTC_MODULE_VIDEO_CODEC_V4L2M2M=OFF` 时 build 不受影响；
   验证方式：配置 + 构建。

## 设计

**分层**：内核相关代码全部收在私有接口 `detail::M2mDevice` 之后
（`src/modules/video_codec_v4l2m2m/src/v4l2_device.hpp`）。`V4l2M2mEncoder` / `V4l2M2mDecoder` 只面对这个接口，
因此编解码逻辑可在任意主机上被合成设备驱动测试；`v4l2m2m_linux.cpp` 才是
ioctl 实现（`VIDIOC_QUERYCAP` / `S_FMT` / `REQBUFS` / `mmap` / `QBUF` / `DQBUF` /
`STREAMON`），非 Linux 主机上是返回 `nullptr` 的桩。

**双队列**：M2M 设备的 `OUTPUT` 队列吃输入（编码：原始 YUV；解码：码流），
`CAPTURE` 队列吐输出（编码：码流；解码：原始 YUV）。同时支持单平面
（`V4L2_CAP_VIDEO_M2M`）与多平面（`V4L2_CAP_VIDEO_M2M_MPLANE`，Rockchip MPP
与现代驱动走这条）。

**平面处理**：输入帧按 stride 逐行拷成紧凑 I420 再入队；解码输出常见 NV12，
因此 `nv12_to_i420` 负责把交织的 UV 拆成 U / V 两个平面。

**接缝**：工厂以 id `"v4l2m2m"` 注册进 `core::PluginRegistry` 的
video-encoder / video-decoder 槽位，引擎通过 `plugins::I*` 访问，
不 include 任何具体模块头文件（L4）。

**默认 OFF**：与 NVENC / VAAPI 等其它硬件后端一致，由目标主机显式开启。

## 风险
1. 手上没有目标 SoC 就无法验证真实路径；应对：synthetic 设备先钉接口，真机验证列在文档。
2. 不同 SoC 的 V4L2 控件差异大；应对：能力探测而非硬编码，不支持的格式显式报错。
