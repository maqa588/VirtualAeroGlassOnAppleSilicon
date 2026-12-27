# XP x86 Neptune 传输实验

仅用于有快照的隔离测试副本。0.2 版在 PnP START 时执行一次固定测试，随后复位副设备。没有用户态 DMA 接口，不安装显示 DLL，不替换 XP 的系统组件。不要在承担桌面输出或已有其他驱动的 VirtIO 设备上执行。安装工具会强制更新匹配的设备，实验机只能有一块匹配的副卡。

## 实测环境和复现

1. 在独立 XP 副本中准备 WDK 7.1，安装前创建可回滚的磁盘快照。此次使用 APFS 克隆、qcow2 写入层和暂停 VM 时复制的安装前磁盘层。磁盘层不含内存，恢复相当于断电后启动。保留原始 backing file。测试副本不联网。
2. 使用 Virtual Aero Glass 随附 QEMU 11.1.50、PC/TCG、Core Duo 单核、1 GiB 内存。以下是相对普通 XP 启动命令的图形参数，替换原 VGA 选项。保留应用的 GL 显示通道和 render server。实测环境设 VIM_DISPLAY_GL=1、NPT_BACKEND=dxmt、ANGLE_DEFAULT_PLATFORM=metal，RENDER_SERVER_EXEC_PATH 指向 Runtime/libexec/virgl_render_server，DYLD_FALLBACK_LIBRARY_PATH 指向 Runtime/lib。无窗口测试使用 -display none 和已连接的 VIM_INSTALLER_DISPLAY_SOCKET，QMP screendump 指定 desktop、head 0。监视器开启 trace-event virtio_gpu_cmd_* on。

```sh
-vga none -global VGA.vgamem_mb=32 \
-device virtio-gpu-gl-pci,hostmem=64M,blob=true,neptune=true,max_outputs=1,id=accel,addr=3 \
-device VGA,id=desktop,addr=2
```

**不要使用 max_outputs=0**。早期 -vga std 加零输出设备可通过静态 PCI 查询，但开始通信时宿主进程在 qemu_console_gl_ctx_create 崩溃。恢复启动后一次安装报 0xe0000234，重新编译后安装成功。成功配置同时调整了控制台顺序和输出数量，未单独归因。

3. macOS 在本目录执行 `./make-iso.sh`，只打包五个文本文件。将输出 ISO 作为只读光盘挂到实验副本。XP 管理员命令行运行以下命令，光驱盘符按实际情况调整。构建默认使用 C:\WinDDK\7600.16385.1 和专用工作目录 C:\xpnpt。构建失败时停止，避免安装旧文件。

```bat
D:\build.cmd
cd /d C:\xpnpt
lab install
lab
sc query vagvbe
```

4. 对照当前宿主 trace。lab 读取设备注册表 XpNptResult，单独执行不会重新触发测试，旧值可能残留。仅凭服务 RUNNING 或旧的 stage 不算通过。可用 D:\status.cmd 辅助检查。
5. 执行 `lab remove`，再查 `sc query xpnpt`。实测 STOPPED，vagvbe 在测试后仍 RUNNING，XP 可正常关机。DIF_REMOVE 移除设备实例，缓存 INF 和服务可能保留，重启可重新绑定。彻底回滚应关机丢弃实验层并移除额外 PCI 设备。未验证睡眠、热拔插或完整模式切换。

## 实测结果

XP 5.1.2600 报告如下。两次安装均有独立 worker 日志。QMP 中 1234:1111 的 VGA BAR0 为 32 MiB，1af4:1050 的 BAR2 为 0xfe000000 / 16 KiB，BAR4 为 0xf8000000 / 64 MiB。地址由 PnP 分配，代码没有硬编码这些地址。

```text
stage=19 capsets=3 wire=2 caps=0x000000b6 reply=0x1100
```

宿主日志摘录（省略时间、PID 等前缀）。另有未找到 D3D12CreateDevice 的日志，本实验只使用 Neptune 传输命令。

```text
virtio_gpu_cmd_ctx_create ctx 0x1, name xpnpt
virtio_gpu_cmd_res_create_blob res 0x1, size 65536
npt: loaded D3D11 library: libdxmt-native.dylib
npt: loaded DXGI library: libdxmt-native.dylib
npt: created Neptune context 1 (xpnpt)
virtio_gpu_cmd_ctx_submit ctx 0x1, size 88
npt: created ring 1 for context 1 (blob res_id=1)
virtio_gpu_cmd_ctx_submit ctx 0x1, size 40
virtio_gpu_cmd_ctx_submit ctx 0x1, size 40
virtio_gpu_cmd_ctx_submit ctx 0x1, size 32
virtio_gpu_cmd_res_unref res 0x1
virtio_gpu_cmd_ctx_destroy ctx 0x1
```

[xpnpt.c](xpnpt.c) 用 8 项 split virtqueue、单条在途请求和 32 位 DMA 公共页。按 Neptune v2 的 npt_protocol_transport.h 构造 CREATE、两次 WRITE_EXTRA 和 DESTROY。XP 只读取 BAR4 第一页偏移 192，依次等到 0x58504e31 和 0x58504e32 才能通过。命令由 SUBMIT_3D 传输，未通过共享环的 tail 送入。hostmem 和 DMA 公共页相互独立。

| stage | 含义 |
|---|---|
| 1–4 | PCI 配置、BAR/DMA、特性、队列 |
| 5–7 | 枚举、读取 Neptune capset、创建上下文 |
| 11–13 | 检查 BAR4 并创建 blob、MAP_BLOB、映射第一页和建环 |
| 14–15 | 第一次和第二次写回 |
| 16–18 | 销毁环、解除映射、释放资源 |
| 8 / 10 | 销毁上下文失败 / 复位失败（保留 DMA 页，关机恢复快照） |
| 9 / 19 | 旧版仅握手完成 / 0.2 完成全部传输测试 |

下一步先让 XP 写入共享环并验证 head 和独立回复区，然后创建 D3D11 设备、离屏 clear、三角形及 staging 回读。以 XP 窗口像素和 Metal capture 配对验收。当前未证明 GPU 执行绘制，也未接入 Triton 或 Direct3D 9。
