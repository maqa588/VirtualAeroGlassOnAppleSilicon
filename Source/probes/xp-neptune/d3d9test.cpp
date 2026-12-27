// SPDX-License-Identifier: MIT
// Standard <d3d9.h> XP SP3 test app exercising the local d3d9.dll:
//   Test 1: Fixed-function transformed XYZRHW | DIFFUSE triangle (DrawPrimitiveUP)
//   Test 2: Fixed-function 3D XYZ | DIFFUSE + WVP + VB + Z-buffer occlusion
//   Test 3: Programmable D3D9 vs_2_0 / ps_2_0 shaders via Triton translator + constants

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef IDirect3D9 *(WINAPI *PFN_Direct3DCreate9)(UINT);

#define WIN_W 384
#define WIN_H 384

struct VtxRhw { float x, y, z, rhw; DWORD color; };
struct Vtx3D  { float x, y, z; DWORD color; };

/* Standard D3D9 SM2.0 vertex shader:
 *   vs_2_0
 *   dcl_position v0
 *   dcl_color0   v1
 *   add oPos, v0, c0
 *   mov oD0, v1
 */
static const DWORD kVS20_PassOffset[] = {
    0xFFFE0200u,
    0x0200001Fu, 0x80000000u, 0x900F0000u, /* dcl_position v0 */
    0x0200001Fu, 0x8000000Au, 0x900F0001u, /* dcl_color0   v1 */
    0x03000002u, 0xC00F0000u, 0x90E40000u, 0xA0E40000u, /* add oPos, v0, c0 */
    0x02000001u, 0xD00F0000u, 0x90E40001u, /* mov oD0, v1 */
    0x0000FFFFu
};

/* Standard D3D9 SM2.0 pixel shader:
 *   ps_2_0
 *   dcl v0
 *   mul r0, v0, c0
 *   mov oC0, r0
 */
static const DWORD kPS20_Tint[] = {
    0xFFFF0200u,
    0x0200001Fu, 0x80000000u, 0x900F0000u, /* dcl v0 */
    0x03000005u, 0x800F0000u, 0x90E40000u, 0xA0E40000u, /* mul r0, v0, c0 */
    0x02000001u, 0x800F0800u, 0x80E40000u, /* mov oC0, r0 */
    0x0000FFFFu
};

static void set_identity(D3DMATRIX *m) {
    memset(m, 0, sizeof(*m));
    m->m[0][0] = m->m[1][1] = m->m[2][2] = m->m[3][3] = 1.0f;
}

static bool sample_bb(IDirect3DDevice9 *dev, int x, int y, int *r, int *g, int *b) {
    IDirect3DSurface9 *bb = NULL;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) return false;
    D3DLOCKED_RECT lr;
    if (FAILED(bb->LockRect(&lr, NULL, D3DLOCK_READONLY))) { bb->Release(); return false; }
    const unsigned char *p = (const unsigned char *)lr.pBits + y * lr.Pitch + x * 4;
    *b = p[0]; *g = p[1]; *r = p[2];
    bb->UnlockRect();
    bb->Release();
    return true;
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcA(h, m, w, l);
}

int main(int argc, char **argv) {
    int hold_sec = 0;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--hold") && i + 1 < argc) hold_sec = atoi(argv[++i]);
    }

    HMODULE hMod = LoadLibraryA("d3d9.dll");
    if (!hMod) { fprintf(stderr, "LoadLibrary(d3d9.dll) failed err=%lu\n", GetLastError()); return 1; }
    char path[MAX_PATH] = { 0 };
    GetModuleFileNameA(hMod, path, MAX_PATH);
    printf("Loaded d3d9.dll: %s\n", path);

    PFN_Direct3DCreate9 pCreate = (PFN_Direct3DCreate9)GetProcAddress(hMod, "Direct3DCreate9");
    if (!pCreate) { fprintf(stderr, "Direct3DCreate9 not found\n"); return 2; }

    IDirect3D9 *d3d = pCreate(D3D_SDK_VERSION);
    if (!d3d) { fprintf(stderr, "Direct3DCreate9 returned NULL\n"); return 3; }
    D3DADAPTER_IDENTIFIER9 aid;
    d3d->GetAdapterIdentifier(0, 0, &aid);
    printf("Adapter: %s (%s)\n", aid.Description, aid.Driver);

    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.lpszClassName = "XpD3D9TestCls";
    RegisterClassA(&wc);
    RECT wr = { 0, 0, WIN_W, WIN_H };
    AdjustWindowRect(&wr, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, FALSE);
    HWND hwnd = CreateWindowA("XpD3D9TestCls",
                              "XP D3D9 (Triton -> Neptune -> Metal)",
                              WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
                              40, 20, wr.right - wr.left, wr.bottom - wr.top,
                              NULL, NULL, wc.hInstance, NULL);

    D3DPRESENT_PARAMETERS pp;
    memset(&pp, 0, sizeof(pp));
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferWidth = WIN_W;
    pp.BackBufferHeight = WIN_H;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.EnableAutoDepthStencil = TRUE;
    pp.AutoDepthStencilFormat = D3DFMT_D24S8;
    pp.hDeviceWindow = hwnd;

    IDirect3DDevice9 *dev = NULL;
    HRESULT hr = d3d->CreateDevice(0, D3DDEVTYPE_HAL, hwnd,
                                   D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev);
    if (FAILED(hr) || !dev) {
        fprintf(stderr, "CreateDevice failed hr=0x%08lx\n", (unsigned long)hr);
        d3d->Release();
        return 4;
    }
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetRenderState(D3DRS_LIGHTING, FALSE);

    /* ---- Test 1: Fixed-function transformed XYZRHW | DIFFUSE ---- */
    static const VtxRhw v1[3] = {
        { 192.0f,  42.0f, 0.5f, 1.0f, 0xFFFF0000u },
        { 342.0f, 342.0f, 0.5f, 1.0f, 0xFF00FF00u },
        {  42.0f, 342.0f, 0.5f, 1.0f, 0xFF0000FFu },
    };
    dev->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF0A2828u, 1.0f, 0);
    dev->BeginScene();
    dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, v1, sizeof(VtxRhw));
    dev->EndScene();
    dev->Present(NULL, NULL, NULL, NULL);

    int r=0, g=0, b=0, r2=0, g2=0, b2=0, r3=0, g3=0, b3=0;
    sample_bb(dev, 8, 8, &r, &g, &b);
    sample_bb(dev, 192, 95, &r2, &g2, &b2);
    sample_bb(dev, 290, 300, &r3, &g3, &b3);
    bool ok1 = (g > r + 15 && b > r + 15) && (r2 > 160 && r2 > g2 + 80) && (g3 > 160 && g3 > r3 + 80);
    printf("Test1(FF-XYZRHW): bg=(%d,%d,%d) top=(%d,%d,%d) br=(%d,%d,%d) %s\n",
           r, g, b, r2, g2, b2, r3, g3, b3, ok1 ? "PASS" : "FAIL");

    /* ---- Test 2: FF 3D + WVP + VB + Z-buffer occlusion ---- */
    D3DMATRIX id; set_identity(&id);
    dev->SetTransform(D3DTS_WORLD, &id);
    dev->SetTransform(D3DTS_VIEW, &id);
    dev->SetTransform(D3DTS_PROJECTION, &id);
    dev->SetRenderState(D3DRS_ZENABLE, TRUE);
    dev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
    dev->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);

    /* Draw near GREEN triangle (z=0.3) FIRST, then far RED quad (z=0.8) SECOND */
    Vtx3D v2[9] = {
        {  0.00f,  0.60f, 0.3f, 0xFF00FF00u },
        {  0.55f, -0.50f, 0.3f, 0xFF00FF00u },
        { -0.55f, -0.50f, 0.3f, 0xFF00FF00u },
        { -0.85f,  0.85f, 0.8f, 0xFFFF0000u },
        {  0.85f,  0.85f, 0.8f, 0xFFFF0000u },
        {  0.85f, -0.85f, 0.8f, 0xFFFF0000u },
        { -0.85f,  0.85f, 0.8f, 0xFFFF0000u },
        {  0.85f, -0.85f, 0.8f, 0xFFFF0000u },
        { -0.85f, -0.85f, 0.8f, 0xFFFF0000u },
    };
    IDirect3DVertexBuffer9 *vb = NULL;
    dev->CreateVertexBuffer(sizeof(v2), 0, D3DFVF_XYZ | D3DFVF_DIFFUSE, D3DPOOL_DEFAULT, &vb, NULL);
    void *ptr = NULL;
    if (vb && SUCCEEDED(vb->Lock(0, 0, &ptr, 0))) {
        memcpy(ptr, v2, sizeof(v2));
        vb->Unlock();
    }
    dev->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF101020u, 1.0f, 0);
    dev->BeginScene();
    dev->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE);
    dev->SetStreamSource(0, vb, 0, sizeof(Vtx3D));
    dev->DrawPrimitive(D3DPT_TRIANGLELIST, 0, 3);
    dev->EndScene();
    dev->Present(NULL, NULL, NULL, NULL);

    sample_bb(dev, 192, 192, &r, &g, &b);   /* center: near GREEN wins Z-test */
    sample_bb(dev, 50, 50, &r2, &g2, &b2);  /* outer: far RED visible */
    bool ok2 = (g > 180 && r < 40) && (r2 > 180 && g2 < 40);
    printf("Test2(FF-3D+VB+ZBuf): center=(%d,%d,%d) outer=(%d,%d,%d) %s\n",
           r, g, b, r2, g2, b2, ok2 ? "PASS" : "FAIL");
    if (vb) vb->Release();

    /* ---- Test 3: Programmable SM2.0 VS/PS via Triton translator ---- */
    IDirect3DVertexShader9 *vs = NULL;
    IDirect3DPixelShader9 *ps = NULL;
    hr = dev->CreateVertexShader(kVS20_PassOffset, &vs);
    if (SUCCEEDED(hr)) hr = dev->CreatePixelShader(kPS20_Tint, &ps);

    static const Vtx3D v3[3] = {
        {  0.00f,  0.78f, 0.5f, 0xFFFF0000u },
        {  0.78f, -0.75f, 0.5f, 0xFF00FF00u },
        { -0.78f, -0.75f, 0.5f, 0xFF0000FFu },
    };
    const float vsOff[4]  = { 0.0f, 0.0f, 0.0f, 0.0f };
    const float psTint[4] = { 1.0f, 0.9f, 1.0f, 1.0f };

    dev->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF142448u, 1.0f, 0);
    dev->BeginScene();
    dev->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE);
    dev->SetVertexShader(vs);
    dev->SetPixelShader(ps);
    dev->SetVertexShaderConstantF(0, vsOff, 1);
    dev->SetPixelShaderConstantF(0, psTint, 1);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, v3, sizeof(Vtx3D));
    dev->EndScene();
    dev->Present(NULL, NULL, NULL, NULL);

    sample_bb(dev, 8, 8, &r, &g, &b);
    sample_bb(dev, 192, 95, &r2, &g2, &b2);
    sample_bb(dev, 285, 300, &r3, &g3, &b3);
    int r4=0, g4=0, b4=0;
    sample_bb(dev, 99, 300, &r4, &g4, &b4);
    bool ok3 = (vs && ps) &&
               (b > r + 30 && b > 50) &&
               (r2 > 160 && r2 > g2 + 80) &&
               (g3 > 140 && g3 > r3 + 60) &&
               (b4 > 160 && b4 > r4 + 80);
    printf("Test3(SM2.0-VS/PS): bg=(%d,%d,%d) top=(%d,%d,%d) br=(%d,%d,%d) bl=(%d,%d,%d) %s\n",
           r, g, b, r2, g2, b2, r3, g3, b3, r4, g4, b4, ok3 ? "PASS" : "FAIL");

    if (hold_sec > 0) {
        DWORD end = GetTickCount() + (DWORD)hold_sec * 1000u;
        MSG msg;
        while ((LONG)(end - GetTickCount()) > 0) {
            while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageA(&msg);
            }
            dev->Present(NULL, NULL, NULL, NULL);
            Sleep(100);
        }
    }

    if (ps) ps->Release();
    if (vs) vs->Release();
    dev->Release();
    d3d->Release();
    DestroyWindow(hwnd);
    FreeLibrary(hMod);
    return (ok1 && ok2 && ok3) ? 0 : 5;
}
