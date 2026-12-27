/* Tests rain_spray.h with the shaders and images of the installed game. Argument: the game's folder. It draws into small
 * off-screen targets and does not start the game. */
#include "rain_spray.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

static IDirect3DDevice9 *dev;
static int failures = 0;
static void check(bool ok, const char *what) {
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}
static void need(HRESULT hr, const char *what) {
    if (SUCCEEDED(hr)) return;
    std::printf("%s failed: 0x%08lX\n", what, (unsigned long)hr);
    std::exit(2);
}
static std::vector<char> read(const std::string &path, long offset, size_t size) {
    std::vector<char> data(size);
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f || std::fseek(f, offset, SEEK_SET) || std::fread(data.data(), 1, size, f) != size) std::printf("cannot read %s\n", path.c_str()), std::exit(2);
    std::fclose(f);
    return data;
}
static IDirect3DTexture9 *image(const std::vector<char> &data, UINT size) {
    IDirect3DTexture9 *t;
    need(dev->CreateTexture(size, size, 1, 0, D3DFMT_DXT3, D3DPOOL_MANAGED, &t, nullptr), "CreateTexture");
    D3DLOCKED_RECT r;
    need(t->LockRect(0, &r, nullptr, 0), "LockRect");
    for (UINT y = 0; y < size / 4; y++) std::memcpy((char *)r.pBits + y * r.Pitch, &data[y * size * 4], size * 4);
    t->UnlockRect(0);
    return t;
}
static float from_half(unsigned short h) {
    int e = (h >> 10) & 31, m = h & 1023;
    float v = e ? std::ldexp(1024.0f + m, e - 25) : std::ldexp((float)m, -24);
    return h & 0x8000 ? -v : v;
}
struct Vertex { float x, y, z, w; DWORD colour; float u, v, shadow[4]; };
const UINT N = 64;
/* Draws `layers` sheets of the image over a grey road, and returns the pixels as floats. */
static std::vector<float> draw(D3DFORMAT format, IDirect3DPixelShader9 *ps, IDirect3DTexture9 *t, bool on, float brightness, int layers, DWORD colour) {
    IDirect3DSurface9 *target, *copy;
    need(dev->CreateRenderTarget(N, N, format, D3DMULTISAMPLE_NONE, 0, FALSE, &target, nullptr), "CreateRenderTarget");
    need(dev->CreateOffscreenPlainSurface(N, N, format, D3DPOOL_SYSTEMMEM, &copy, nullptr), "CreateOffscreenPlainSurface");
    dev->SetRenderTarget(0, target);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff404040, 1, 0);
    dev->BeginScene();
    dev->SetPixelShader(ps);
    dev->SetTexture(0, t);
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX2 | D3DFVF_TEXCOORDSIZE4(1));
    float a = -0.5f, b = N - 0.5f;
    Vertex q[4] = {{a, a, 0, 1, colour, 0, 0, {0, 0, .5f, 1}}, {b, a, 0, 1, colour, 1, 0, {1, 0, .5f, 1}}, {a, b, 0, 1, colour, 0, 1, {0, 1, .5f, 1}}, {b, b, 0, 1, colour, 1, 1, {1, 1, .5f, 1}}};
    for (int i = 0; i < layers; i++) {
        rain_spray::Draw limit(dev, on, brightness);
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof q[0]);
    }
    dev->EndScene();
    need(dev->GetRenderTargetData(target, copy), "GetRenderTargetData");
    D3DLOCKED_RECT r;
    need(copy->LockRect(&r, nullptr, D3DLOCK_READONLY), "LockRect");
    std::vector<float> out;
    for (UINT y = 0; y < N; y++)
        for (UINT x = 0; x < N; x++)
            for (int c = 0; c < 3; c++)
                out.push_back(format == D3DFMT_A8R8G8B8 ? ((unsigned char *)r.pBits)[y * r.Pitch + x * 4 + 2 - c] / 255.0f
                                                        : from_half(((unsigned short *)((char *)r.pBits + y * r.Pitch))[x * 4 + c]));
    copy->UnlockRect();
    copy->Release();
    target->Release();
    return out;
}
static float top(const std::vector<float> &v) { float m = 0; for (float x : v) m = std::max(m, x); return m; }
static float difference(const std::vector<float> &a, const std::vector<float> &b) {
    float m = 0;
    for (size_t i = 0; i < a.size(); i++) m = std::max(m, std::fabs(a[i] - b[i]));
    return m;
}

int main(int argc, char **argv) {
    if (argc < 2) return std::printf("usage: test_rain_spray <game folder>\n"), 2;
    std::string game = argv[1];
    HWND window = CreateWindowA("STATIC", "", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, nullptr, nullptr);
    D3DPRESENT_PARAMETERS pp = {};
    pp.Windowed = TRUE, pp.SwapEffect = D3DSWAPEFFECT_DISCARD, pp.hDeviceWindow = window, pp.BackBufferWidth = pp.BackBufferHeight = 16;
    need(Direct3DCreate9(D3D_SDK_VERSION)->CreateDevice(0, D3DDEVTYPE_HAL, window, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev), "CreateDevice");
    const long shaders[3] = {0x56b1d4, 0x56a858, 0x569e98};
    const char *names[3] = {"plain", "shadow", "shadow compared"};
    IDirect3DPixelShader9 *ps[3];
    for (int i = 0; i < 3; i++) need(dev->CreatePixelShader((DWORD *)read(game + "/speed.exe", shaders[i], 4096).data(), &ps[i]), "CreatePixelShader");
    auto effects = [&](long offset, size_t size) { return read(game + "/GLOBAL/InGameB.bun", 0x1f80 + offset, size); };
    IDirect3DTexture9 *splash = image(effects(0x27c80, 4096), 64), *mist = image(effects(0x3800, 1024), 32), *smoke3 = image(effects(0xd380, 1024), 32);
    std::vector<char> grey(1024, (char)0x80);
    IDirect3DTexture9 *shadow = image(grey, 32);
    dev->SetTexture(1, shadow);
    const DWORD colour = 0xffe7f4f6;
    const D3DFORMAT F16 = D3DFMT_A16B16G16R16F, F8 = D3DFMT_A8R8G8B8;

    auto mist_dry = draw(F16, ps[0], mist, false, .5f, 8, colour);
    check(difference(mist_dry, draw(F16, ps[0], mist, true, .5f, 8, colour)) == 0, "dry road: mist and tyre smoke unchanged");
    for (int i = 0; i < 3; i++) {
        auto game16 = draw(F16, ps[i], splash, false, 1, 12, colour), game8 = draw(F8, ps[i], splash, false, 1, 12, colour);
        auto ours = draw(F16, ps[i], splash, true, 1, 12, colour), half = draw(F16, ps[i], splash, true, .5f, 12, colour);
        std::printf("      %s: brightest splash pixel, 8-bit game %.2f, 16-bit now %.2f, limited to 1 %.2f, to 0.5 %.2f\n", names[i], top(game8), top(game16), top(ours), top(half));
        check(rain_spray::g_state.limited[i + 1] != nullptr, "our shader is used");
        /* The plain shader is ps_1_1, which graphics cards may cut at 1 on every target. */
        if (i > 0) check(top(game16) > top(game8) * 1.1f, "the fault is there without the fix");
        check(difference(ours, game8) < 0.03f, "brightness 1 looks like the 8-bit game");
        check(top(half) <= 0.51f, "brightness 0.5 stays at or below 0.5");
    }
    auto mist_wet = draw(F16, ps[0], mist, true, .5f, 40, colour);
    std::printf("      brightest mist pixel: now %.2f, limited %.2f\n", top(draw(F16, ps[0], mist, false, .5f, 40, colour)), top(mist_wet));
    check(top(mist_wet) <= 0.51f, "wet road: mist limited");
    check(difference(draw(F16, ps[0], smoke3, false, .5f, 8, colour), draw(F16, ps[0], smoke3, true, .5f, 8, colour)) == 0, "another effect image unchanged");
    float before[4] = {1, 2, 3, 4}, after[4];
    dev->SetPixelShaderConstantF(31, before, 1);
    draw(F16, ps[0], splash, true, .5f, 1, colour);
    IDirect3DPixelShader9 *now = nullptr;
    dev->GetPixelShader(&now);
    dev->GetPixelShaderConstantF(31, after, 1);
    check(now == ps[0] && !std::memcmp(before, after, sizeof before), "the game's shader and constant are put back");
    rain_spray::g_state.last_splash -= rain_spray::kRainMemoryMs + 1;
    check(difference(mist_dry, draw(F16, ps[0], mist, true, .5f, 8, colour)) == 0, "mist unchanged again after the rain");
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);
    dev->SetPixelShader(ps[0]);
    dev->SetTexture(0, smoke3);
    QueryPerformanceCounter(&t0);
    for (int i = 0; i < 100000; i++) rain_spray::Draw limit(dev, true, .5f);
    QueryPerformanceCounter(&t1);
    std::printf("      cost of the check: %.3f microseconds per blended particle draw\n", (t1.QuadPart - t0.QuadPart) * 1e6 / f.QuadPart / 100000);
    std::printf("%d failures\n", failures);
    return failures != 0;
}
