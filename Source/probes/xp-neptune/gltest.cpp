// SPDX-License-Identifier: MIT
// Regression test suite for xpopengl32.dll (OpenGL 1.1-1.5 -> Neptune d3d9.dll).
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <gl/gl.h>
#include <stdio.h>
#include <string.h>

#ifndef GL_BGR_EXT
#define GL_BGR_EXT 0x80E0
#endif
#ifndef GL_ARRAY_BUFFER_ARB
#define GL_ARRAY_BUFFER_ARB 0x8892
#define GL_STATIC_DRAW_ARB  0x88E4
#endif

typedef void (APIENTRY *PFN_glGenBuffersARB)(GLsizei, GLuint *);
typedef void (APIENTRY *PFN_glBindBufferARB)(GLenum, GLuint);
typedef void (APIENTRY *PFN_glBufferDataARB)(GLenum, int, const void *, GLenum);
typedef void (APIENTRY *PFN_glDeleteBuffersARB)(GLsizei, const GLuint *);

static bool near_c(int a, int b, int tol) { int d = a - b; return (d < 0 ? -d : d) <= tol; }

int main() {
    HMODULE hGL = LoadLibraryA("opengl32.dll");
    if (!hGL) { printf("FAIL: LoadLibrary(opengl32.dll)\n"); return 1; }
    char modPath[MAX_PATH] = { 0 };
    GetModuleFileNameA(hGL, modPath, MAX_PATH);
    printf("Loaded opengl32.dll: %s\n", modPath);

    WNDCLASSA wc; memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "XpGLTestWnd";
    RegisterClassA(&wc);
    HWND hwnd = CreateWindowA("XpGLTestWnd", "GLTest", WS_POPUP, 0, 0, 256, 256, NULL, NULL, wc.hInstance, NULL);
    HDC hdc = GetDC(hwnd);

    PIXELFORMATDESCRIPTOR pfd; memset(&pfd, 0, sizeof(pfd));
    pfd.nSize = sizeof(pfd); pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA; pfd.cColorBits = 32; pfd.cDepthBits = 24;
    int pf = ChoosePixelFormat(hdc, &pfd);
    SetPixelFormat(hdc, pf, &pfd);
    HGLRC rc = wglCreateContext(hdc);
    if (!rc || !wglMakeCurrent(hdc, rc)) { printf("FAIL: wglCreateContext/MakeCurrent\n"); return 1; }

    printf("GL_VENDOR: %s\nGL_RENDERER: %s\nGL_VERSION: %s\n",
           glGetString(GL_VENDOR), glGetString(GL_RENDERER), glGetString(GL_VERSION));

    int pass = 0, total = 4;
    BYTE px[4];

    /* Test 1: Clear + Immediate mode quad */
    glViewport(0, 0, 256, 256);
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(-1, 1, -1, 1, -1, 1);
    glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glDisable(GL_DEPTH_TEST); glDisable(GL_LIGHTING); glDisable(GL_TEXTURE_2D);
    glClearColor(0.0f, 0.0f, 0.5f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_QUADS);
    glColor3f(1.0f, 0.0f, 0.0f);
    glVertex2f(-0.5f, -0.5f); glVertex2f(0.5f, -0.5f); glVertex2f(0.5f, 0.5f); glVertex2f(-0.5f, 0.5f);
    glEnd();
    glReadPixels(128, 128, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    bool t1 = near_c(px[0], 255, 20) && near_c(px[1], 0, 20) && near_c(px[2], 0, 20);
    printf("Test1(GL-Clear+Quad): rgb=(%u,%u,%u) %s\n", px[0], px[1], px[2], t1 ? "PASS" : "FAIL");
    if (t1) ++pass;

    /* Test 2: Texture2D with GL_UNPACK_ALIGNMENT=1 and GL_BGR_EXT */
    BYTE bgrTex[4 * 3] = {
        0, 255, 0,   0, 255, 0,
        0, 255, 0,   0, 255, 0
    };
    GLuint tid = 0;
    glGenTextures(1, &tid);
    glBindTexture(GL_TEXTURE_2D, tid);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 2, 2, 0, GL_BGR_EXT, GL_UNSIGNED_BYTE, bgrTex);
    glEnable(GL_TEXTURE_2D);
    glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_QUADS);
    glColor3f(1.0f, 1.0f, 1.0f);
    glTexCoord2f(0, 0); glVertex2f(-0.5f, -0.5f);
    glTexCoord2f(1, 0); glVertex2f(0.5f, -0.5f);
    glTexCoord2f(1, 1); glVertex2f(0.5f, 0.5f);
    glTexCoord2f(0, 1); glVertex2f(-0.5f, 0.5f);
    glEnd();
    glReadPixels(128, 128, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    bool t2 = near_c(px[0], 0, 20) && near_c(px[1], 255, 20) && near_c(px[2], 0, 20);
    printf("Test2(GL-Tex2D+BGR+Align1): rgb=(%u,%u,%u) %s\n", px[0], px[1], px[2], t2 ? "PASS" : "FAIL");
    if (t2) ++pass;
    glDisable(GL_TEXTURE_2D);
    glDeleteTextures(1, &tid);

    /* Test 3: Display List */
    GLuint dl = glGenLists(1);
    glNewList(dl, GL_COMPILE);
    glBegin(GL_TRIANGLES);
    glColor3f(0.0f, 0.0f, 1.0f);
    glVertex2f(-0.8f, -0.8f); glVertex2f(0.8f, -0.8f); glVertex2f(0.0f, 0.8f);
    glEnd();
    glEndList();
    glClear(GL_COLOR_BUFFER_BIT);
    glCallList(dl);
    glReadPixels(128, 128, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    bool t3 = near_c(px[0], 0, 20) && near_c(px[1], 0, 20) && near_c(px[2], 255, 20);
    printf("Test3(GL-DisplayList): rgb=(%u,%u,%u) %s\n", px[0], px[1], px[2], t3 ? "PASS" : "FAIL");
    if (t3) ++pass;
    glDeleteLists(dl, 1);

    /* Test 4: VBO (GL_ARB_vertex_buffer_object) */
    PFN_glGenBuffersARB pGen = (PFN_glGenBuffersARB)wglGetProcAddress("glGenBuffersARB");
    PFN_glBindBufferARB pBind = (PFN_glBindBufferARB)wglGetProcAddress("glBindBufferARB");
    PFN_glBufferDataARB pData = (PFN_glBufferDataARB)wglGetProcAddress("glBufferDataARB");
    PFN_glDeleteBuffersARB pDel = (PFN_glDeleteBuffersARB)wglGetProcAddress("glDeleteBuffersARB");
    bool t4 = false;
    if (pGen && pBind && pData && pDel) {
        float tri[] = { -0.8f, -0.8f, 0.0f,  0.8f, -0.8f, 0.0f,  0.0f, 0.8f, 0.0f };
        GLuint vbo = 0;
        pGen(1, &vbo);
        pBind(GL_ARRAY_BUFFER_ARB, vbo);
        pData(GL_ARRAY_BUFFER_ARB, sizeof(tri), tri, GL_STATIC_DRAW_ARB);
        glClear(GL_COLOR_BUFFER_BIT);
        glColor3f(1.0f, 1.0f, 0.0f);
        glEnableClientState(GL_VERTEX_ARRAY);
        glVertexPointer(3, GL_FLOAT, 0, NULL);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glDisableClientState(GL_VERTEX_ARRAY);
        pBind(GL_ARRAY_BUFFER_ARB, 0);
        pDel(1, &vbo);
        glReadPixels(128, 128, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        t4 = near_c(px[0], 255, 20) && near_c(px[1], 255, 20) && near_c(px[2], 0, 20);
    }
    printf("Test4(GL-VBO-ARB): rgb=(%u,%u,%u) %s\n", px[0], px[1], px[2], t4 ? "PASS" : "FAIL");
    if (t4) ++pass;

    SwapBuffers(hdc);
    wglMakeCurrent(NULL, NULL);
    wglDeleteContext(rc);
    ReleaseDC(hwnd, hdc);
    DestroyWindow(hwnd);
    printf("SUMMARYGL: %d/%d PASS\n", pass, total);
    return (pass == total) ? 0 : 1;
}
