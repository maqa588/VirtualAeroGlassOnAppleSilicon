# XP x86 Neptune 传输与局部 D3D9 实验

仅用于有快照的隔离测试副本。不安装系统显示 DLL，不替换 XP 的系统组件，保留原有 `vagvbe` 二维显示。

- **v0.3**：`xpnpt.sys` 常驻 WDM VirtIO-GPU/Neptune 传输驱动（`\\.\XpNeptune0`，IOCTL ABI v1）+ `xptri.exe`（直连 Neptune v2 D3D11 离屏渲染与 `StretchDIBits` 窗口显示）。
- **v0.4（P4）**：抽取无 WDDM 依赖的 Triton D3D9 核心（`triton9/`），封装可复用 Neptune v2 D3D11 客户端（`xpnpt_d3d11.{h,c}`），实现应用目录内局部 `d3d9.dll`（`Direct3DCreate9` → `IDirect3D9` → `IDirect3DDevice9` → `Clear` / `DrawPrimitive` / `DrawPrimitiveUP` / `DrawIndexedPrimitive` / `Present`），并通过标准 `<d3d9.h>` 程序 `d3d9test.exe` 在 XP SP3 x86 真机虚拟环境实测通过。

## 架构与文件

- [xpnpt_ioctl.h](xpnpt_ioctl.h)：共享 C89 IOCTL ABI（`\\.\XpNeptune0`，ABI v1）。
- [xpnpt.c](xpnpt.c)：XP x86 WDM 功能驱动（`1af4:1050` class `0x0380` 独占绑定），`<ntifs.h>`、16 项 split virtqueue、16 KiB DMA 缓冲、BAR4 64 KiB 对齐分配及 `KeStackAttachProcess` 安全解映射用户态 MDL。
- [xpnpt_d3d11.h](xpnpt_d3d11.h) · [xpnpt_d3d11.c](xpnpt_d3d11.c)：可复用 Neptune v2 D3D11 客户端（128 KiB 命令环 + 2 MiB 回读区，支持 Buffer/Tex2D/RTV/DSV/VS/PS/IL/RS/DS/Blend/CB/IndexedDraw/CopyResource/RESOURCE_MAP；对部分缓冲更新自动设置 `has_box=1`）。
- [triton9/](triton9/)：从上游 Mesa Triton 抽取的无 WDDM 核心（`tritonDxbc.{h,c}`、`tritonDDI9_sm4.h`、`tritonDDI9_shader.c`、`tritonDDI9_ff.c`，MIT），配独立 `tritonDDI9.h` 与 WDK 7.1 兼容头（`compat/{stdint.h,triton_log.h,npt_workaround.h}`）。仅用 `#ifndef TR9_XP_STANDALONE` 隔离原有 `ID3D11Device1` 缓存包装。
- [xpd3d9.cpp](xpd3d9.cpp) · [xpd3d9.def](xpd3d9.def)：局部 `d3d9.dll` COM 实现（`IDirect3D9`、`IDirect3DDevice9`、`IDirect3DVertexBuffer9`、`IDirect3DIndexBuffer9`、`IDirect3DVertexDeclaration9`、`IDirect3DVertexShader9`、`IDirect3DPixelShader9`、`IDirect3DSurface9`）。
- [d3d9test.cpp](d3d9test.cpp)：标准 `<d3d9.h>` 验证程序（Test 1: FF 变换 `XYZRHW|DIFFUSE`；Test 2: FF 3D + WVP + VB + Z-buffer 遮挡；Test 3: 可编程 `vs_2_0`/`ps_2_0` + `SetVertexShaderConstantF` / `SetPixelShaderConstantF`）。
- [xptri.c](xptri.c) · [lab.c](lab.c) · [xpnpt.inf](xpnpt.inf) · [build.cmd](build.cmd) · [make-iso.sh](make-iso.sh)：原有探针、安装/卸载工具与 WDK 7.1 ISO 构建脚本。

## 实测环境和复现

1. 独立 XP 副本 + WDK 7.1（`C:\WinDDK\7600.16385.1`）+ 安装前可回滚快照。
2. QEMU 启动参数保留 `VGA` 作为主桌面输出、`virtio-gpu-gl-pci` 作为副加速卡且 `max_outputs=1`（**不要使用 `max_outputs=0`**）。宿主环境变量设 `NPT_BACKEND=dxmt`、`DXMT_LOG_LEVEL=info`、`DXMT_PROFILE=1`、`NPT_DEBUG=profile`。
3. 执行 `./make-iso.sh` 打包并挂入实验机，XP 管理员命令行运行：

```bat
D:\build.cmd
cd /d C:\xpnpt
lab install
lab
xptri --hold 6
d3d9test --hold 10
lab remove
sc query xpnpt
d3d9test --hold 1
sc query vagvbe
```

## v0.4（P4）实测结果（2026-12-27）

- **编译**：WDK 7.1 XP x86 下 `xpnpt.sys`（`/W4`）、`lab.exe`、`xptri.exe`、`tritonDxbc.obj`、`tritonDDI9_shader.obj`、`tritonDDI9_ff.obj`、`xpnpt_d3d11.obj`、`d3d9.dll`、`d3d9test.exe` 全部零错误零警告。
- **模块加载与 3 项 D3D9 实测**：

```text
C:\xpnpt>d3d9test --hold 10
Loaded d3d9.dll: C:\xpnpt\d3d9.dll
Adapter: Virtual Aero Glass XP Neptune (DXMT/Metal) (xpnpt.sys)
Test1(FF-XYZRHW): bg=(10,40,40) top=(210,23,23) br=(36,193,26) PASS
Test2(FF-3D+VB+ZBuf): center=(0,255,0) outer=(255,0,0) PASS
Test3(SM2.0-VS/PS): bg=(20,36,72) top=(209,21,23) br=(31,173,32) bl=(31,30,191) PASS
```

  - Test 1：固定功能变换三角形（`XYZRHW|DIFFUSE`）通过 Triton FF VS/PS 正确绘制。
  - Test 2：近处绿三角形（`z=0.3`）先绘、远处红矩形（`z=0.8`）后绘，Metal 24 位深度测试正确遮挡（中心 `(0,255,0)`、外圈 `(255,0,0)`）。
  - Test 3：真实 `vs_2_0` / `ps_2_0` 字节码经 Triton 实时翻译为 DXBC 并在 Metal 上执行，`psTint=(1.0, 0.9, 1.0, 1.0)` 将绿色分量从 `193` 乘至 `173`，直接证实可编程常量管线生效。
- **截图**：`/private/tmp/vag-xp-dev/d3d9_triangle.png`（无遮挡 RGB 三角形）、`/private/tmp/vag-xp-dev/d3d9_log.png`、`/private/tmp/vag-xp-dev/d3d9_neg.png`。
- **宿主 `DXMT-PROF`**：
  - 首跑（冷编译，`ctx=1`）：`render_passes=3`, `shader_compiles=5`, `pso_compiles=3`。
  - 复跑（修补 `has_box=1` 后，`ctx=2`）：`render_passes=3`, `blit_passes=85`, `shader_disk_hits=5`, `shader_compiles=0`, `pso_compiles=3`, `gpu_finish_ns=71435000`，干净 `res_unref res 0x4/0x3` + `ctx_destroy ctx 0x2`。
- **调试发现**：向 64 KiB 的 `upVB` 写入 60/48 字节子区间时必须置 `npt_cmd_resource_update.has_box = 1`（`top/front=0, bottom/back=1, left=0, right=byte_size`），否则 Neptune 会丢弃该 `resource_update`。
- **卸载与负对照**：`lab remove` 后 `sc query xpnpt` 返回 `STOPPED`；`d3d9test --hold 1` 正常返回 `CreateDevice failed hr=0x8876086a`；`sc query vagvbe` 仍为 `RUNNING`。

## v0.3 历史结果（保留对照）

- `xptri --hold 6`（`ctx=2`）：`D3D11CreateDevice S_OK, FeatureLevel=0xb000`，Frame 2（绿底 CMY）与 Frame 1（蓝底 RGB）均 `PASS`，`DXMT-PROF` 记录 `render_passes=2`, `blit_passes=2`, `shader_disk_hits=2`, `gpu_finish_ns=2.91 ms`。截图：`/private/tmp/vag-xp-dev/triangle.png`。

## 下一步

1. 在 `d3d9.dll` 中补齐纹理采样（`CreateTexture` / `SetTexture` / `SamplerState` / SRV）与 `D3D9` `SetRenderState` 常见状态（混合、Alpha 测试、雾、裁剪）。
2. 验证 D3DMetal 后端兼容性与 Xcode/Instruments Metal trace 归档。
3. 基于验证后的 `xpnpt.sys` 与 `triton9/` 扩充 D3D9.0c 兼容性（并复用至 D3D8/8.1 与后续 XPDM HAL）。
