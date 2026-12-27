# XP x86 Neptune 传输实验

仅用于有快照的隔离测试副本。**0.3 版**将 `xpnpt.sys` 升级为带版本化 IOCTL 的 XP x86 WDM VirtIO-GPU/Neptune 传输驱动，并新增用户态程序 `xptri.exe`，通过共享命令环向宿主 `libdxmt-native.dylib`（Metal）提交真实的 Neptune v2 D3D11 绘制命令、完成两帧不同场景的离屏渲染、经 `NPT_TRANSPORT_RESOURCE_MAP` 回读像素并用 `StretchDIBits` 显示在 XP Win32 窗口中。不安装系统显示 DLL，不替换 XP 的系统组件，保留原有 `vagvbe` 二维显示。

## 架构与文件

- [xpnpt_ioctl.h](xpnpt_ioctl.h)：共享 C89 IOCTL ABI（`\\.\XpNeptune0`，ABI v1），定义 `GET_INFO`、`CTX_CREATE`、`CTX_DESTROY`、`BLOB_CREATE`、`BLOB_DESTROY`、`SUBMIT_3D`。
- [xpnpt.c](xpnpt.c)：XP x86 WDM 功能驱动（`1af4:1050` class `0x0380` 独占绑定）。使用 `<ntifs.h>`、16 项 split virtqueue、16 KiB DMA 公共缓冲、单会话所有权、BAR4（`< 4 GiB`，64 MiB）按 64 KiB 对齐分配，并以 `MmMapIoSpace(MmNonCached)` + `IoAllocateMdl` + `MmBuildMdlForNonPagedPool` + `MmMapLockedPagesSpecifyCache(UserMode, MmNonCached)` 将 HOST3D blob 安全映射到用户态（卸载或进程退出时通过 `KeStackAttachProcess` 在原进程上下文解映射）。
- [xptri.c](xptri.c)：XP SP3 用户态 Neptune v2 D3D11 客户端。复用 `Source/probes/win7-d3d/dxtest/shaders_dxtest.h` 中已签名的 `kDXBC_VS4_PosUvCol` 与 `kDXBC_PS4_Color`，创建两个 BAR4 blob（64 KiB 命令环/回复区 + 512 KiB 回读区），在 256×256 `DXGI_FORMAT_B8G8R8A8_UNORM` 离屏纹理上先后渲染 Frame 2（深绿底 + 倒置 CMY 三角形）和 Frame 1（深蓝底 + 正置 RGB 三角形），断言采样像素并弹出 Win32 窗口展示 Frame 1。
- [lab.c](lab.c)：针对副设备的安装、状态读取（接受 v0.2 `stage=19` 与 v0.3 `stage=20`）和 `DIF_REMOVE` 卸载工具。
- [xpnpt.inf](xpnpt.inf)、[build.cmd](build.cmd)、[make-iso.sh](make-iso.sh)：WDK 7.1 XP x86 构建与 ISO 打包。

## 实测环境和复现

1. 在独立 XP 副本中准备 WDK 7.1（`C:\WinDDK\7600.16385.1`），安装前创建可回滚的磁盘快照。
2. 启动参数与 v0.2 相同（保留 `VGA` 作为主桌面输出、`virtio-gpu-gl-pci` 作为副加速卡且 `max_outputs=1`；**不要使用 `max_outputs=0`**）。宿主环境变量增加 `DXMT_LOG_LEVEL=info`、`DXMT_PROFILE=1`、`NPT_DEBUG=profile` 以捕获 DXMT/Metal 执行证据。

```sh
-vga none -global VGA.vgamem_mb=32 \
-device virtio-gpu-gl-pci,hostmem=64M,blob=true,neptune=true,max_outputs=1,id=accel,addr=3 \
-device VGA,id=desktop,addr=2
```

3. macOS 在本目录执行 `./make-iso.sh` 生成 ISO 并挂到实验机。XP 管理员命令行运行：

```bat
D:\build.cmd
cd /d C:\xpnpt
lab install
lab
xptri --hold 12 --dump c:\xpnpt\tri.bmp
xptri --hold 6
lab remove
sc query xpnpt
xptri --hold 1
sc query vagvbe
```

## 0.3 实测结果（2026-12-27）

- **编译**：WDK 7.1 XP x86 下 `xpnpt.c`（`/W4`）、`lab.c`、`xptri.c` 全部零错误零警告。
- **安装**：`Installed. Reboot required: 0`，`stage=20 capsets=3 wire=2 caps=0x000000b6 reply=0x1103`。
- **首次运行（`ctx=1`，冷编译）**：

```text
xpnpt abi=1 wire=2 caps=0x000000b6 capsets=3 bar4=0x00000000f8000000 (64 MiB)
ctx=1 ring_res=1 read_res=2 ring_va=003D0000 read_va=00940000
D3D11CreateDevice S_OK, FeatureLevel=0xb000
Frame2 pitch=1024 mapped=262144 bg=(13,64,26) botY=(235,234,41) PASS
Frame1 pitch=1024 mapped=262144
  bg(8,8)=(20,36,71) ... bl(66,200)=(31,34,191) center=(98,79,78) PASS
```

- **重复运行（`ctx=2`，命中 DXMT 磁盘 shader 缓存）**：

```text
xpnpt abi=1 wire=2 caps=0x000000b6 capsets=3 bar4=0x00000000f8000000 (64 MiB)
ctx=2 ring_res=3 read_res=4 ring_va=003D0000 read_va=00940000
D3D11CreateDevice S_OK, FeatureLevel=0xb000
Frame2 pitch=1024 mapped=262144 bg=(13,64,26) botY=(235,234,41) PASS
Frame1 pitch=1024 mapped=262144
  bg(8,8)=(20,36,71) top(128,60)=(213,22,20) br(190,200)=(31,192,32)
  bl(66,200)=(31,34,191) center=(98,79,78) PASS
```

- **XP 窗口截图**：`/private/tmp/vag-xp-dev/triangle.png`（无遮挡 RGB 平滑插值三角形，标题栏 `FL=0xb000 pitch=1024 F1=PASS F2=PASS center=(98,79,78)`）。
- **宿主 QEMU / DXMT / Metal 日志摘录（`/private/tmp/vag-xp-dev/host.log`）**：

```text
virtio_gpu_cmd_ctx_create ctx 0x1, name xptri
virtio_gpu_cmd_res_create_blob res 0x1, size 65536
npt: loaded D3D11 library: libdxmt-native.dylib
npt: created Neptune context 1 (xptri)
virtio_gpu_cmd_res_create_blob res 0x2, size 524288
npt: created ring 1 for context 1 (blob res_id=1)
info:  Maximum supported feature level: D3D_FEATURE_LEVEL_11_1
info:  Using feature level D3D_FEATURE_LEVEL_11_0
DXMT-PROF reason=destroy window_wall_ns=381649000 submits=3 encode_ns=67721957 ... render_passes=2 compute_passes=0 blit_passes=2 present_passes=0 sync_waits=3 sync_wait_ns=71704000 ... gpu_finish_ns=3724000 shader_hits=0 shader_misses=4 shader_disk_hits=0 shader_compiles=2 ... pso_hits=1 pso_misses=1 pso_compiles=1
virtio_gpu_cmd_res_unref res 0x2
virtio_gpu_cmd_res_unref res 0x1
virtio_gpu_cmd_ctx_destroy ctx 0x1

virtio_gpu_cmd_ctx_create ctx 0x2, name xptri
virtio_gpu_cmd_res_create_blob res 0x3, size 65536
npt: created Neptune context 2 (xptri)
virtio_gpu_cmd_res_create_blob res 0x4, size 524288
npt: created ring 1 for context 2 (blob res_id=3)
DXMT-PROF reason=destroy window_wall_ns=335411000 submits=3 encode_ns=2673709 ... render_passes=2 compute_passes=0 blit_passes=2 present_passes=0 sync_waits=3 sync_wait_ns=6049000 ... gpu_finish_ns=2910000 shader_hits=0 shader_misses=4 shader_disk_hits=2 shader_compiles=0 ... pso_hits=1 pso_misses=1 pso_compiles=1
virtio_gpu_cmd_res_unref res 0x4
virtio_gpu_cmd_res_unref res 0x3
virtio_gpu_cmd_ctx_destroy ctx 0x2
```

- **卸载与负对照**：`lab remove` 后 `sc query xpnpt` 返回 `STATE: 1 STOPPED`；再次运行 `xptri --hold 1` 正常失败并报告 `Failed to open \\.\XpNeptune0 (err=2)`；`sc query vagvbe` 仍为 `STATE: 4 RUNNING`，桌面操作正常。

| stage | 含义 |
|---|---|
| 1–4 | PCI 配置、BAR/DMA、特性、队列 |
| 5–7 | 枚举、读取 Neptune capset、创建上下文 |
| 11–18 | v0.2 一次性 blob/ring 写回及清理步骤 |
| 8 / 10 | 销毁上下文失败 / 复位失败（保留 DMA 页，关机恢复快照） |
| 9 / 19 | 旧版仅握手完成 / v0.2 完成传输测试 |
| 20 | v0.3 常驻传输驱动就绪，已创建 `\\.\XpNeptune0` 符号链接 |

## 当前边界与下一步

- **已证明**：XP SP3 x86 可通过独立 WDM 驱动（绕开 WDDM）经 Neptune v2 共享命令环驱动 Apple Silicon Metal（DXMT Native）执行真实 D3D11 shader 编译/缓存、render pass、staging blit 与像素回读，并在 XP Win32 窗口稳定显示，重复运行与卸载负对照均通过。
- **待验证 / 下一步（P4）**：接入 Triton 的 D3D9 状态/固定功能/shader 转译代码，先以应用目录内的局部 `d3d9.dll` 实现最小 `Direct3DCreate9` / Device / Draw / Present 子集，并保留 D3DMetal 后端兼容验证及 Xcode/Instruments Metal trace 归档。
