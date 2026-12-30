# XPDM native DirectX path: validation and OpenGL handoff

Release candidate revision: `0x11448` (Windows XP x86, WDK 7.1). This is a native XPDM driver, not an app-local Direct3D/DirectDraw replacement. System `ddraw.dll`, `d3d8.dll`, and `d3d9.dll` enter `vagdisp.dll`/XPDM DDI and the Neptune command ring/host DXMT Metal backend. The display miniport remains `vagvbe.sys`. The shared Triton shader translator changes in this release are guarded for `VAG_KERNEL_TRITON` native path use. OpenGL is separate and not included in this release.

## Maintenance notes

- DirectDraw: ordinary windowed color fill, source/destination keys, overlap blit, WHITENESS and SRCCOPY work. Native XP DirectDraw filters unadvertised SRCINVERT before the driver; the probe deliberately reports this as `SKIP` (`DDERR_NORASTEROPHW`), not a pass. Legacy ROP support is limited by the XP runtime/DDI.
- Fullscreen 2D flip chains: XP rotates which `DD_SURFACE_GLOBAL` is the old primary. Copying a backed target into fixed scanout left the old primary with offset zero, which then became the next backbuffer and returned E_NOTIMPL on CPU ColorFill. The 2D-only path now swaps scanout/owned backing contents row-wise and moves ownership to the old front, so independent back/front contents survive repeated flips. The 3D-device flip path is unchanged. Current bounded repair is for matching full-screen geometry with an owned target allocation and zero-offset old front; multiple backbuffers were not validated.
- Direct3D 7 fixed-function: `GUID_D3DExtendedCaps.dwFVFCaps=8` enables the native runtime to deliver TEXCOORDINDEX state instead of silently using only UV0. 3DMark2000 Adventure's magenta atlas padding was sampled in the wrong coordinate set; no texture replacement or app workaround is required.
- Direct3D 8: native declaration/VS/PS1.x, fixed function, stateblock paths are exercised by `d3d8probe`.
- Direct3D 9: native programmable SM2/HWVP and SM3/HDR paths, shared translator and surface formats. PS1.1 TEXBEM/TEXBEML uses live stage matrix/luminance state; signed V8U8/Q8W8V8U8 mapping and cube-sampler dimension fixes restore the standard 3DMark2001 SE Pixel Shader water test.
- Immediate present: XP d3d9.dll derives its public `PresentationIntervals` from legacy `DDCAPS2_FLIPNOVSYNC` in **raw GDI2 Caps2**, not the raw PresentationIntervals field. Advertise the actual immediate flip/copy implementation through both DDCORECAPS and the raw GDI2 Caps2 bridge; do not advertise unsupported flip interval 2/3/4. This is the actual reason 3DMark06 previously warned, not shader version or the physical VGA aperture. Physical reported aperture and AGP/nonlocal heap negotiation are unchanged.

## Known limitations

- AGP texture acceleration unavailable in DxDiag; no phantom AGP heap is advertised. Physical `GetAvailableTextureMem` remains small; it is not a statement of host Metal texture residency.
- Advanced Pixel Shader (3DMark2001 SE) completes but has visually incorrect output. Experimental PS1.4 BEM/projection candidate passed a six-case exact shader probe but regressed real scene to black; not merged. Do not call this path complete.
- Successful selected benchmark runs do not imply all material/shader/format combinations or benchmark scores are reference-correct. In particular 3DMark06 all-tests/aggregate score is outside this release check; historic SM3/HDR work is not a fresh complete run here.
- OpenGL optimization is a separate next phase; preserve native DirectX baseline with the regression suite before editing shared resources. Don't infer OpenGL readiness from these tests.

## Reproduce

WDK `7600.16385.1`, x86 WXP Free build, existing `build-display.cmd` workflow. Deploy driver only to a test guest/snapshot and reboot. In `xp-vbe`, build and run `build-ddrawprobe.cmd`/`ddrawprobe.exe`, `build-d3d7probe.cmd`/`d3d7probe.exe`, `build-d3d8probe.cmd`/`d3d8probe.exe`, `build-sm2probe.cmd`/`sm2probe.exe`. Native `sm2probe.exe --bump`, `--flip`, `--immediate`, `--stats`; use 32-bit desktop for pixel checks. DxDiag Display → Test DirectDraw (windowed primary stripes, windowed offscreen square, fullscreen flip square) and Test Direct3D (7/8/9 rotating cubes); only confirm visually observed tests. Launch 3DMark06 normally from its installed shortcut without command flags or warning suppression.

## Recorded clean 0x11448 validation (2026-12-30)

Test VM: isolated offline COW copy of XP SP3, 1 GB RAM, four emulated x86 CPUs on Apple Silicon; native system runtime DLLs, DXMT Metal backend. No app-local DLL, application patch, command-line compatibility override, or registry warning suppression. Visual tests were observed before confirming.

| Path | Evidence |
|---|---|
| DxDiag DirectDraw | 3/3 visual tests, all successful (primary stripes, windowed moving square, fullscreen moving square) |
| Native DirectDraw | 7/7 required tests, including three distinct NOVSYNC flips with pre-/post-flip front/back pixel readback; unsupported SRCINVERT separately skipped |
| DxDiag Direct3D 7/8/9 | All 3 native rotating textured cubes and all-success lines |
| Native D3D7 | 2/2 exact lightmap pixels (64,0,192 and 32,64,96) |
| Native D3D8 | 5/5 |
| Native D3D9 | Full SM2 regression exit 0; sampler11, fixed-function transform, D24S8, blend factor, constant matrices, R32F cube sampling explicitly pass; TEXBEM 4/4; fullscreen flip 6/6, immediate windowed 6/6 with exact visible desktop pixels |
| Native caps | PresentationIntervals 0x80000001, expected PS/VS3.0; no new fallback, present/read/texture/shader failures, owned surfaces and shader tokens zero after native regression shutdown |
| 3DMark06 Advanced Edition 1.2 | Normal cold launch directly from desktop; no warning or dismissal; SM2/HDR/CPU tests become selectable 2/2 each. Selected GT1 Return to Proxycon completed at 1280x1024, 67.868 FPS. Overall score N/A (single test). |
| 3DMark2001 SE standard Pixel Shader | Lit textured water observed on clean 11448, nonblank scene |
| 3DMark2000 Adventure High Detail | 1024x768, 32-bit display/textures, 24-bit depth. Neutral lightmapped courtyard observed at 2.86s; no magenta regression. |

## XPDM 0x1144B (0.6.0.3) — 3DMark06 HUD (2026-12-30 UTC)

A genuine COM3 custom desktop (1384x818) followed by 1280x800 native
3DMark06 fullscreen had the correct raw frame dimensions, but omitted the
white HUD background/black labels while retaining the blue values. The
same defect existed in earlier standard-mode screenshots. Trace: the
1024x64 ARGB panel uses fixed-function XYZ+UV, one stage, both COLOROP and
ALPHAOP SELECTARG1(TEXTURE), unused ARG2=TFACTOR (numeric 3), standard SRCALPHA blend. The independent [14a] probe used SPECULAR (numeric 4).
A simple alpha routing change did not fix the real scene. The equivalent
compact texture-only route avoids the unnecessarily generated TSS variant,
preserving coordinate/transform and multi-stage checks. No app-specific
shader, caps spoofing, or resolution override.

The fresh WDK7.1 signed mixed Guest Tools ISO installed in an isolated XP
SP3 x86 COW guest (exit 3010, reboot). The actual native 0x1144B driver shows
the full HUD in GT1 and GT2 and returns to the custom desktop correctly.
Same benchmark settings (1280x800, AA None, Optimal, VS/PS 3.0):
SM2 score 7284, GT1 65.704 FPS, GT2 55.689 FPS. Baseline 0x1144A: 7160,
65.573 and 53.766 FPS. These are single comparison runs, not a guaranteed
performance improvement. Native DD 7/7 (SRCINVERT optional skip), D3D7
lightmap 2/2, D3D8 5/5, GL10/10, SM2 full probe, immediate6/6, flip and bump
passed. New [14a] exact translucent texture-only RGB=(64,96,128) with unused
SPECULAR also passed. No outstanding allocations or fallback/read/present/
shader failures in the native suite.

SM2 baseline profiling recorded 15.72M draws/14,614 flip calls, 12.90M
constant buffer updates and 10.26GB of exact VS/PS float payload over both
tests; shader compile misses totaled 0.113s, readback map/unmap/copy about
0.7ms per flip. This indicates significant CPU submission/constant traffic
rather than compilation stalls. Host publisher cadence is not actual
benchmark frame time. No general stutter fix is claimed by this HUD patch.

Additional installed 0x1144B checks: actual interactive DxDiag DirectDraw
all three tests (stripes, windowed and fullscreen moving square) and
D3D7/8/9 textured cubes were observed and all passed. DxDiag displayed
0.06.0000.0003, estimated 256.0MB and the actual restored custom
1384x818/32-bit/60Hz mode.

### Constant-buffer size experiment (rejected; not shipped)

A separate diagnostic DLL toggled current coarse 8/16/32/64/128/full
constant-buffer size classes and finer 4–240 register classes, preserving
shader values and invalidation. Identical standalone native GT1
1280x800 runs gave 64.972 vs 63.719 FPS. A native flip callback histogram
after the first full-size programmable VS+PS draw gave p50 12.5 vs 13.0ms,
p95 26.5 vs 28.0ms and p99 32.5 vs 34.0ms (callback spacing, not GPU
completion). QEMU CPU was 116.63% vs 117.57%, render-worker CPU 26.49% vs
26.02% (100% one CPU core). Exact PS/VS float bytes declined from
3,542,237,696 to 3,270,580,864 (7.7%; normalized per draw 5.4%), but the
candidate did not improve CPU or frame pacing. No error/fallback appeared;
nevertheless the candidate was not merged. A single pair is not proof
of a small performance change. The release retains the old sizing and
only the independently validated HUD correctness change.

## XPDM 0x1144D (0.6.0.5) — loading texture and managed mip chains

3DMark06 black loading artwork used pretransformed XYZRHW vertices, one
1024x1024 XRGB texture, and both COLOROP and ALPHAOP MODULATE(TEXTURE,TFACTOR).
The old general TSS shader was incompatible with the legacy compact TL
varying linkage. The exact single-stage compact equivalent multiplies
texture by actual constant factor (including alpha); no app-specific
shader handling. Native [14b] changed 0/2 to 2/2. Real loading now displays
the artwork, title, logos and progress.

GT1 1280x800 had pronounced gold/black interference and granularity over
minified floor and rail materials. Trace: native system D3D9 sent 169
TEXBLT commands (no DP2 BLT); managed system-memory source roots had 8–12
mips with attachments, but destination lightweight surfaces had only
level zero allocated. Actual BC1/2/3 material samplers requested mip linear.
The opt-in diagnostic copied 146/146 full 2D chains, 1,345 lower levels,
23,370,061 bytes; real floor texture/lighting became substantially smoother.
Exact [13m] A8R8G8B8 and DXT1 seven-level pixel tests pass 6/6 (old 2/6):
NONE samples red base, POINT/LINEAR minification sample green last level.
No fabricated mip content: attachment format, pitch, logical dimensions
(and BC storage dimensions), count and bounded size checked; bytes copied
into destination-owned shadow during TEXBLT. Resource cache includes mip
count/version; D3D11 real subresources, NONE clamps LOD zero. Unsupported
partial copy or CPU update drops stale lower chain. Supported scope is
full managed 2D TEXBLT chains, not complete partial mip, cube, volume or
autogeneration semantics. No AA used; not a full conformance claim.

### Rejected 0x1144C depth-bias experiment — NOT shipped

In isolation the advertised D3D9 depth bias omission appeared correctable
by normalized UNORM signed integer and slope bits, native exact D16/D24S8
8/12→12/12. Actual GT1 trace had no nonzero bias. But full 1144C combined
production benchmark exposed a regression: GT2 Firefly Forest at 14.64s
large black sky polygon, absent in prior 1144B at 14.36s. Same diagnostic
DLL with only bias flag off (mips and loading on) had normal sky throughout
13.55–18.04s (at 14.70s matched scene). Thus the apparently successful
synthetic depth-bias fix was rejected. Its source is preserved separately,
not part of 1144D. Prior depth-bias behavior retained until actual DXMT
semantics are addressed; no new depth-bias conformance claim.

### Clean 0x1144D native regression

Fresh WDK7.1 signed mixed ISO, all 247 file hashes checked, actual
Setup.exe returned 3010 and rebooted isolated XP SP3 x86 COW guest.
Installed vagdisp.dll SHA256 matches ISO; system d3d9.dll rev1144D.
Full SM2 no failures, mip6/6, TFACTOR2/2, DD7/7 (unadvertised SRCINVERT
skipped), D3D7 2/2, D3D8 5/5, native GL10/10, unmap stress 256/256
visible pixels and 38/38 explicit reads, IMMEDIATE6/6, fullscreen flip
six frames, TEXBEM4/4. No fallback/read/present/shader/texture failure,
zero live allocations, contexts, surfaces or destroy failure at end.

Production actual 3DMark06: genuine custom 1384x818 desktop to 1280x800
AA None/Optimal VS/PS3.0. Signed 1144D GT2 normal sky at 12.13–17.90s
including 14.44s; GT1 complete loading art and corrected lit floor at
26.54s and 27.69s, HUD retained. Both targeted runs stopped manually
after relevant evidence; no new aggregate benchmark score claimed.
