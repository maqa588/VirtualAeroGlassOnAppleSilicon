// SPDX-License-Identifier: MIT
// Native XPDM DirectDraw 7 probe: strictly loads %SystemRoot%\System32\ddraw.dll.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define DIRECTDRAW_VERSION 0x0700
#include <windows.h>
#include <ddraw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef HRESULT (WINAPI *PFN_DirectDrawCreateEx)(GUID *, VOID **, REFIID, IUnknown *);

static bool lock_px(IDirectDrawSurface7 *s, DWORD x, DWORD y, DWORD *out) {
    DDSURFACEDESC2 d;
    memset(&d, 0, sizeof(d));
    d.dwSize = sizeof(d);
    if (FAILED(s->Lock(NULL, &d, DDLOCK_WAIT | DDLOCK_READONLY, NULL)) || !d.lpSurface)
        return false;
    *out = *(DWORD *)((BYTE *)d.lpSurface + y * d.lPitch + x * 4);
    s->Unlock(NULL);
    return true;
}

static bool fill_rect(IDirectDrawSurface7 *s, RECT *rc, DWORD color) {
    DDBLTFX fx;
    memset(&fx, 0, sizeof(fx));
    fx.dwSize = sizeof(fx);
    fx.dwFillColor = color;
    return SUCCEEDED(s->Blt(rc, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx));
}

static IDirectDrawSurface7 *make_offscreen(IDirectDraw7 *dd, DWORD w, DWORD h, DWORD memCaps) {
    DDSURFACEDESC2 d;
    memset(&d, 0, sizeof(d));
    d.dwSize = sizeof(d);
    d.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
    d.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | memCaps;
    d.dwWidth = w;
    d.dwHeight = h;
    d.ddpfPixelFormat.dwSize = sizeof(DDPIXELFORMAT);
    d.ddpfPixelFormat.dwFlags = DDPF_RGB;
    d.ddpfPixelFormat.dwRGBBitCount = 32;
    d.ddpfPixelFormat.dwRBitMask = 0x00FF0000;
    d.ddpfPixelFormat.dwGBitMask = 0x0000FF00;
    d.ddpfPixelFormat.dwBBitMask = 0x000000FF;
    IDirectDrawSurface7 *s = NULL;
    if (FAILED(dd->CreateSurface(&d, &s, NULL))) return NULL;
    return s;
}

static bool flip_chain(IDirectDraw7 *dd) {
    HWND w=CreateWindowA("STATIC","Native DD flip probe",WS_POPUP|WS_VISIBLE,0,0,640,480,NULL,NULL,GetModuleHandleA(NULL),NULL);
    if(!w) return false;
    HRESULT hr=dd->SetCooperativeLevel(w,DDSCL_EXCLUSIVE|DDSCL_FULLSCREEN);
    if(SUCCEEDED(hr)) hr=dd->SetDisplayMode(640,480,32,0,0);
    IDirectDrawSurface7 *front=NULL,*back=NULL;
    DDSURFACEDESC2 d={};d.dwSize=sizeof(d);d.dwFlags=DDSD_CAPS|DDSD_BACKBUFFERCOUNT;
    d.ddsCaps.dwCaps=DDSCAPS_PRIMARYSURFACE|DDSCAPS_FLIP|DDSCAPS_COMPLEX;d.dwBackBufferCount=1;
    if(SUCCEEDED(hr)) hr=dd->CreateSurface(&d,&front,NULL);
    DDSCAPS2 c={};c.dwCaps=DDSCAPS_BACKBUFFER;
    if(SUCCEEDED(hr)) hr=front->GetAttachedSurface(&c,&back);
    printf("DDFLIP create hr=%08lx (NOVSYNC)\n",(unsigned long)hr);
    bool all=SUCCEEDED(hr);
    DWORD last=0x00112233;
    if(all) all=fill_rect(front,NULL,last);
    DWORD colors[]={0x00ff0000,0x0000ff00,0x000000ff};
    for(int i=0;all&&i<3;i++) {
        DDBLTFX fx={};fx.dwSize=sizeof(fx);fx.dwFillColor=colors[i];
        HRESULT fill=back->Blt(NULL,NULL,NULL,DDBLT_COLORFILL|DDBLT_WAIT,&fx);
        DWORD b=0,f0=0,f1=0;
        bool pb=SUCCEEDED(fill)&&lock_px(back,5,5,&b);
        bool pf0=lock_px(front,5,5,&f0);
        HRESULT flip=front->Flip(NULL,DDFLIP_WAIT|DDFLIP_NOVSYNC);
        bool pf1=SUCCEEDED(flip)&&lock_px(front,5,5,&f1);
        bool ok=pb&&pf0&&pf1&&(b&0xffffff)==colors[i]&&(f0&0xffffff)==last&&(f1&0xffffff)==colors[i];
        printf("DDFLIP %d fill=%08lx flip=%08lx back=%08lx frontBefore=%08lx frontAfter=%08lx %s\n",i,(unsigned long)fill,(unsigned long)flip,(unsigned long)b,(unsigned long)f0,(unsigned long)f1,ok?"PASS":"FAIL");
        all=all&&ok;last=colors[i];
    }
    if(back)back->Release();if(front)front->Release();dd->RestoreDisplayMode();dd->SetCooperativeLevel(w,DDSCL_NORMAL);DestroyWindow(w);
    return all;
}

int main() {
    char sysDir[MAX_PATH], path[MAX_PATH];
    GetSystemDirectoryA(sysDir, MAX_PATH);
    sprintf(path, "%s\\ddraw.dll", sysDir);
    HMODULE mod = LoadLibraryA(path);
    printf("Loaded ddraw.dll: %s (%p)\n", path, (void *)mod);
    if (!mod) return 1;
    PFN_DirectDrawCreateEx fn = (PFN_DirectDrawCreateEx)GetProcAddress(mod, "DirectDrawCreateEx");
    if (!fn) return 2;

    static const GUID kIID_IDirectDraw7 =
        { 0x15e65ec0, 0x3b9c, 0x11d2, { 0xb9, 0x2f, 0x00, 0x60, 0x97, 0x97, 0xea, 0x5b } };
    IDirectDraw7 *dd = NULL;
    HRESULT hr = fn(NULL, (VOID **)&dd, kIID_IDirectDraw7, NULL);
    printf("DirectDrawCreateEx hr=0x%08lx\n", (unsigned long)hr);
    if (FAILED(hr) || !dd) return 3;
    dd->SetCooperativeLevel(NULL, DDSCL_NORMAL);

    DDCAPS caps, hel;
    memset(&caps, 0, sizeof(caps)); caps.dwSize = sizeof(caps);
    memset(&hel, 0, sizeof(hel)); hel.dwSize = sizeof(hel);
    hr = dd->GetCaps(&caps, &hel);
    printf("GetCaps hr=0x%08lx dwCaps=0x%08lx ddsCaps=0x%08lx ckey=0x%08lx\n",
           (unsigned long)hr, (unsigned long)caps.dwCaps,
           (unsigned long)caps.ddsCaps.dwCaps, (unsigned long)caps.dwCKeyCaps);
    printf("DDCaps2=%08lx FLIPNOVSYNC=%s\n",caps.dwCaps2,(caps.dwCaps2 & DDCAPS2_FLIPNOVSYNC)?"yes":"no");
    printf("dwRops: %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx\n",
           (unsigned long)caps.dwRops[0], (unsigned long)caps.dwRops[1],
           (unsigned long)caps.dwRops[2], (unsigned long)caps.dwRops[3],
           (unsigned long)caps.dwRops[4], (unsigned long)caps.dwRops[5],
           (unsigned long)caps.dwRops[6], (unsigned long)caps.dwRops[7]);
    printf("dwSVBCaps=0x%08lx dwSVBRops[3]=0x%08lx dwVSBCaps=0x%08lx\n",
           (unsigned long)caps.dwSVBCaps, (unsigned long)caps.dwSVBRops[3],
           (unsigned long)caps.dwVSBCaps);

    int passed = 0, total = 6;
    IDirectDrawSurface7 *src = make_offscreen(dd, 64, 64, DDSCAPS_VIDEOMEMORY);
    IDirectDrawSurface7 *dst = make_offscreen(dd, 64, 64, DDSCAPS_VIDEOMEMORY);
    if (!src || !dst) {
        printf("CreateSurface(VIDEOMEMORY) failed src=%p dst=%p\n", (void *)src, (void *)dst);
        if (src) src->Release();
        if (dst) dst->Release();
        dd->Release();
        return 4;
    }

    /* Test 1: ColorFill */
    DWORD p0 = 0;
    bool ok1 = fill_rect(dst, NULL, 0x00112233) && lock_px(dst, 10, 10, &p0) && ((p0 & 0x00FFFFFF) == 0x00112233);
    printf("DDTest1(ColorFill): got=0x%08lx %s\n", (unsigned long)p0, ok1 ? "PASS" : "FAIL");
    passed += ok1 ? 1 : 0;

    /* Test 2: Src ColorKey Blt (magenta transparent, green opaque) */
    RECT rL = { 0, 0, 32, 64 }, rR = { 32, 0, 64, 64 };
    fill_rect(dst, NULL, 0x000000FF);
    fill_rect(src, &rL, 0x00FF00FF);
    fill_rect(src, &rR, 0x0000FF00);
    DDCOLORKEY ck = { 0x00FF00FF, 0x00FF00FF };
    src->SetColorKey(DDCKEY_SRCBLT, &ck);
    HRESULT hrb = dst->Blt(NULL, src, NULL, DDBLT_KEYSRC | DDBLT_WAIT, NULL);
    DWORD pL = 0, pR = 0;
    bool ok2 = SUCCEEDED(hrb) && lock_px(dst, 10, 10, &pL) && lock_px(dst, 40, 10, &pR) &&
               ((pL & 0x00FFFFFF) == 0x000000FF) && ((pR & 0x00FFFFFF) == 0x0000FF00);
    printf("DDTest2(SrcColorKey): hr=0x%08lx L=0x%08lx R=0x%08lx %s\n",
           (unsigned long)hrb, (unsigned long)pL, (unsigned long)pR, ok2 ? "PASS" : "FAIL");
    passed += ok2 ? 1 : 0;

    /* Test 3: Dst ColorKey Blt (only overwrite blue pixels) */
    fill_rect(dst, &rL, 0x000000FF);
    fill_rect(dst, &rR, 0x00FF0000);
    fill_rect(src, NULL, 0x0000FFFF);
    DDCOLORKEY dck = { 0x000000FF, 0x000000FF };
    dst->SetColorKey(DDCKEY_DESTBLT, &dck);
    hrb = dst->Blt(NULL, src, NULL, DDBLT_KEYDEST | DDBLT_WAIT, NULL);
    bool ok3 = SUCCEEDED(hrb) && lock_px(dst, 10, 10, &pL) && lock_px(dst, 40, 10, &pR) &&
               ((pL & 0x00FFFFFF) == 0x0000FFFF) && ((pR & 0x00FFFFFF) == 0x00FF0000);
    printf("DDTest3(DstColorKey): hr=0x%08lx L=0x%08lx R=0x%08lx %s\n",
           (unsigned long)hrb, (unsigned long)pL, (unsigned long)pR, ok3 ? "PASS" : "FAIL");
    passed += ok3 ? 1 : 0;

    /* Test 4: Overlapping self-copy (forward shift) */
    RECT rA = { 0, 0, 32, 32 }, rB = { 16, 16, 48, 48 };
    fill_rect(dst, NULL, 0x00000000);
    fill_rect(dst, &rA, 0x0012AA55);
    hrb = dst->Blt(&rB, dst, &rA, DDBLT_WAIT, NULL);
    DWORD pC = 0, pD = 0;
    bool ok4 = SUCCEEDED(hrb) && lock_px(dst, 20, 20, &pC) && lock_px(dst, 44, 44, &pD) &&
               ((pC & 0x00FFFFFF) == 0x0012AA55) && ((pD & 0x00FFFFFF) == 0x0012AA55);
    printf("DDTest4(OverlapCopy): hr=0x%08lx c=0x%08lx d=0x%08lx %s\n",
           (unsigned long)hrb, (unsigned long)pC, (unsigned long)pD, ok4 ? "PASS" : "FAIL");
    passed += ok4 ? 1 : 0;

    /* Native XPDM only guarantees SRCCOPY through DDBLT_ROP.  WHITENESS
     * and SRCINVERT are independently checked; unsupported legacy ROPs
     * are not counted as pass or as failures of required operations. */
    DDBLTFX fx;
    memset(&fx, 0, sizeof(fx)); fx.dwSize = sizeof(fx); fx.dwROP = WHITENESS;
    hrb = dst->Blt(NULL, NULL, NULL, DDBLT_ROP | DDBLT_WAIT, &fx);
    DWORD pW = 0, pI = 0, pS = 0;
    bool ok5 = SUCCEEDED(hrb) && lock_px(dst,5,5,&pW) && ((pW & 0x00FFFFFF) == 0x00FFFFFF);
    printf("DDTest5(WHITENESS): hr=0x%08lx got=0x%08lx %s\n",(unsigned long)hrb,(unsigned long)pW,ok5?"PASS":"FAIL");
    passed += ok5 ? 1 : 0;
    fill_rect(src, NULL, 0x000F0F0F);
    memset(&fx, 0, sizeof(fx)); fx.dwSize = sizeof(fx); fx.dwROP = SRCCOPY;
    hrb = dst->Blt(NULL, src, NULL, DDBLT_ROP | DDBLT_WAIT, &fx);
    bool ok6 = SUCCEEDED(hrb) && lock_px(dst,5,5,&pS) && ((pS & 0x00FFFFFF) == 0x000F0F0F);
    printf("DDTest6(SRCCOPY): hr=0x%08lx got=0x%08lx %s\n",(unsigned long)hrb,(unsigned long)pS,ok6?"PASS":"FAIL");
    passed += ok6 ? 1 : 0;
    fill_rect(dst, NULL, 0x00FFFFFF);
    memset(&fx, 0, sizeof(fx)); fx.dwSize = sizeof(fx); fx.dwROP = SRCINVERT;
    HRESULT hri = dst->Blt(NULL, src, NULL, DDBLT_ROP | DDBLT_WAIT, &fx);
    bool optional = !(caps.dwRops[3] & 0x40UL);
    bool okI = SUCCEEDED(hri) && lock_px(dst,5,5,&pI) && ((pI & 0x00FFFFFF)==0x00F0F0F0);
    if(optional && hri==DDERR_NORASTEROPHW) printf("DDOptional(SRCINVERT): hr=0x%08lx SKIP (not advertised)\n",(unsigned long)hri);
    else { ++total; passed += okI ? 1 : 0; printf("DDOptional(SRCINVERT): hr=0x%08lx got=0x%08lx %s\n",(unsigned long)hri,(unsigned long)pI,okI?"PASS":"FAIL"); }

    DWORD scan = 0;
    HRESULT hs = dd->GetScanLine(&scan);
    printf("GetScanLine hr=0x%08lx scan=%lu\n", (unsigned long)hs, (unsigned long)scan);
    src->Release();
    dst->Release();
    bool flipOK=flip_chain(dd); ++total; passed+=flipOK?1:0;
    printf("DDTest7(FlipChain): %s\n",flipOK?"PASS":"FAIL");
    printf("SUMMARY_DD: %d/%d PASS\n", passed, total);
    dd->Release();
    return passed == total ? 0 : 1;
}
