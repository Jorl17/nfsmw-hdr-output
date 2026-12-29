/* Tests the rear-view mirror: how it is found, and that it is shown like the rest of the world. Argument: the game's
 * folder, for its colour filter. It uses a hidden window and does not start the game. */
#include "mw_hdr.cpp"
#include <string>

static int failures = 0;
static void check(bool ok, const char *what) {
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}
static bool close_to(float x, float y, float part = 0.03f) { return std::fabs(x - y) <= part * std::max(std::fabs(x), std::fabs(y)) + 0.005f; }

const UINT W = 640, H = 360, N = 256; // the picture, and the mirror's target
static IDirect3DDevice9 *dev;
struct Vertex { float x, y, z; DWORD colour; float uv[4]; }; // the layout of the game's HUD vertices
const Vertex kFan[4] = {{0.4f, 0.9f, 1, ~0u, {1, 0}}, {-0.4f, 0.9f, 1, ~0u, {0, 0}}, {-0.4f, 0.6f, 1, ~0u, {0, 1}}, {0.4f, 0.6f, 1, ~0u, {1, 1}}};

struct Colour { float r, g, b; };
static bool same(Colour a, Colour b) { return close_to(a.r, b.r) && close_to(a.g, b.g) && close_to(a.b, b.b); }
static void print(const char *name, Colour c) { std::printf("      %-34s %.3f %.3f %.3f\n", name, c.r, c.g, c.b); }
const Colour kGrey = {0.30f, 0.34f, 0.40f}, kSky = {0.72f, 0.80f, 0.88f}, kSun = {2.4f, 2.1f, 1.7f};

/* The light at a place of the view, from 0 to 1. The world and the mirror have the same three large areas next to each
 * other. The bottom of the world also has a ramp, for the curve that the HDR output fits. */
static Colour light_at(float u, float v, bool with_ramp) {
    if (with_ramp && v > 0.6f) return {u * 0.9f, u * 0.85f, u * 0.8f};
    return u < 1 / 3.0f ? kGrey : u < 2 / 3.0f ? kSky : kSun;
}
static unsigned short to_half(float v) {
    if (v <= 0) return 0;
    int e;
    const float m = std::frexp(v, &e); // 0.5 to 1
    return (unsigned short)((e + 14) << 10 | (int)((m * 2 - 1) * 1024));
}
template <class F> static IDirect3DTexture9 *texture_of(UINT width, UINT height, F colour) {
    IDirect3DTexture9 *memory, *texture;
    dev->CreateTexture(width, height, 1, 0, D3DFMT_A16B16G16R16F, D3DPOOL_SYSTEMMEM, &memory, nullptr);
    dev->CreateTexture(width, height, 1, 0, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &texture, nullptr);
    D3DLOCKED_RECT r;
    memory->LockRect(0, &r, nullptr, 0);
    for (UINT y = 0; y < height; y++)
        for (UINT x = 0; x < width; x++) {
            float alpha = 1;
            const Colour c = colour(x, y, alpha);
            const unsigned short texel[4] = {to_half(c.r), to_half(c.g), to_half(c.b), to_half(alpha)};
            std::memcpy((char *)r.pBits + y * r.Pitch + x * 8, texel, 8);
        }
    memory->UnlockRect(0);
    dev->UpdateTexture(memory, texture);
    memory->Release();
    return texture;
}
/* Fills a target with a texture. */
static void fill(IDirect3DSurface9 *target, IDirect3DTexture9 *texture, IDirect3DPixelShader9 *plain) {
    D3DSURFACE_DESC d;
    target->GetDesc(&d);
    const float right = d.Width - 0.5f, bottom = d.Height - 0.5f;
    const struct { float x, y, z, w, u, v; } q[4] = {{-.5f, -.5f, 0, 1, 0, 0}, {right, -.5f, 0, 1, 1, 0}, {-.5f, bottom, 0, 1, 0, 1}, {right, bottom, 0, 1, 1, 1}};
    dev->SetDepthStencilSurface(nullptr);
    dev->SetRenderTarget(0, target);
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    dev->SetTexture(0, texture);
    dev->SetPixelShader(plain);
    dev->SetVertexShader(nullptr);
    dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);
    dev->BeginScene();
    dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof q[0]);
    dev->EndScene();
}
/* The state in which the game draws the mirror. */
static void set_hud_state(IDirect3DBaseTexture9 *texture) {
    dev->SetRenderTarget(0, mw::g_frame16);
    dev->SetTexture(0, texture);
    dev->SetPixelShader(nullptr);
    dev->SetVertexShader(nullptr);
    dev->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX2);
    dev->SetRenderState(D3DRS_LIGHTING, FALSE);
    dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xf);
}

static void test_resolution() {
    using mirror_resolution::size_for;
    check(size_for(2160, 0) == 1170 && size_for(1080, 0) == 585, "the resolution follows the size on the screen");
    check(size_for(240, 0) == 256, "the resolution is never lower than in the original game by itself");
    check(size_for(2160, 256) == 256 && size_for(1080, 2048) == 2048, "the resolution can be set");
    check(size_for(1080, 1) == 64 && size_for(1080, 100000) == 4096, "the setting has limits");
}

static void test_finding() {
    IDirect3DTexture9 *mirror_texture, *other;
    dev->CreateTexture(256, 256, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &mirror_texture, nullptr);
    dev->CreateTexture(256, 256, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &other, nullptr);
    set_hud_state(other);
    check(!mirror::is_mirror(dev, mirror_texture, D3DPT_TRIANGLEFAN, 2), "another texture is not the mirror");
    set_hud_state(mirror_texture);
    check(mirror::is_mirror(dev, mirror_texture, D3DPT_TRIANGLEFAN, 2), "the mirror is found");
    const mirror::Area a = mirror::area_of(kFan, sizeof kFan[0], W, H);
    auto near_to = [](float x, float y) { return std::fabs(x - y) < 0.01f; };
    check(near_to(a.left, 0.3f) && near_to(a.top, 0.05f) && near_to(a.right, 0.7f) && near_to(a.bottom, 0.2f), "its area is right");
    dev->SetTexture(0, nullptr);
    mirror_texture->Release();
    other->Release();
}

/* The colour filter from the resources of speed.exe, with settings like those of the game in the sun. */
static bool load_filter(const std::string &game, mirror_picture::Filter &filter) {
    const DWORD kShaderAt = 5696; // in IDI_VISUALTREATMENT_FX
    HMODULE exe = LoadLibraryExA((game + "\\speed.exe").c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE);
    HRSRC found = exe ? FindResourceA(exe, "IDI_VISUALTREATMENT_FX", MAKEINTRESOURCEA(10)) : nullptr;
    if (!found || SizeofResource(exe, found) <= kShaderAt) return false;
    const char *code = (const char *)LockResource(LoadResource(exe, found)) + kShaderAt;
    if (FAILED(dev->CreatePixelShader((const DWORD *)code, &filter.shader))) return false;
    const float constants[7][4] = {{0.2126f, 0.7152f, 0.0722f}, {0.9f, 0.1f}, {0.6f}, {1}, {0.2f}, {1.0f, 0.75f, 0.3f}, {0.6f, 0.4f}};
    std::memcpy(filter.constants, constants, sizeof constants);
    filter.curves = texture_of(64, 1, [](UINT x, UINT, float &) {
        const float v = (x + 0.5f) / 64;
        return Colour{v * v * (3 - 2 * v), v * v, 0};
    });
    return true;
}

static image_file::Image show(int mode, const mirror::Area &area) {
    Source &s = g_out.source;
    dev->StretchRect(mw::g_frame16, nullptr, s.shared9_surface, nullptr, D3DTEXF_NONE);
    s.done9->Issue(D3DISSUE_END);
    while (s.done9->GetData(nullptr, 0, D3DGETDATA_FLUSH) == S_FALSE) {}
    for (int i = 0; i < 12; i++) {
        g_out.last_fit_time.QuadPart = 0;
        draw_output(s, mode == MODE_SCENE ? g_scene.open() : nullptr, mode == MODE_SCENE ? g_before_text.open() : nullptr, area, mode);
    }
    return capture::read_output();
}
static Colour pixel(const image_file::Image &image, float u, float v) {
    const float *p = image.at((unsigned)(u * image.width), (unsigned)(v * image.height));
    return {p[0], p[1], p[2]};
}

/* The world and the mirror have the same light, so the same areas must look the same on the screen. */
static void test_look(const mirror_picture::Filter &filter) {
    mirror_picture::Picture world;
    check(world.create(dev, W) && mirror::g_picture.create(dev, N), "the 16-bit targets are created");
    IDirect3DPixelShader9 *plain = world.plain_shader();
    IDirect3DTexture9 *world_light = texture_of(W, W, [](UINT x, UINT y, float &) { return light_at((x + .5f) / W, (y + .5f) / W, true); });
    /* The view in the mirror has a transparent corner. */
    IDirect3DTexture9 *mirror_light = texture_of(N, N, [](UINT x, UINT y, float &alpha) {
        if (x < N / 8 && y < N / 4) alpha = 0;
        return light_at((x + .5f) / N, (y + .5f) / N, false);
    });
    fill(world.target(), world_light, plain);
    fill(mirror::g_picture.target(), mirror_light, plain);
    {
        mirror_picture::SavedState state(dev, world.state());
        dev->BeginScene();
        check(world.make(dev, W, H, &filter), "the world goes through the colour filter");
        dev->EndScene();
    }
    /* The frame at the bloom, and after the colour filter. */
    fill(mw::g_frame16, world.light(), plain);
    g_scene_copied_before_bloom = g_scene.take(dev);
    fill(mw::g_frame16, world.shown(), plain);
    text_start::g_copied = g_before_text.take(dev);
    const image_file::Image without = show(MODE_SCENE, {});

    mirror::g_filter = filter;
    mirror::g_filter_known = true;
    set_hud_state(nullptr);
    dev->BeginScene();
    const bool drawn = mirror::draw(dev, kFan, sizeof kFan[0]);
    DWORD blend = 0, colour_write = 0;
    IDirect3DSurface9 *target = nullptr;
    IDirect3DPixelShader9 *shader = nullptr;
    dev->GetRenderState(D3DRS_ALPHABLENDENABLE, &blend);
    dev->GetRenderState(D3DRS_COLORWRITEENABLE, &colour_write);
    dev->GetRenderTarget(0, &target);
    dev->GetPixelShader(&shader);
    dev->EndScene();
    check(drawn, "the mirror is drawn");
    check(blend && colour_write == 0xf && target == mw::g_frame16 && !shader, "the state of the game is put back");
    const mirror::Area area = mirror::take_area();
    const image_file::Image real = show(MODE_SCENE, area), off = show(MODE_OFF, area);

    const struct { const char *name; float u; } areas[] = {{"road", 1 / 4.0f}, {"sky", 1 / 2.0f}, {"sun", 5 / 6.0f}};
    for (const auto &a : areas) {
        const float mirror_u = area.left + a.u * (area.right - area.left), mirror_v = (area.top + area.bottom) / 2, world_v = 0.4f;
        const Colour in_world = pixel(real, a.u, world_v), in_mirror = pixel(real, mirror_u, mirror_v);
        const Colour world_off = pixel(off, a.u, world_v), mirror_off = pixel(off, mirror_u, mirror_v);
        std::printf("      %s\n", a.name);
        print("  world, real HDR", in_world), print("  mirror, real HDR", in_mirror);
        print("  world, HDR off", world_off), print("  mirror, HDR off", mirror_off);
        check(same(in_world, in_mirror) && same(world_off, mirror_off), "the mirror looks like the world");
        check(same(in_world, pixel(without, a.u, world_v)), "the mirror does not change the world");
    }
    const float white = g_paper_nits / 80;
    check(pixel(real, area.left + 5 / 6.0f * (area.right - area.left), 0.12f).r > white * 1.5f, "the sun in the mirror is much brighter than white");
    check(same(pixel(real, area.left + 0.03f, 0.07f), pixel(without, area.left + 0.03f, 0.07f)), "the world is visible through a transparent corner");

    world.release();
    world_light->Release();
    mirror_light->Release();
}

/* The mirror's target has several rows for each row of pixels on the screen. */
static void test_fine_rows() {
    IDirect3DTexture9 *rows = texture_of(N, N, [](UINT, UINT y, float &) { return y % 2 ? Colour{0, 0, 0} : Colour{0.8f, 0.8f, 0.8f}; });
    fill(mirror::g_picture.target(), rows, mirror::g_picture.plain_shader());
    {
        mirror_picture::SavedState state(dev, mirror::g_picture.state());
        dev->BeginScene();
        mirror::g_picture.make(dev, N, 70, nullptr);
        dev->EndScene();
    }
    float lowest = 9, highest = 0;
    const image_file::Image light = read_pixels(dev, mirror::g_picture.light_surface());
    for (unsigned y = 0; y < light.height; y++) lowest = std::min(lowest, light.at(N / 2, y)[0]), highest = std::max(highest, light.at(N / 2, y)[0]);
    std::printf("      rows of 0 and 0.8 become %.3f to %.3f, in %u rows\n", lowest, highest, light.height);
    check(lowest > 0.32f && highest < 0.48f, "fine rows are averaged, so they do not flicker");
    rows->Release();
}

static void test_files() {
    image_file::Image image = image_file::make(3, 2);
    image.at(2, 1)[0] = 2.5f;
    check(image_file::write_bmp("test_mirror.bmp", image, 1, true) && image_file::write_pfm("test_mirror.pfm", image), "pictures are saved");
    unsigned char bmp[54 + 24] = {};
    float pfm[18] = {};
    char head[16] = {};
    FILE *f = std::fopen("test_mirror.bmp", "rb");
    const size_t bmp_size = std::fread(bmp, 1, sizeof bmp, f);
    std::fclose(f);
    f = std::fopen("test_mirror.pfm", "rb");
    std::fread(head, 1, 12, f);
    const size_t pfm_size = std::fread(pfm, sizeof(float), 18, f);
    std::fclose(f);
    std::remove("test_mirror.bmp");
    std::remove("test_mirror.pfm");
    check(bmp_size == sizeof bmp && bmp[54 + 2 * 3 + 2] == 255 && bmp[54] == 0, "the .bmp has the pixel in the right place, cut at white");
    check(std::strcmp(head, "PF\n3 2\n-1.0\n") == 0 && pfm_size == 18 && pfm[2 * 3] == 2.5f, "the .pfm has the exact value");
}

int main(int argc, char **argv) {
    if (argc < 2) return std::printf("usage: test_mirror <game folder>\n"), 2;
    std::snprintf(g_log, sizeof g_log, "test_mirror.log");
    HWND window = CreateWindowA("STATIC", "", WS_POPUP, 0, 0, W, H, nullptr, nullptr, nullptr, nullptr);
    D3DPRESENT_PARAMETERS pp = {};
    pp.Windowed = TRUE, pp.SwapEffect = D3DSWAPEFFECT_DISCARD, pp.hDeviceWindow = window, pp.BackBufferWidth = pp.BackBufferHeight = 16;
    /* What create9_hook keeps in the game, for the search of the field that turns texture sharing on. */
    IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
    g_create9 = Direct3DCreate9;
    g_create_device = (CreateDeviceFn)(*(void ***)d3d)[VT_CREATE_DEVICE];
    if (FAILED(d3d->CreateDevice(0, D3DDEVTYPE_HAL, window, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev))) return std::printf("no device\n"), 2;
    dev->CreateRenderTarget(W, H, D3DFMT_A16B16G16R16F, D3DMULTISAMPLE_4_SAMPLES, 0, FALSE, &mw::g_frame16, nullptr);
    mw::g_frame_on = true;
    g_out.window = window;
    g_out.source.dev9 = dev;
    g_settings.paper_white_nits = 280, g_settings.peak_nits = 1000;
    test_resolution();
    test_finding();
    test_files();
    if (!ensure_size(g_out.source, W, H)) return std::printf("no HDR output; see test_mirror.log\n"), 2;
    mirror_picture::Filter filter;
    if (!load_filter(argv[1], filter)) return std::printf("the colour filter was not found in speed.exe\n"), 2;
    check(shader_code::hash_of(filter.shader) == mirror_picture::kFilterHash, "the colour filter of the game is recognised");
    test_look(filter);
    test_fine_rows();
    std::printf("%d failures\n", failures);
    return failures != 0;
}
