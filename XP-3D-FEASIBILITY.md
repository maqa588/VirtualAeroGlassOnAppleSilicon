# Virtual Aero Glass on Apple Silicon 的 Windows XP 3D 可行性

## 1. 结论与证据范围

**先做 B 的离屏三角形探针，原生兼容性再评估 A。** 保留 XP 的标准 VGA 和 XDDM 桌面，给测试 VM 添加一块独立的非 VGA VirtIO-GPU（保留一个 GL 输出，XP 桌面不用它），由小型 XP x86 WDM 驱动提交现有 Neptune 协议。三角形由 DXMT 经 Metal 渲染，回读后用 GDI 交给 XP 应用窗口。第一步用自有 Win32 测试程序驱动这条链路。通过验证后，再给同一程序接入应用目录内的 D3D9 API 子集，确认 Direct3D 调用可以沿这条路径到达 GPU。

- **已验证（实测）**：[XP x86 独立驱动与局部 D3D9 实验](Source/probes/xp-neptune/README.md) 已完成 **P1–P4** 里程碑：
  - v0.3：`xpnpt.sys`（`\\.\XpNeptune0`，IOCTL ABI v1）+ `xptri.exe` 打通共享命令环 → `libdxmt-native.dylib`（`FL=0xb000`）→ Metal 离屏绘制（256×256 BGRA8）→ `RESOURCE_MAP` 回读 → Win32 `StretchDIBits` 显示（双帧 `PASS`，`gpu_finish_ns=3.72 ms / 2.91 ms`）。
  - v0.4（P4）：抽取无 WDDM 依赖的 Triton D3D9 核心（`Source/probes/xp-neptune/triton9/`），封装 `xpnpt_d3d11.{h,c}`，构建应用目录内局部 `d3d9.dll`（`Direct3DCreate9`），标准 `<d3d9.h>` 程序 `d3d9test.exe` 三项实测全部 `PASS`（FF `XYZRHW|DIFFUSE`、FF 3D + WVP + VB + Metal 24 位 Z-buffer 遮挡、Triton 实时翻译 `vs_2_0`/`ps_2_0` + 常量着色 `193→173`）。宿主 `DXMT-PROF` 验证 `render_passes=3`, `shader_compiles=5`（复跑 `shader_disk_hits=5`）, `pso_compiles=3`。卸载负对照 `CreateDevice failed hr=0x8876086a`，`vagvbe` 保持 `RUNNING`。
  - 已从同一应用随附 ISO 读取 XP miniport 和 Vista x86 Neptune UMD 的 PE 头及导入表。
- **已核对（源码）**：默认 XP 显示链路没有 VirtIO 队列。Neptune 宿主按 capset/context 分发协议，Triton 的 D3D9 转译通过 WDDM 回调接入。已检查固定依赖版本及项目补丁。
- **推断**：现有 Neptune/DXMT 可持续服务扩展后的 XP `d3d9.dll` 客户端及后续 XPDM HAL。双设备拓扑减少了 2D 回归面。
- **待验证**：纹理/采样器/完整 D3D9.0c 状态覆盖、D3DMetal 后端对照测试、Xcode/Instruments Metal GPU Capture 归档、D3D8/8.1/DirectDraw/D3D7、OpenGL 1.1–2.1 以及原生 XPDM HAL。

已克隆并核对上游、固定图形依赖和三个对照项目。源码基线为上游 `440f93eb64917870d25d34512f905768517dc95f`，工作区为用户分支基线 `b634c072f7cf6224f9455e7d367076e41e7cef57`。XP miniport、INF、Windows profile、Windows 驱动构建脚本及依赖清单两边逐文件比较一致。工作区的 `VIMSession.m` 与上游存在差异，以下设备选择和 DXMT 环境配置在两边均有对应实现。已安装应用是独立的实测样本，其 QEMU 自报版本 `11.1.50`，发布产物与上述源码提交的构建对应关系待确认。 [上游源码](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/tree/440f93eb64917870d25d34512f905768517dc95f) · [依赖固定版本](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/blob/440f93eb64917870d25d34512f905768517dc95f/Source/vendor/upstream-sources.json)

## 2. XP 当前二维驱动与 PCI

1. `VIMWindowsGPUModel` 给 pre-WDDM 来宾选 `vga`。标准 VGA 用 `-vga std`，项目给它设置 `VGA.vgamem_mb=32`。Neptune 模式改用 `-vga none` 加 `virtio-vga-gl,hostmem=…,blob=true,neptune=true`，可另带 Venus。设置 Neptune 模式会换掉 XP INF 所需的标准 VGA PCI 设备。 [Profile 与 VRAM](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/blob/440f93eb64917870d25d34512f905768517dc95f/Source/VirtualIntelMac/VIMWindowsProfiles.h#L790) · [QEMU 启动参数](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/blob/440f93eb64917870d25d34512f905768517dc95f/Source/VirtualIntelMac/VIMSession.m#L2385)
2. `viogpu_xp.inf` 匹配 `PCI\VEN_1234&DEV_1111`，优先匹配含 `SUBSYS_11001AF4&REV_02` 的 ID，安装 `vagvbe.sys` 并将 `InstalledDisplayDrivers` 设为 XP 自带的 `framebuf`。`VagVbeFindAdapter` 通过 VideoPort 取得资源。线性帧缓冲用 BAR0，Bochs DISPI 优先用 BAR2 的 `0x500+2×index` 寄存器，保留 `0x1CE/0x1CF` I/O 端口后备。miniport 处理模式查询、设置、帧缓冲映射/解除映射、复位及自定义模式，桌面绘制由系统显示 DLL 通过帧缓冲完成。现有 miniport 没有 DirectDraw/Direct3D HAL，也没有协商 VirtIO 特性、virtqueue、3D 资源或提交代码。 [XP INF](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/blob/440f93eb64917870d25d34512f905768517dc95f/Source/drivers/xp-vbe/viogpu_xp.inf#L23) · [miniport 源码](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/blob/440f93eb64917870d25d34512f905768517dc95f/Source/drivers/xp-vbe/vagvbe.c#L250)
3. **宿主实测**：使用已安装 QEMU、其随附 SeaBIOS 路径、`-machine pc,accel=tcg -nodefaults -m 256 -vga std -display none -S`，QMP `query-pci` 在仅 VGA 时报告 `1234:1111`，在额外加入 `-device virtio-gpu-gl-pci,hostmem=64M,blob=true,neptune=true,max_outputs=0` 时同时报告 `1234:1111` 和 class `0x0380` 的 `1af4:1050`。后者 BAR1/2/4 报 4 KiB/16 KiB/64 MiB。测试未传项目的 32 MiB VGA 覆盖，VGA BAR0 报 16 MiB。CPU 始终暂停，无客体介质，BAR 地址均未分配。QEMU 属性和 PCI 拓扑已经确认，**此零输出配置仅适用于枚举实验**。实际提交时 QEMU 在 GL 上下文创建处崩溃。后续成功配置见探针文档。

## 3. 当前 3D 调用链与复用边界

现有 Windows 路径为 D3D runtime → Triton/Neptune WDDM UMD → WDDM 回调或 D3DKMT → `viogpu3d.sys` → VirtIO-GPU → QEMU → virglrenderer render server/worker → DXMT Native → Metal。当前桌面呈现另走 virtio scanout 及宿主 Metal/IOSurface 显示传输。 [宿主 scanout](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/blob/440f93eb64917870d25d34512f905768517dc95f/Source/vendor/qemu/ui/vim-display-metal.m)

| 组件、来源与许可 | 源码证据与复用判断 |
|---|---|
| **XP 2D**，项目 MIT | `Source/drivers/xp-vbe/{vagvbe.c,viogpu_xp.inf,videoprt_min.h,videoprt.def,videoprt_stub.c}`。直接复用默认显示轨道及模式管理。A 需要自有 XPDM display DLL，miniport 可作为模式管理起点。来宾自带的 `framebuf.dll`、`videoprt.sys` 由系统提供。 [源码目录](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/tree/440f93eb64917870d25d34512f905768517dc95f/Source/drivers/xp-vbe) |
| **WDDM KMD**，viogpu-wddm `d25bb08c4a9cfb034f4db9ea9e2982a8be02e86b`，主项目 BSD 两条款，按 VirtIO 子目录文件头保留各自授权 | `viogpu3d/driver.cpp` 用 `DxgkInitialize` 注册 WDDM 入口。`viogpu3d/viogpu_{adapter,command,allocation,vidpn}.cpp` 依赖 Dxgk、调度/分配、VidPN 语义。`common/viogpu.h` 的线上结构、`VirtIO/` 环算法及 `common/viogpu_queue.cpp` 的包封装和 `viogpu_idr.cpp` 的 ID 管理可审计后移植。部分事件/自旋锁是 NT 通用原语。队列代码仍绑定内核内存、scatter/gather、IRQL 和对象生命周期。尤其 `common/viogpu_pci.cpp` 使用 `DxgkCbReadDeviceSpace`、`DxgkCbMapMemory`、`ExAllocatePoolUninitialized(NonPagedPoolNx,…)`，须用 NT5 PnP/BAR/DMA 代码替代。项目的 WDDM 1.0/1.1 兼容补丁依然属于 NT6 路径。 [驱动入口](https://github.com/utmapp/viogpu-wddm/blob/d25bb08c4a9cfb034f4db9ea9e2982a8be02e86b/viogpu3d/driver.cpp#L145) · [公共代码](https://github.com/utmapp/viogpu-wddm/tree/d25bb08c4a9cfb034f4db9ea9e2982a8be02e86b/common) · [许可](https://github.com/utmapp/viogpu-wddm/blob/d25bb08c4a9cfb034f4db9ea9e2982a8be02e86b/LICENSE) |
| **Neptune UMD / Triton**，Mesa `68b837cda82b83e4778f60dc40b471b0545ea9c3` 加项目补丁，相关文件 MIT | `src/virtio/neptune/triton/meson.build` 生成 WDDM `neptune_umd.dll`。构建应用项目的 `mesa-triton-win7-ddi.patch` 后才得到 `tritonDDI9.c`、`tritonDDI9_state.c`、`tritonDDI9_ff.c`、`tritonDDI9_shader.c` 等。已在固定 Mesa checkout 应用补丁并检查文件。主 DDI 实现使用 `D3DDDIARG_OPENADAPTER`、`pfnAllocateCb`、`pfnRenderCb`/ `pfnSubmitCommandCb` 和 `pfnPresentCb`；渲染语义可复用，接口和对象寿命需重做。固定功能、状态映射、D3D9 token 到 SM4/DXBC 的翻译，以及 `tr9_test_compile_shader_dxbc` 是适合先做独立审计的切口。D3D8 在 XP runtime 的具体回调覆盖率待测。 [Mesa 构建目标](https://github.com/utmapp/mesa/blob/68b837cda82b83e4778f60dc40b471b0545ea9c3/src/virtio/neptune/triton/meson.build) · [项目 DDI9 补丁](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/blob/440f93eb64917870d25d34512f905768517dc95f/Source/vendor/patches/mesa-triton-win7-ddi.patch#L2892) |
| **QEMU / virglrenderer**，QEMU 按 GPL 与各文件许可，virglrenderer `dd0652b13e589c4c124ea79123a3adcd85173f4f` 相关 Neptune 代码 MIT | QEMU `hw/display/virtio-gpu-virgl.c` 的 `neptune` 属性开启 renderer 和 render server，按实际 capset 大小发布 Neptune。virglrenderer `src/virglrenderer.c` 按 context capset 选 proxy，项目补丁把 macOS 后端选择交给 `npt_library_names.h`，`src/neptune/npt_context.c` 分发调用并处理 event/fence。项目应用 `virglrenderer-metal-shared-shm.patch`，已在固定 checkout 通过补丁适用性检查。协议和宿主端优先原样复用。 [QEMU 设备源码](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/blob/440f93eb64917870d25d34512f905768517dc95f/Source/vendor/qemu/hw/display/virtio-gpu-virgl.c) · [分发与 capset](https://github.com/utmapp/virglrenderer/blob/dd0652b13e589c4c124ea79123a3adcd85173f4f/src/virglrenderer.c#L225) · [worker 与 arm64 适配](Source/vendor/patches/virglrenderer-metal-shared-shm.patch#L163) |
| **DXMT Native**，HongyuS/dxmt `2c2ebf19cd02d405d7bd72c88c76216425544155`，LGPL-2.1-or-later | `src/dxmt-native/meson.build` 链接 native dylib，导出 `D3D11CreateDevice` 等，`src/winemetal/unix/winemetal_unix.c` 调用 `MTLCreateSystemDefaultDevice`。宿主构建脚本把 DXMT、virglrenderer 和依赖阶段化，启动选择 DXMT 时设置 `NPT_BACKEND=dxmt`。它适合承载由来宾编码的 D3D11 操作。可选的 Apple D3DMetal 由本机另行导入，对首轮验证无依赖。分发时保留第三方声明和相应源码/重新链接义务。 [Native 构建源码](https://github.com/HongyuS/dxmt/blob/2c2ebf19cd02d405d7bd72c88c76216425544155/src/dxmt-native/meson.build) · [许可证与发布边界](THIRD_PARTY_NOTICES.md) · [宿主构建](Source/scripts/build-host-runtime.py#L530) |

### 命令、资源和同步

**源码已核对**：VirtIO-GPU 控制队列负责 capset、上下文、资源和提交。现有 KMD 协商 `VIRTIO_GPU_F_VIRGL`、`RESOURCE_BLOB`、`CONTEXT_INIT`，在 `common/viogpu_queue.cpp` 封装 `GET_CAPSET_INFO/GET_CAPSET`、`CTX_CREATE`、blob 和 `SUBMIT_3D`。需先枚举 capset，再以发现的 Neptune capset（当前协议编号 7）创建 context，并核对 `wire_format_version`。线上报文应用固定宽度编码，来宾指针不得进入 wire。QEMU 侧负责设备与命令传输，Neptune 侧的 D3D11/DXGI 报文、host 对象 ID、共享内存、回复流及 fence 规则同样需要实现。 [VirtIO 规范第 5.7 节](https://docs.oasis-open.org/virtio/virtio/v1.2/virtio-v1.2.html) · [KMD 队列](https://github.com/utmapp/viogpu-wddm/blob/d25bb08c4a9cfb034f4db9ea9e2982a8be02e86b/common/viogpu_queue.cpp) · [Neptune capset](https://github.com/utmapp/virglrenderer/blob/dd0652b13e589c4c124ea79123a3adcd85173f4f/src/neptune_hw.h)

**源码已核对**：基线 `proxy_context_transfer_3d` 直接返回错误。Neptune 有另一个资源路径，`npt_resource_map` 将已映射资源拷到受限的 shmem 区域，Windows 客户端的 `npt_vgw32_shmem_create` 则使用 KMD 管理的 host-visible blob 和 BAR 映射。PoC 首选 D3D11 staging 纹理和已有 Neptune map/readback 协议，须先确认项目补丁后的格式、row pitch、字节数及 fence。virtqueue used、命令解释完成和 GPU 结果可读是不同的时点。优先沿用配对的 Neptune event/fence 或由成功完成的阻塞 staging Map 和回复证明读取完成。 [proxy transfer](https://github.com/utmapp/virglrenderer/blob/dd0652b13e589c4c124ea79123a3adcd85173f4f/src/proxy/proxy_context.c#L535) · [资源映射](https://github.com/utmapp/virglrenderer/blob/dd0652b13e589c4c124ea79123a3adcd85173f4f/src/neptune/npt_resource.c#L552) · [Windows transport](https://github.com/utmapp/mesa/blob/68b837cda82b83e4778f60dc40b471b0545ea9c3/src/virtio/neptune/npt_renderer_virtgpu_win32.c#L758)

### XP x86 API 缺口

**PE 实测**：从随附 `VirtualAeroGlassTools.iso` 读取 `drivers/xp-x86/vagvbe.sys` 及 `drivers/vista-x86/neptune_umd.dll`，用项目 `win7_pe_validation.py` 解析。前者为 x86、OS/subsystem 5.01，只导入 `VIDEOPRT.SYS`。后者为 x86、OS/subsystem 6.00，静态导入 `KERNEL32.dll`、`USER32.dll`、`GDI32.dll`，无 delay imports。已发现 XP 不具备的 `Acquire/ReleaseSRWLock{Shared,Exclusive}`、`InitOnceExecuteOnce`、`GetTickCount64`和 `InitializeCriticalSectionEx`。同时检测到 `Fls{Alloc,Free,GetValue,SetValue}`，列入干净 SP3 导出核验。导出为 `OpenAdapter`、`OpenAdapter10`、`OpenAdapter10_2`、`OpenAdapter12`。 [Microsoft 同步 API](https://learn.microsoft.com/en-us/windows/win32/sync/synchronization-functions) · [GetTickCount64 最低版本](https://learn.microsoft.com/en-us/windows/win32/api/sysinfoapi/nf-sysinfoapi-gettickcount64)

**源码已核对**：`npt_renderer_virtgpu_win32.c` 动态从 `gdi32.dll` 加载 `D3DKMTOpenAdapterFromHdc`、`CreateDevice`、`CreateContext`、`CreateAllocation`、`Render`、`Escape` 等 D3DKMT 入口，普通 PE 静态导入表不会显示它们。即使改 PE 版本、替换线程原语，XP 仍缺 WDDM runtime 和内核契约。新 XP 客户端应同时检查静态、延迟和动态导入，最终用干净 SP3 x86 的实际导出表和加载结果核验。 [动态加载与必需入口](https://github.com/utmapp/mesa/blob/68b837cda82b83e4778f60dc40b471b0545ea9c3/src/virtio/neptune/npt_renderer_virtgpu_win32.c#L1023) · [PE 检查器](Source/scripts/win7_pe_validation.py)

### Vista 与 Win7 x86 如何共用 Neptune

**本机安装介质实测**。对 `drivers/vista-x86` 与 `drivers/viogpu3d-x86` 的同名文件做逐字节比较。两份 `neptune_umd.dll` 完全一致，SHA-256 为 `6d329e82e22a60eaf14904ae70d2286139aae1efb3f466ee6d3d8ba3535767c5`。两份 `viogpu3d.sys` 内容不同，PE 子系统版本分别为 6.0 和 6.1。运行时中的 `virgl_render_server`、`libdxmt-native.dylib`、`libd3dmetal-native.dylib` 都是 arm64。最后一个文件是开源桥接库，Apple framework 的可用性需另验。

| 接入点 | Vista x86 | Win7 x86 |
|---|---|---|
| 内核初始化 | `VIOGPU_VISTA` 按 build 选择 Vista RTM 或 SP1 版 DXGK DDI，走 WDDM 1.0。 | `VIOGPU_WIN7` 选择 Win7 DDI，走 WDDM 1.1。 |
| GDI | 无 `DxgkDdiRenderKm`，相关 GDI presentation caps 清零。 | 注册 `DxgkDdiRenderKm`。该实现将矩形操作分包，在映射表面上用 CPU 执行部分像素运算并汇集脏区上传。看到 DWM 合成或 RenderKm 不能证明每个 GDI 操作都由 GPU 执行。 |
| 旧版 WDDM 同步 | 缺 `D3DKMTSignalSynchronizationObject2` 时，补丁改由 `D3DKMTWaitForIdle` 同步排空队列。 | 入口可用时走同步对象通知。客户端按实际函数可用性分支。 |
| 显示 INF | 注册 `neptune_umd.dll`。此包未注册 Gallium WGL。 | 注册相同的 UMD，另装 `libgallium_wgl.dll`、`vulkan_virtio.dll` 及 Vulkan ICD 清单。 |

依据为 [KMD 版本与回调注册](Source/vendor/patches/viogpu-wddm-win7-wddm11.patch#L951)、[GDI 执行和脏区](Source/vendor/patches/viogpu-wddm-win7-wddm11.patch#L4635)、[同步分支](Source/vendor/patches/mesa-triton-win7-ddi.patch#L609)、[Vista INF](Source/vendor/win7-drivers/viogpu3d_vista_x86.inf#L75) 和 [Win7 INF](Source/vendor/win7-drivers/viogpu3d_x86.inf#L81)。

**D3D8/9 调用路径，按应用补丁后的代码核对。** `OpenAdapter` 注册 GetCaps/CreateDevice 回调，结合 runtime 的 Interface 和 Version 返回 Vista 或 Win7 版 DDI。`triton9_CreateDevice` 调用 `npt_d3d11_create_device_internal`，请求内部 D3D11 硬件设备，依次提供 FL 11_0、10_1。该入口经 `npt_call_D3D11CreateDevice` 编码。Triton 把固定功能、shader、资源和绘制状态转成这个设备上的操作。渲染命令走 Neptune，WDDM 的分配、可见表面和 Present 回调继续参与输出。XP 可以借用转译逻辑和内部协议，在应用侧实现普通 D3D9.0c 语义，独立处理设备丢失和 Present。 [设备创建](Source/vendor/patches/mesa-triton-win7-ddi.patch#L7015) · [OpenAdapter](Source/vendor/patches/mesa-triton-win7-ddi.patch#L7217) · [Neptune 内部入口](https://github.com/utmapp/mesa/blob/68b837cda82b83e4778f60dc40b471b0545ea9c3/src/virtio/neptune/npt_entry_d3d11.c#L55)

**宿主每次会话选择一个后端。** `VIMSession` 配置渲染服务器和 `NPT_BACKEND`。项目给固定版 virglrenderer 打补丁，移除了原先依赖 Rosetta 和 worker 架构切片的选择方式。默认 `dxmt` 加载内置 DXMT。选择 `d3dmetal` 时，项目校验用户提供的原生 ARM64 D3DMetal 4.0 beta 4 或更高版本、版本信息和配套库，传入 `D3DMETAL_FRAMEWORK_PATH`，通过原生桥接库访问 framework。后端在 capset 上有差异，例如果使用 DXMT，项目会报告默认缓冲映射、shader cache 和外部 D3D11 buffer 等特性。XP 首测采用两者共有的普通纹理、固定 DXBC 和 staging 回读，按协商结果开放优化。 [会话配置](Source/VirtualIntelMac/VIMSession.m#L3055) · [framework 校验](Source/VirtualIntelMac/VIMD3DMetalManager.m#L806) · [动态选择](Source/vendor/patches/virglrenderer-metal-shared-shm.patch#L3939) · [能力差异](Source/vendor/patches/virglrenderer-metal-shared-shm.patch#L5474)

**OpenGL 有单独的路径。** Win7 安装的 WGL 目标按可用性尝试 D3D12、Zink 和 softpipe。Win7 硬件路径应重点验证 Zink → Vulkan VirtIO ICD → Venus → 宿主 KosmicKrisp → Metal。Windows Venus 传输同样调用 D3DKMT。XP 可先复用底层队列管理，再独立验证 Venus capset、blob、同步和 XP 兼容的 WGL 前端。若其依赖过重，可对照评估将 GL 固定功能和 GLSL 转到共用的 Neptune 渲染层，需另估 GLSL 编译与状态兼容成本。无 ICD 时的系统软件 GL 1.1 和 softpipe 仅用作对照。 [WGL 驱动选择](https://github.com/utmapp/mesa/blob/68b837cda82b83e4778f60dc40b471b0545ea9c3/src/gallium/targets/wgl/wgl.c#L118) · [Venus Windows 传输](https://github.com/utmapp/mesa/blob/68b837cda82b83e4778f60dc40b471b0545ea9c3/src/virtio/vulkan/vn_renderer_virtgpu_win32.c#L91) · [Microsoft 旧版图形 API 与 ICD](https://learn.microsoft.com/en-us/windows/win32/direct3darticles/graphics-apis-in-windows-vista)

### XP SP3 x86 支持目标与验收

以下是目标优先级。每项分别记录接口可用、图像正确、GPU 执行和回归结果。当前没有 Vista、Win7 或 XP 的本轮来宾运行结果。

| API | 优先级 | 可复用部分和需要补齐的行为 | 首组验收用例 |
|---|---|---|---|
| GDI | 必须 | 保留 VBE + framebuf 桌面作为每阶段回归基线。 | 字体及菜单、BitBlt、窗口遮挡重绘、模式切换、3D 进程异常退出后桌面可操作。 |
| DirectDraw | 高 | 参考 Triton 的 Blt/ColorFill、格式及表面管理。两个 palette 回调目前都指向成功占位函数，XP 需落实调色板更新。 | 8 位换色且索引缓冲不变、RGB565 色键、Lock 的 pitch、拉伸、裁剪、Flip、Alt+Tab 后 Restore。 |
| Direct3D 7 | 高 | 共用 DirectDraw surface 和固定功能转译。Triton 拒绝 Interface 小于 8 的 DDI。旧系统 runtime 可能重映射应用接口，仍需单独验证 D3D7 入口。 | 从 DirectDraw7 查询 IDirect3D7，创建 HAL 设备，分别画已变换顶点与带光照模型，检查多纹理、雾和 Z 遮挡。 |
| Direct3D 8/8.1 | 高 | 复用 GETD3D8CAPS、固定功能及 shader 转译。XP 显式处理 D3D8 的顶点声明、shader 句柄和资源生命周期。 | 迁移已有 x86 测试场景，覆盖 DrawPrimitiveUP、索引绘制、VS 1.1 和 PS 1.x，分别核对 8.0/8.1 用例。 |
| Direct3D 9.0c | 最高 | 优先提取 Triton 的渲染状态和 shader 转译，面向普通 IDirect3DDevice9。 | 首个 GPU 三角形后验证纹理、VB/IB、半像素对齐、深度模板、混合、SM2/3、窗口/全屏及 Lost/Reset。 |
| OpenGL 1.1–2.1 | 高 | 独立评估 WGL/ICD，应用局部探针先确定传输和渲染能力。 | 验证像素格式、双缓冲、上下文切换与资源共享、立即模式、显示列表、VBO、GLSL 1.20。记录 GL_VENDOR/RENDERER/VERSION、实际扩展及 GPU trace，排除纯软件路径。 |

直接相关的实现与用例见 [DirectDraw 与 D3D8 caps](Source/vendor/patches/mesa-triton-win7-ddi.patch#L3780)、[调色板回调](Source/vendor/patches/mesa-triton-win7-ddi.patch#L7148)、[DX8 探针](Source/probes/win7-d3d/dxtest/suite_dx8.cpp#L120) 和 [DX9 对齐测试](Source/probes/win7-d3d/dxtest/suite_dx9_align.cpp#L151)。

**对照实验计划。** Vista SP2 x86、Win7 SP1 x86 各跑一次 DXMT，在本机具备合规 framework 时再分别跑 D3DMetal。保持同一 VM 快照、同一 x86 测试程序、同一目标格式和输入。记录请求后端、实际加载库、capset、DDI 版本、输出像素、worker GPU 命令与完成事件。选择后端失败或发生回退时按实际后端归档。DirectDraw/D3D7 另跟踪应用实际触发的 UMD 入口，区分 runtime 重映射与软件执行。Win7 OpenGL 另做 Venus 开关对照，记录 WGL 最终选中的驱动。 [现有回归运行器](Source/probes/win7-d3d/tools/dx-regression-runner.py#L1635)

## 4. XPDM 3D 需要实现的接口

XPDM 需要注册自有 display DLL，由 Win32k/图形引擎加载。用 `DrvEnableDriver` 注册 DDI，建立 `DrvEnablePDEV`、`DrvCompletePDEV`、`DrvEnableSurface` 及对应禁用/模式切换路径。初版保留 GDI 的软件绘制能力，通过现有 VBE miniport 查询模式和映射帧缓冲。用 `DrvGetDirectDrawInfo` 报告能力及显存区域，以 `DrvEnableDirectDraw`、`DrvDisableDirectDraw` 管理 DirectDraw HAL 生命周期和回调注册。 [Display/Graphics DDI](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/_display/) · [DrvGetDirectDrawInfo](https://learn.microsoft.com/en-us/windows/win32/api/winddi/nf-winddi-drvgetdirectdrawinfo)

- **DirectDraw HAL**：按实现公布 caps 和格式，处理 `CanCreateSurface/CreateSurface/DestroySurface`、`Lock/Unlock`、`Blt`、`Flip`，按支持程度提供状态查询。实现主表面、后台缓冲、offscreen、纹理、深度/模板表面的映射、裁剪、pitch 与同步，处理模式切换、表面丢失和恢复。
- **Direct3D HAL**：提供 context 创建/销毁和版本相关能力查询，通过 `DdGetDriverInfo` 及相应 GetDriverInfo2 查询（含实际格式/能力）提供回调和能力，处理 `D3dCreateSurfaceEx` 的 DDraw surface → D3D handle 关联和 `D3dDestroyDDLocal` 清理。用 `D3dDrawPrimitives2` 解释与实际宣告相符的 DP2 token、顶点数据、shader/state、draw 和 render target。具体 GUID、表大小及 XP runtime 调用顺序，以合法 WDK 7.1.0 头文件及干净 XP 实测为准。SM2/3 需覆盖 token、状态及精度规则，并逐项验证后公布。 [DdGetDriverInfo](https://learn.microsoft.com/en-us/windows/win32/api/ddrawint/nc-ddrawint-pdd_getdriverinfo) · [D3dCreateSurfaceEx](https://learn.microsoft.com/en-us/windows/win32/api/ddrawint/nc-ddrawint-pdd_createsurfaceex) · [DP2 调用数据](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dhal/ns-d3dhal-_d3dhal_drawprimitives2data)
- **提交/呈现差异**：WDDM 的 UMD/KMD 穿过 D3DKMT 与 dxgkrnl，由 VidMm/VidSch 参与分配、驻留、提交和重置，VidPN/Present 管理输出。XPDM 需要在 DirectDraw/DP2 及 miniport/WDM 交界维护表面、句柄、排队、等待、失效与重建，先以受控回读 + blit 实现窗口呈现，再评估真实 flip/fullscreen。可共享协议规则，不能把 WDDM allocation ID、fence 或 present callback 直接当作 XPDM 对象。 [Microsoft 低层图形接口说明](https://learn.microsoft.com/en-us/windows/win32/devnotes/-dxgkernel-low-level-client-support)

Triton 的用户态 shader 翻译适合优先用于 B。A 若复用同类算法，须先提取可在对应执行环境运行的纯逻辑，明确内存分配和调用上下文。完整 UMD 涉及线程、COM 包装以及 WDDM 回调，放进 XPDM display DLL 会引入新的 ABI 和稳定性问题。

## 5. 候选路线比较

| 路线 | 兼容性 | 实现、维护及性能 | 当前判断 |
|---|---|---|---|
| **A · 原生 XPDM 3D** | 目标是未经修改的 XP DirectDraw、D3D7/8/9 应用和系统 dxdiag。能力取决于实际 HAL 覆盖。 | 工作量最高。要同时承担 XPDM display DLL、资源/同步和传输。Windows 内核图形路径的错误影响整个桌面。批处理和有效的 GPU 资源驻留有潜在收益。 | 等 B 证明传输、readback 和 GPU 后，再用独立实验驱动验证最小 DirectDraw/DP2 ABI。 |
| **B · 应用内 API 转译** | 应用显式链接测试客户端，或从应用目录加载局部 `d3d9.dll`。涉及多版本 COM、应用装载策略、DirectDraw/Direct3D 语义、窗口状态，覆盖度随实现扩充。局部 DLL 的效果只在装载它的应用内生效。 | 可先用一条管线、一个 context、有限缓冲完成验证，保留现有桌面。用户态易调试，长期有 API 兼容维护成本。同步回读、GDI 拷贝及 x86 翻译是预计瓶颈，吞吐需实测。 | 最低首轮风险。一条小型 WDM 数据通路可成为 A/B 共用基础。 |
| **C · VMware SVGA3D** | 合法用户自备的 XP VMware 驱动可以提供现成的 HAL，随驱动版本、设备 caps 与 FIFO 实现变化。自研兼容驱动仍会产生来宾工程量。 | 要移植 SVGA3D FIFO/GMR、vmport、D3D9/Vulkan/WSI 及构建分发，或写新的 SVGA3D → DXMT 适配。需要验证两套 GPU 协议、CPU backdoor 行为和 shader 语义。 | 作为兼容性对照，独立于首轮关键路径。 |

### C 路线已核对的实现

- **qemus/qemu-vmvga**，`d5bb723f0f152440daf4e9dbc8c7568f6d40be4c`。`hw/display/vmware_vga_3d.c`、`vmware_vga_vgpu9.c`、`vmware_vga_gmr.c` 实现 SVGA3D 命令、内存和 legacy 渲染。 `vmware_vga_dxvk.c` 动态加载 `libdxvk_d3d9.so.0`、`libdxvk_d3d11.so.0`、`libvulkan.so.1`，WSI 代码另有 Linux SDL/ELF 路径。其 XP 路径由 VMware 来宾驱动提交 SVGA3D，legacy bridge 接 DXVK Native D3D9/Vulkan。项目记录了特定 XP 驱动和 KVM vmport 要求，这些是其项目侧证据。Apple Silicon 缺少即插即用的这套宿主 ABI；即使复用 Vulkan-on-Metal，也要验证 WSI、版本和功能。仓库许可文件 GPL-2.0-or-later，所用头文件须逐个保留原许可。代码复用应先检查 QEMU 组件内的兼容性及分发条件。 [渲染 bridge](https://github.com/qemus/qemu-vmvga/blob/d5bb723f0f152440daf4e9dbc8c7568f6d40be4c/hw/display/vmware_vga_dxvk.c) · [项目许可](https://github.com/qemus/qemu-vmvga/blob/d5bb723f0f152440daf4e9dbc8c7568f6d40be4c/license.md)
- **Y2KBox**，`8c77360659b1ac206c2f6c36a262e3b790a523d1`。分叉源码含 `hw/display/vmware_vga_{3d,vgpu9,dxvk}.c` 和 `hw/i386/vmport.c`。其 XP 实践也建立在来宾 VMware SVGA 与宿主 DXVK 路线上。项目记录 Linux KVM、Windows TCG 支持条件及 macOS 未支持。移植前须验证 TCG 与 Hybrid 对所需 vmport I/O 的不同处理。按 GPL 根许可及具体文件声明审计。 [设备源码](https://github.com/AhayriSG/Y2KBox/tree/8c77360659b1ac206c2f6c36a262e3b790a523d1/hw/display) · [vmport](https://github.com/AhayriSG/Y2KBox/blob/8c77360659b1ac206c2f6c36a262e3b790a523d1/hw/i386/vmport.c) · [运行条件](https://github.com/AhayriSG/Y2KBox/blob/8c77360659b1ac206c2f6c36a262e3b790a523d1/README.md)
- **SoftGPU**，`be7a6421068a1d1f475b8939a24237921490c2b8`。仓库是 Windows 9x 安装器和组件编排，MIT 根许可只覆盖相应文件。其 vmdisp9x/mesa9x 栈在 9x 下以 Mesa/包装器访问 VMware/VBox 3D，有软件模式和不同宿主依赖。可借鉴功能分层及实机测试，9x VxD/mini-VDD 无法作为 NT5 XPDM 驱动直接加载。若调查组件级复用，各组件独立固定版本和查许可。 [安装和机制](https://github.com/JHRobotics/softgpu/blob/be7a6421068a1d1f475b8939a24237921490c2b8/softgpu.md) · [许可](https://github.com/JHRobotics/softgpu/blob/be7a6421068a1d1f475b8939a24237921490c2b8/LICENSE) · [vmdisp9x](https://github.com/JHRobotics/vmdisp9x)
- **Virtual Aero Glass 自带的 VMware 设备**：上游 `vmware_vga.c` 的 `SVGA_REG_CAPABILITIES` 未置 `SVGA_CAP_3D`。项目已有的 passthrough OpenGL bridge 用私有设备寄存器，不能作为 VMware XP 驱动可用的 SVGA3D 依据。若启动 C，应先在合法授权下确定用户自备驱动的可用性和本地测试条件。任何上游 PR 均只包含许可允许的源码、测试和文档。 [自带 VMware 设备](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/blob/440f93eb64917870d25d34512f905768517dc95f/Source/vendor/qemu/hw/display/vmware_vga.c#L1236)

## 6. 构建、安装与实验环境

| 项目 | 条件及复验 |
|---|---|
| 来宾 | 合法 Windows XP SP3 x86 安装介质，独立实验 VM。记录 build、内存、PCI 资源和 2D 基线，安装前关机快照并确认可恢复。可用 Server 2003 SP2 x86 对照 NT5 行为，用 Windows 7 SP1 x86 建立 WDDM 正对照。回归按项目支持矩阵检查 Vista 至 Windows 11。 |
| NT5 构建 | 新 WDM 实验驱动采用 WDK 7.1.0 XP x86 构建环境，连同 INF 和链接映射查入包文件。已在 XP 内用 7600.16385.1 编译并加载探针。XP 用户态用可输出 NT5.01 x86 的工具链、`WINVER/_WIN32_WINNT=0x0501` 和 XP 可用的运行库/导入；核对实际 PE 与干净系统加载。可选 DirectX SDK June 2010 提供 D3D9 和离线 shader 工具，早期探针可用自有预编译 shader，记录来源与构建方法。 [Microsoft WDK 版本](https://learn.microsoft.com/en-us/windows-hardware/drivers/other-wdk-downloads) |
| 现有 Windows 构建 | `build-win7-drivers.ps1` 的 XP 段使用 MSVC x86、精简 VideoPort 声明和由 def/stub 生成的 import lib，链接 `/SUBSYSTEM:NATIVE,5.01 /OSVERSION:5.01 /NODEFAULTLIB`，仅用来宾自己的 VideoPort 实现。WDDM 的现代 WDK/MSBuild 工程及 NT6 变体有独立配置。Mesa UMD 路径用现代 MSVC、Meson/Ninja、静态 CRT、`min-windows-version=7` 和 DDI 构建，部分轨道另有 Vista 最低版本校验。XP WDM 子项目单独构建。 [Windows 构建脚本](Source/scripts/build-win7-drivers.ps1#L1553) |
| 工具介质与安装 | 驱动脚本输出 `xp-x86/vagvbe.sys`、`viogpu_xp.inf`，尝试 `Inf2Cat /os:XP_X86` 和 SHA-1 CAT 签名。工具不支持时移除 INF 的 CatalogFile 行。ISO 脚本由 `--drivers-xp-x86` 或默认目录收录，`InstallTools.bat` 和 `Setup/setup.cpp` 按 NT 版本/架构挑选 INF。先手工安装独立实验 INF，确定 XP 的实际签名提示、绑定、设备禁用、卸载、重启及快照恢复，再考虑独立可选包。微软、VMware 和 Apple 专有文件均由合法系统或用户本地提供。 [打包](Source/scripts/build-win7-guest-tools-iso.py#L519) · [安装选择](Source/tools/WinGuestTools/Setup/setup.cpp#L459) · [批处理入口](Source/tools/WinGuestTools/InstallTools.bat#L220) |
| 宿主 | Apple Silicon、可用 Xcode 与 GPU Capture。优先用已安装运行时建立可重复对照，再用固定依赖与项目宿主脚本构建。DXMT native 使用 Meson 和 LLVM 15；virglrenderer 启用 Neptune 和 process worker，QEMU 使用项目配套运行时。抓取实际 render worker 的 Metal 队列。 [构建配置](Source/scripts/build-host-runtime.py#L530) · [Apple Capture API](https://developer.apple.com/documentation/xcode/capturing-a-metal-workload-programmatically?changes=_2%2C_2) |

## 7. 最小 PoC 实施与验收

1. **P0 · 补齐两组基线。** XP 快照中启动并确认 `vagvbe` 绑定、桌面模式切换及重启。另用 Win7 x86 已有 Neptune 路径跑小型已知 D3D 绘制，用它核对 shader、readback 的结果和 worker capture 位置。PoC 用 TCG 首测，记录 QEMU 命令、宿主/来宾版本和 PCI 配置。将 QMP 证实的双设备模式做成仅针对实验 VM 的启动选项，复用 DXMT render server 环境，使用显式 VGA 设备和独立 GPU，按探针文档指定顺序。
2. **P1 · 只做设备和协议握手。** 用 WDM 功能驱动绑定副设备。检查标准 VGA 仍是主设备，并读取 XP 实际分配的 64 位 BAR 地址和范围。只实现 modern PCI capabilities、最小控制 virtqueue、特性协商、`DRIVER_OK`、capset 枚举与 Neptune context 创建/销毁。初版允许有限时轮询 used ring，内核拥有描述符、DMA 缓冲和资源生命周期。用 ACL 受限的测试设备接口和有长度上限的版本化 IOCTL，初版只开放握手和固定绘制请求。验收为来宾发起的请求、正确 response type、capset/wire version 及宿主日志能配对，反复退出/重启可重新握手。
3. **P2 · 从来宾触发 GPU 绘制。（✅ 2026-12-27 已通过实测）** `xpnpt.sys` v0.3 + `xptri.exe` 已在 XP SP3 x86 上通过共享命令环创建 DXMT D3D11 设备（`FL=0xb000`），完成两帧不同场景（深绿底倒置 CMY 三角形与深蓝底正置 RGB 三角形）的 256×256 BGRA8 离屏渲染、staging `CopyResource`、`NPT_TRANSPORT_RESOURCE_MAP` 回读（`pitch=1024`, `mapped=262144`）与 Win32 `StretchDIBits` 显示。全部采样点断言 `PASS`。
4. **P3 · GPU 证据与负对照。（✅ 已通过 `DXMT-PROF` 与负对照）** 宿主日志记录了两次独立会话（`ctx=1`/`ctx=2`）的 `render_passes=2`、`blit_passes=2`、`shader_compiles=2`（重复运行命中 `shader_disk_hits=2`）、`pso_compiles=1`/`pso_hits=1` 及 `gpu_finish_ns=3.72 ms / 2.91 ms`，且均干净 `res_unref` / `ctx_destroy`。`lab remove` 后 `xpnpt` 为 `STOPPED`，负对照 `xptri` 报 `err=2` 打开失败，`vagvbe` 保持 `RUNNING`。若需进一步图形化证据，可补抓 Xcode/Instruments Metal trace。
5. **P4 · D3D9 API PoC 和后续出口。（✅ 最小子集已于 2026-12-27 通过实测）** 已抽取无 WDDM 依赖的 Triton 核心（`tritonDxbc.{h,c}`、`tritonDDI9_sm4.h`、`tritonDDI9_shader.c`、`tritonDDI9_ff.c`），配合局部 `C:\xpnpt\d3d9.dll` 与 `xpnpt.sys` 在 XP SP3 x86 上跑通 `Direct3DCreate9` → `IDirect3DDevice9` → `Clear`/`DrawPrimitive`/`DrawPrimitiveUP`/`Present`。`d3d9test.exe` 验证模块路径为 `C:\xpnpt\d3d9.dll`，FF `XYZRHW`、FF 3D + WVP + VB + Z-buffer 遮挡、SM2.0 VS/PS + 常量着色三项均 `PASS`，卸载后 `CreateDevice` 返回 `0x8876086a`。后续按纹理/采样器/D3D9.0c 状态 → D3D8/8.1 → DirectDraw/D3D7 逐步扩充，同时独立验证 OpenGL 1.1–2.1 与 D3DMetal 后端。A 路线系统 HAL 达标后才运行 dxdiag 和 3DMark03/05/06。

## 8. 技术风险与改动边界

- **PCI 与 DMA**：暂停实验只有 BAR 尺寸。实际开机可能遇到 PCI hole、BAR4 放在 4 GiB 以上、映射失败或 cache 属性问题。先用小 aperture，保留完整 `PHYSICAL_ADDRESS`，用 XP PnP 分配资源和正确 DMA API；按描述符和 backing 的有效范围检查乘加、对齐和拆分。DIB 只复制有限长度，访问控制由内核决定。2 GiB 生产默认值不适合作为 XP PoC 的起始值。
- **同步与寿命**：所有等待设置上限，超时、PnP stop/remove、进程关闭与 VM 复位时按拥有者清理。设备尚可能 DMA 或 worker 尚在读写时不得回收对应页。先做串行单 context，再测试重复绘制、超时与重新打开。生产前再验证中断路径和并发。
- **共享资源兼容性**：QEMU 的 GPU capset、Mesa 的 guest encoder、virglrenderer 的 decoder 要版本一致。要记录每次协商的特性组合、共享缓冲区边界和真正的 GPU 完成点。窗口回读开销需测量，是否能安全走共享纹理/减少拷贝应由 P2 数据决定。
- **QEMU 与 Hybrid**：双设备已通过现有 QEMU 枚举，B/A 的首轮计划只需要实验性启动组合和来宾端实现。对 renderer 真正初始化、显示 frontend 共用和 BAR 映射仍有验证条件。若 TCG 成功而 Hybrid 失败，先对照 PCI 配置、MMIO doorbell、内存可见性、IRQ 和错误日志，再定位最小改动；目前无证据要求修改 Hybrid。C 则会修改/替换 QEMU 的 VMware 设备路径，vmport 暴露和 CPU I/O 转发需另行验证。
- **XPDM 稳定性与分发**：系统 HAL 和实验驱动需分开安装，保留安全模式或快照回滚。记录安装前后设备和文件归属，包中只放有权分发的源码、自建产物及许可文件。禁止修改 NT 内核。发布前以相同的固定输入比对 Vista/7/8/10/11 原有 WDDM 启动和渲染，XP 实验配置默认关闭。

## 9. 上游 PR 拆分

| 顺序 | 提交范围及合入条件 |
|---|---|
| 1 | 本报告及复现实验参数。注明已验证的 PCI/PE 数据、上游依赖版本与未测项目。 |
| 2 | 独立实验启动开关和 NT5 x86 WDM 握手 probe。以默认启动参数回归、XP 2D 保持、capset 查询、干净卸载为合入条件。 |
| 3 | 最小 Neptune 提交、staging 回读、XP Win32 三角形及对应 Metal trace。宿主若需补丁，单独提交最小改动并附首次失败及修复证据。 |
| 4 | 局部 D3D9 API 子集与小范围兼容用例。协议和 shader 算法如需复用，分别提交便于审查的提取与行为对照。 |
| 5 | 原生 XPDM 可选实验包，按 GDI/DirectDraw、DP2/资源、shader、呈现及恢复分 PR。成熟后独立接入 Guest Tools，附 dxdiag 和基准证据。显式覆盖 DirectDraw 调色板、D3D7、D3D8/8.1 和 D3D9.0c。 |
| 6 | OpenGL 1.1–2.1 单独提交传输验证、WGL 兼容与渲染测试，可在第 2 项后并行研究。SVGA3D 若推进，另开路线并完成许可证与宿主可移植性审查。 |

## 10. Triton 解耦与 XPDM 通信层设计

### 最小改动边界

**推荐复用 `npt_renderer.h` 作为 Neptune 的传输接口。** 现有 `npt_device_create` 已经通过工厂选择 virtgpu 或 vtest。Wine virtgpu 后端用 DRM 创建 context、分配和映射 HOST3D blob、提交命令和等待 fence，证明这些职责已经可以脱离 WDDM。XP 需要自己的同类后端及 PCI 功能驱动。第一阶段也可用精简客户端直接编码同一协议，以先验证最难的 BAR 映射、回复和回读。完整 Neptune 客户端的移植成本单独计入。 [传输接口](https://github.com/utmapp/mesa/blob/68b837cda82b83e4778f60dc40b471b0545ea9c3/src/virtio/neptune/npt_renderer.h) · [后端工厂](https://github.com/utmapp/mesa/blob/68b837cda82b83e4778f60dc40b471b0545ea9c3/src/virtio/neptune/npt_device.c#L317) · [Wine virtgpu 实现](https://github.com/utmapp/mesa/blob/68b837cda82b83e4778f60dc40b471b0545ea9c3/src/virtio/neptune/npt_renderer_virtgpu_wine.c#L317)

| 边界 | 保留和复用 | XP 侧要补齐 |
|---|---|---|
| VirtIO-GPU | 协议结构及命令号、`VirtIO/VirtIOPCIModern.c` 与 split ring 算法、现有队列的包封装规则。 | 独立 WDM 功能驱动绑定副设备。实现 PCI 能力读取、PnP 分配的 BAR 映射、DMA/队列、context 和资源所有权。现有 `viogpu_pci.cpp` 的 Dxgk 回调与内存接口须换成 NT5 路径。 |
| Neptune | `npt_renderer_info`、`ops`、`shmem_ops`，协议编码、`npt_ring` 的命令/回复规则、宿主 worker/DXMT。 | 为 XP 实现 open/caps/context、`shmem_ops.create/destroy`、`ops.submit_cmd/submit_cmd_sync/destroy`。审计选中的 D3D11 客户端代码及其线程、原子操作、TLS 和 CRT。重用前检查动态入口与 PE 导入。 |
| Triton | 首选 `tr9_shader_parse`、DXBC 生成及已有 shader 测试。再逐步复用固定功能、纹理格式和状态映射、blit 中与宿主一致的渲染语义。 | 把 `D3DDDIARG_*`、回调表和句柄转换留在 API 入口，给公共逻辑传递所需的状态与资源 ID。拆开 `TRITON_DEVICE9` 的渲染状态和 `rtCallbacks/hContext/pAllocList/pPatchList`，拆开资源描述和 KMD allocation/共享句柄。在同一个渲染前端里继续使用 Neptune 的 D3D11 对象。 |
| 应用与 XPDM | B 的用户态绘制和 A 的 XPDM 入口可共用同一个 WDM 传输协议、对象生命周期及 D3D11 语义用例。 | B 实现普通 D3D9 COM、窗口 DIB 呈现和 Lost/Reset。A 另写 DirectDraw/DP2、surface/context 管理及 XPDM 输出。共享 B 的用户态二进制、线程/TLS 或 COM 对象需要不同的执行环境，应按纯逻辑逐段评估源码复用。 |

Triton 的 `OpenAdapter`、`triton9_CreateDevice`、`tr9_CreateResource`、`tr9_submit_km_nop`、`tr9_Present` 是主要切口。现有资源路径要同时跟踪 D3D11 resource、WDDM allocation 和 DWM present companion，后两者在离屏实验中可由本地资源表和 staging surface 取代。现有 `tritonDDI9_state.c` 的回调与实际状态处理混在一起，`tritonDDI9_ff.c` 也读取 `D3DDDI_LIGHT`。抽取 shader 测试之后逐个拆小函数。原 WDDM 入口继续调用原代码，等 XP 探针通过后再评估共用改动。 [Triton 成员与设备回调](Source/vendor/patches/mesa-triton-win7-ddi.patch#L7248) · [资源与提交实现](Source/vendor/patches/mesa-triton-win7-ddi.patch#L4872) · [固定功能](Source/vendor/patches/mesa-triton-win7-ddi.patch#L8072) · [shader 转译](Source/vendor/patches/mesa-triton-win7-ddi.patch#L9275)

### 两个调用方，共用一个驱动

```mermaid
flowchart LR
  B["XP Win32 探针 / D3D9 DLL"] --> U["用户态 Neptune 客户端"]
  A["XPDM display DLL / HAL（后续）"] --> K["内核调用适配器（后续）"]
  U -->|"DeviceIoControl"| W["独立 XP WDM VirtIO-GPU 功能驱动"]
  K -->|"内部设备请求"| W
  W -->|"VirtIO 控制队列 + host-visible blob"| N["QEMU → virglrenderer Neptune"]
  N --> D["DXMT / Metal"]
  V["XP 现有 VBE 桌面"] --- B
```

- **设备归属**。让 WDM 驱动独占 `1af4:1050` 副设备，XP 的 `1234:1111` 与 `framebuf` 保持现有显示路径。WDM 从 PnP 获得 translated resources，用 `BUS_INTERFACE_STANDARD` 读取 PCI 配置并通过 DMA adapter 分配队列。实验从 modern PCI、一个 split control queue、有限时轮询、单 context 开始。驱动拥有 BAR、描述符、DMA 页和 host resource ID。 [PCI 配置访问](https://learn.microsoft.com/en-us/windows-hardware/drivers/pci/accessing-pci-device-configuration-space) · [PCI 总线接口](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/wdm/ns-wdm-_bus_interface_standard)
- **最小接口**。定义版本化 `QueryCaps`、`Create/DestroyContext`、`Create/ReleaseBlob`、`Submit/Wait`。首个探针可把 3D 操作收敛成一个固定测试请求。接入现有 renderer 时，再把命令和回复映射作为受控接口开放。控制结构用固定宽度、显式长度、序号、代际和不透明句柄。用户态 open 绑定所有权，blob 和 context 只允许本会话访问。应用只接触已分配的共享范围，整个 BAR 和 virtqueue 由驱动管理。同步小拷贝可以作为一次性探针方案。直接复用 `npt_ring` 时，`mmap_ptr` 要指向在资源生命周期内持续有效的共享字节，复制到普通用户缓冲区需要另写同步逻辑。
- **XPDM 接入**。后续 XPDM HAL 在内核图形上下文执行。候选入口为 display DLL 经 `EngDeviceIoControl` 请求自有 video miniport，miniport 再桥接到独立 WDM 驱动的内部设备请求。验证 NT5 上 miniport 所用的设备接口、IRQL、重入、锁序和取消行为后再定接口。先在安全的工作上下文提交并异步交接完成状态。整条链路须避免依赖调用进程地址空间或阻塞持有图形锁的回调。若验证显示 display/miniport 桥接成本高，可后续评估受控的用户态 broker，计入额外跨进程同步与失效成本。 [Microsoft 的 EngDeviceIoControl 与 video miniport 请求路径](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/video/ns-video-_video_request_packet)
- **可延后的 WDDM 行为**。D3DKMT adapter/open、VidMm lock、DWM companion、GPU VA、monitored fence gate、跨设备 flip 和 WDDM 共享资源导入均由 XP 离屏路径绕开。第一阶段让整个帧在一个 context 上执行，回读 staging 后用 GDI 呈现。要扩展 Present、共享表面或异步等待时逐项引入相应能力。当前 XP x86 目标也可避开 Neptune 的 D3D12、DXGI swapchain 和 WSI 专用分支。 [仅 Windows 用的资源导入与 gate 契约](https://github.com/utmapp/mesa/blob/68b837cda82b83e4778f60dc40b471b0545ea9c3/src/virtio/neptune/npt_renderer.h#L139)

### 先验证的协议细节

1. **区分两种队列。** VirtIO 控制队列协商 capset/wire version，发出 context、blob 和 `SUBMIT_3D`。Neptune 自己的共享环保存 head/tail/status 和命令，回复从同一 context 可访问的共享资源返回。取现有 Windows/Wine 的 HOST3D + USE_MAPPABLE 方案作为基线，核对 `MAP_BLOB` 返回的 offset、cache 属性及 context 可见性，按实际后端要求处理资源关联。测试 XP 通过 aperture 与 worker 双向读取同一块测试数据，再验证 `CREATE_RING` 和 `SET_REPLY_STREAM`。映射有效且资源已在 worker 中可见之后才承诺 `shmem_create_host_visible`，否则沿用现有 roundtrip。 [QEMU blob 分配与映射](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/blob/440f93eb64917870d25d34512f905768517dc95f/Source/vendor/qemu/hw/display/virtio-gpu-virgl.c#L945) · [Neptune 共享环、可见性与回复](https://github.com/utmapp/mesa/blob/68b837cda82b83e4778f60dc40b471b0545ea9c3/src/virtio/neptune/npt_ring.c)
2. **区分提交、解码和 GPU 完成。** `submit_cmd` 可以只完成排队，`submit_cmd_sync` 负责其 transport 层的 host 处理顺序。检查 Neptune ring 的消费序号和回复有效范围。宿主的 timeline 0 用于 CPU 顺序，并可立即退 fence。图像验收须等 staging copy 后阻塞 Map 成功，或使用对应的 GPU event/fence。固定 host-visible mapping、读写内存屏障和 x86 对齐的 64 位原子操作均要实测。 [renderer 同步接口](https://github.com/utmapp/mesa/blob/68b837cda82b83e4778f60dc40b471b0545ea9c3/src/virtio/neptune/npt_renderer.h#L123) · [宿主 timeline](https://github.com/utmapp/virglrenderer/blob/dd0652b13e589c4c124ea79123a3adcd85173f4f/src/neptune/npt_context.c#L1621)
3. **断开和复位。** 停止接收新请求，先等待或复位仍在访问资源的设备，再按依赖顺序销毁 Neptune ring、解除 blob 映射并释放资源、销毁 context 与队列。失败状态只在旧 context 中传播，新 context 使用新代际。重复关闭、进程崩溃和 PnP stop 后都要能重新建立连接。分别验证 XP 的用户态 blob 映射权限和后续内核调用方的映射生命周期。

### 重写规模估计

以下是规划区间，按工作包估算手写源码行数，已有 496 行 WDM 传输探针，尚未移植完整渲染客户端。固定 Mesa 加项目补丁后，Windows renderer 后端 1,474 行，Wine virtgpu 后端 390 行且依赖独立 unixlib/DRM。六个 `tritonDDI9*` 文件合计 12,873 行，其中主 DDI 文件 4,350 行，shader/state/固定功能三个文件合计 7,283 行。这些是审计范围。仅数既有回调会漏掉状态结构、输出和资源寿命。Windows UMD 的 SRW、FLS、InitOnce 等导入也需按实际编译目标剪裁或适配。

| 交付层级 | 必要手写或改动量 | 估计依据 |
|---|---:|---|
| XP 离屏三角形 | **约 1,100–2,100 行** | 可复用 split ring 时，WDM PnP/PCI/DMA/队列 450–850，VirtIO-GPU context/blob/提交与 IOCTL 300–550，固定 Neptune 测试序列、回读和 Win32 窗口 350–700。按一块副设备、一个 context、一个固定格式、有限时轮询、同步回读估算。 |
| 接回现有 D3D11 Neptune 客户端 | **再约 450–1,050 行** | XP `npt_renderer` 适配、工厂接线、XP 同步和 ABI 兼容层。有可用的 XP BAR 子范围映射及固定 D3D11-only 构建切片时成立。首次构建后根据实际导入与缺失符号更新区间。 |
| Triton 的应用局部 D3D9 绘制子集 | **再约 1,000–2,500 行** | 抽取少量 shader/state/资源操作，增加 COM 接入、对象寿命、staging Present 与错误传播。完整 D3D9.0c 兼容、D3D7/8 和 DirectDraw 另评。 |
| 原生 XPDM 接入 | **传输桥约 150–400 行，HAL 独立估算** | 桥接量假设已有可用的 XPDM display DLL/miniport 入口。当前项目只有 XP miniport，原生 display DLL、GDI 协作、DirectDraw/DP2、共享表面、模式切换和恢复都需要另外开发，暂无足够依据给总体行数。 |

区间排除生成的协议代码、构建/签名/安装脚本和回归用例。若 modern PCI 的共享窗口在 XP x86 上无法映射、无法满足 DMA/cache 约束，或现有 ring 库的 NT5 依赖超过预期，应先更新估算和边界。**最早能证伪设计的顺序是 XP capset 查询 → HOST3D blob 双向访问 → Neptune ring 命令及回复 → GPU staging 回读。** 完成这四步后才值得抽取 Triton 的 DDI 前端。目前已验证 capset 和通过 SUBMIT_3D 触发的共享页写回，尚未验证 ring 消费 XP 写入的命令。

## 11. 实测里程碑更新（v0.3–v0.5，2026-12-27）

以上四步已全部在 Windows XP SP3 x86 真机虚拟环境验证打通，并完成 **DXMT** 与 **Apple D3DMetal 4.0 beta 4** 双宿主后端实测：

| 里程碑 | 核心成果 | 实测结论 |
|---|---|---|
| v0.3 | 常驻 `xpnpt.sys`（`\\.\XpNeptune0`）+ `xptri.exe` 直连 Neptune v2 D3D11 | 离屏绘制、staging 回读、Win32 显示及卸载均通过 |
| v0.4 (P4) | 抽取无 WDDM `triton9/` + 可复用 `xpnpt_d3d11.{h,c}` + 局部 `d3d9.dll` | 标准 `<d3d9.h>` 3 项测试全过（FF 2D、FF 3D+ZBuf、SM2.0 VS/PS） |
| **v0.5** | **D3D9.0c 扩展 + `workaround_offset` 协商 + 双后端对比** | **DXMT (`caps=0x000000b6`) 与 Apple D3DMetal 4.0 beta 4 (`caps=0x00000041`) 均 `SUMMARY: 8/8 PASS`，像素输出完全一致** |

v0.5 已实测通过的 D3D9.0c 能力包括：固定功能 `XYZRHW`、3D WVP + VB + Metal 24 位深度遮挡、2D 纹理（含 mipmap、格式转换、BC1/2/3 与分条 `has_box=1` 上传）+ 采样器 + FF TSS、`D3DPT_TRIANGLEFAN` 展开、Alpha 混合 + Alpha 测试 + 裁剪矩形、Render-To-Texture (RTT，绑定前先清空 PS SRV 避开 D3D11 RT+SRV 冲突) + IB + `DrawIndexedPrimitive`、固定功能平行光光照、最小 `CreateStateBlock`、以及 Triton 翻译的 **SM2.0 / SM3.0（`vs_3_0`/`ps_3_0` + `texld` + 常量乘法）**。

卸载 `xpnpt.sys` 后两个后端的负对照测试均正常返回 `CreateDevice failed hr=0x8876086a`，原有 2D 驱动 `vagvbe` 保持 `RUNNING`。详见 [Source/probes/xp-neptune/README.md](Source/probes/xp-neptune/README.md)。

### 后续分阶段路线图

1. **D3D9.0c 深化**：Cube/Volume 纹理、MRT、雾效、用户裁剪面、多流顶点与真实 XP 游戏/基准实测。
2. **Direct3D 8/8.1**：在独立 `d3d8.dll` 中复用 `xpnpt_d3d11` 与 `triton9/`。
3. **DirectDraw + Direct3D 7**：表面管理、8 位调色板、ColorKey、Blt/Flip 与纹理加速。
4. **OpenGL 1.1–2.1**：评估并验证 WGL/ICD → Venus → KosmicKrisp/Metal 传输链路。
5. **原生 XPDM 集成**：保持 `vagvbe` 2D/GDI 基线，增加 display DLL / miniport 与 `xpnpt.sys` 的桥接。
