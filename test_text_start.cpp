/* Tests how text_start in mw_hdr.cpp finds the end of the world in a frame, on a Direct3D 9 device of its own. It does
 * not start the game. */
#include "mw_hdr.cpp"
#include <vector>

static IDirect3DDevice9 *dev;
static int failures = 0;
static void check(bool ok, const char *what) {
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}
struct Vertex { float x, y, z, w; DWORD colour; float u, v; };
static void rectangle(float x0, float y0, float x1, float y1, DWORD colour, IDirect3DTexture9 *texture, bool blend) {
    dev->SetTexture(0, texture);
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, blend);
    dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, texture ? D3DTOP_SELECTARG1 : D3DTOP_SELECTARG2);
    dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
    Vertex q[4] = {{x0 - .5f, y0 - .5f, 0, 1, colour, 0, 0}, {x1 - .5f, y0 - .5f, 0, 1, colour, 1, 0}, {x0 - .5f, y1 - .5f, 0, 1, colour, 0, 1}, {x1 - .5f, y1 - .5f, 0, 1, colour, 1, 1}};
    dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof q[0]);
    text_start::after_draw_up(dev, 2);
}
static std::vector<DWORD> pixels(IDirect3DSurface9 *surface, UINT w, UINT h) {
    IDirect3DSurface9 *target, *copy;
    dev->CreateRenderTarget(w, h, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &target, nullptr);
    dev->CreateOffscreenPlainSurface(w, h, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &copy, nullptr);
    std::vector<DWORD> out;
    D3DLOCKED_RECT r;
    if (SUCCEEDED(dev->StretchRect(surface, nullptr, target, nullptr, D3DTEXF_NONE)) && SUCCEEDED(dev->GetRenderTargetData(target, copy)) &&
        SUCCEEDED(copy->LockRect(&r, nullptr, D3DLOCK_READONLY)))
        for (UINT y = 0; y < h; y++)
            for (UINT x = 0; x < w; x++) out.push_back(((DWORD *)((char *)r.pBits + y * r.Pitch))[x] & 0xffffff);
    copy->Release();
    target->Release();
    return out;
}

int main() {
    const UINT W = 640, H = 360;
    HWND window = CreateWindowA("STATIC", "", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, nullptr, nullptr);
    D3DPRESENT_PARAMETERS pp = {};
    pp.Windowed = TRUE, pp.SwapEffect = D3DSWAPEFFECT_DISCARD, pp.hDeviceWindow = window, pp.BackBufferWidth = pp.BackBufferHeight = 16;
    /* What create9_hook keeps in the game, for the search of the field that turns texture sharing on. */
    IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
    g_create9 = Direct3DCreate9;
    g_create_device = (CreateDeviceFn)(*(void ***)d3d)[VT_CREATE_DEVICE];
    if (FAILED(d3d->CreateDevice(0, D3DDEVTYPE_HAL, window, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev))) return std::printf("no device\n"), 2;
    std::snprintf(g_log, sizeof g_log, "test_text_start.log");
    dev->CreateRenderTarget(W, H, D3DFMT_A16B16G16R16F, D3DMULTISAMPLE_4_SAMPLES, 0, FALSE, &mw::g_frame16, nullptr);
    mw::g_frame_on = true;
    g_settings.enabled = true, g_settings.mode = MODE_SCENE, g_settings.scene_colour = true;
    IDirect3DTexture9 *picture, *small_one;
    dev->CreateTexture(W, H, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &picture, nullptr);
    dev->CreateTexture(64, 64, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &small_one, nullptr);
    D3DLOCKED_RECT r;
    picture->LockRect(0, &r, nullptr, 0);
    for (UINT y = 0; y < H; y++)
        for (UINT x = 0; x < W; x++) ((DWORD *)((char *)r.pBits + y * r.Pitch))[x] = 0xff000000 | ((x * 7) & 255) << 16 | ((y * 5) & 255) << 8 | ((x + y) & 255);
    picture->UnlockRect(0);

    dev->SetRenderTarget(0, mw::g_frame16);
    dev->BeginScene();
    rectangle(0, 0, W, H, 0xff808080, small_one, false);
    check(!text_start::g_copied, "a rectangle with a small texture does not count");
    rectangle(0, 0, W, H, 0xff808080, picture, true);
    check(!text_start::g_copied, "a blended rectangle does not count");
    rectangle(0, 0, W, H, 0xff808080, picture, false);
    check(text_start::g_copied, "the end of the world is found, and copied");
    rectangle(100, 100, 200, 140, 0xffffffff, nullptr, true);
    rectangle(300, 100, 400, 140, 0x40ffffff, nullptr, true);
    dev->EndScene();
    if (!text_start::g_copied) return std::printf("%d failures; see test_text_start.log\n", failures), 1;
    std::vector<DWORD> before = pixels(g_before_text.shared9_surface, W, H), after = pixels(mw::g_frame16, W, H);
    int outside = 0, inside = 0;
    for (UINT y = 0; y < H; y++)
        for (UINT x = 0; x < W; x++) {
            const bool text = y >= 100 && y < 140 && ((x >= 100 && x < 200) || (x >= 300 && x < 400));
            const bool changed = before[y * W + x] != after[y * W + x];
            text ? inside += changed : outside += changed;
        }
    std::printf("      changed pixels: %d of 8000 in the text, %d outside it\n", inside, outside);
    check(before.size() == W * H && outside == 0, "the picture outside the text is the same in both copies");
    check(inside > 7900, "the text is different");
    text_start::g_copied = false;
    g_settings.scene_colour = false;
    dev->BeginScene();
    rectangle(0, 0, W, H, 0xff808080, picture, false);
    dev->EndScene();
    check(!text_start::g_copied, "no copy with the colour from the picture");
    std::printf("%d failures\n", failures);
    return failures != 0;
}
