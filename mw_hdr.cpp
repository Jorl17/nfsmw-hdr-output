/* AppRecipes.HdrOutput.NFSMW.asi: HDR output for Need for Speed Most Wanted (2005), speed.exe 1.3.
 *
 * This file is a copy of our GTA San Andreas add-on (hdr.cpp in https://github.com/Jorl17/gtasa-hdr-output), changed for
 * Most Wanted. The output stage is the same: Direct3D 9 cannot show an HDR picture on Windows, so in place of the
 * game's Present we copy the finished frame into a texture shared with Direct3D 11, and Direct3D 11 draws it into an
 * HDR swap chain on the game window: 16-bit float, scRGB (linear, Rec. 709 primaries, 1.0 = 80 nits).
 *
 * The game's device is a plain Direct3D 9 device, and d3d9.dll lets it create a shared texture only when a field of
 * the device object holds a set value: in d3d9.dll's CreateTexture, the helper it calls checks
 * "cmp dword [device + offset], value" before it accepts a shared handle. We read the offset and the value from those
 * instructions, confirm on a throwaway plain device that setting the field turns sharing on, and set it on the game's
 * device only around our own CreateTexture, putting the old value back right after.
 *
 * The highlights come from the game's own lighting. Most Wanted draws the world, its post passes and the HUD into the
 * surface it keeps at 0x00982A28, which it reads from the device's 8-bit back buffer, so every value the world and car
 * shaders compute above 1 is cut at white. Right after the game read the back buffer, we put a 16-bit float target of
 * the same size and multisampling there, so the whole frame is drawn in 16-bit. Right before the bloom, the target
 * holds the world with its real highlights, and we copy it. At Present we fit the curve from that world to the
 * finished picture, as picture = c * world^p, through the midtones and the bright areas below white, and continue it
 * past white up to the peak. Below white the picture stays as the game and Fusion Fix made it.
 *
 * Settings are in AppRecipes.HdrOutput.NFSMW.ini next to this file. With Enabled = 0, or when anything fails, the game
 * shows its frames through Direct3D 9 as before, and the reason is in AppRecipes.HdrOutput.NFSMW.log. */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <d3d9.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <cstdlib>
#include <algorithm>
#include <utility>
#include "asi_settings.h"
#include "image_file.h"
#include "label_text.h"
#include "mirror_picture.h"
#include "mirror_resolution.h"
#include "rain_spray.h"

namespace {

char g_dir[MAX_PATH];
char g_log[MAX_PATH];

void log_line(const char *format, ...) {
    FILE *f = std::fopen(g_log, "a");
    if (!f) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::fprintf(f, "%04d-%02d-%02d %02d:%02d:%02d ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    va_list args;
    va_start(args, format);
    std::vfprintf(f, format, args);
    va_end(args);
    std::fputc('\n', f);
    std::fclose(f);
}

enum { MODE_STRETCH = 0, MODE_SCENE = 1, MODE_OFF = 3 }; // 2 is the shader's diagnostics

struct Settings {
    bool enabled = true;
    int mode = MODE_SCENE;
    int toggle_key = VK_F9;
    bool upgrade_scene = true;
    float paper_white_nits = 0.0f; // 0: Windows' SDR content brightness for the display
    float peak_nits = 1000.0f;     // 0: the peak brightness the display reports to Windows, which is wrong for some
    float highlight_power = 4.0f;
    bool scene_colour = true;      // highlights take their colour from the 16-bit scene, not from the clipped picture
    float saturation = 0.3f;       // 0 to 1: colours pushed away from grey, into the wider range of HDR
    float shadow_depth = 0.0f;     // 0 to 1: how much the darks below the midtones are deepened
    float stretch_mix = 0.5f;      // 0 to 1: in real mode, each pixel gets at least this part of the stretched boost
    float spray_brightness = 0.7f; // 0.1 to 1: brightness of the spray behind cars on wet roads, 1 is white
    bool sunlit_limit = true;      // sunlit surfaces, such as sidewalks, get only sunlit_boost of the highlight boost
    float sunlit_boost = 0.5f;     // 0 to 1
    int sunlit_key = VK_F5;
    int mirror_resolution = 0;     // width and height of the rear-view mirror's image, 0: its size on the screen
    bool mirror_detail = false;    // the rear-view mirror shows the scenery of the main view, not the reduced one
    int capture_frame = 0;         // test: start a capture by itself at this frame (0: only with the capture key)
    int saturation_key = VK_F10, shadow_key = VK_F11, colour_key = VK_F8, mix_key = VK_F7;
};
Settings g_settings;

/* The paper white and peak in use: from the settings, or read from Windows when they are 0. */
float g_paper_nits = 203.0f, g_peak_nits = 1000.0f;
/* What Windows reports for the display the game window is on, 0 when unknown. */
float g_windows_sdr_white = 0, g_display_peak = 0;

void apply_brightness() {
    g_paper_nits = g_settings.paper_white_nits > 0 ? g_settings.paper_white_nits : g_windows_sdr_white > 0 ? g_windows_sdr_white : 203.0f;
    g_peak_nits = g_settings.peak_nits > 0 ? g_settings.peak_nits : g_display_peak > 0 ? g_display_peak : 1000.0f;
    if (g_peak_nits < g_paper_nits) g_peak_nits = g_paper_nits;
}

float ini_float(const char *ini, const char *key, float fallback) {
    char text[64];
    GetPrivateProfileStringA("HDR", key, "", text, sizeof text, ini);
    return text[0] ? (float)std::atof(text) : fallback;
}

void read_settings() {
    char ini[MAX_PATH];
    std::snprintf(ini, sizeof ini, "%sAppRecipes.HdrOutput.NFSMW.ini", g_dir);
    g_settings.enabled = GetPrivateProfileIntA("HDR", "Enabled", 1, ini) != 0;
    g_settings.mode = (int)GetPrivateProfileIntA("HDR", "Mode", MODE_SCENE, ini);
    g_settings.toggle_key = (int)GetPrivateProfileIntA("HDR", "ToggleKey", VK_F9, ini);
    g_settings.upgrade_scene = GetPrivateProfileIntA("HDR", "UpgradeScene", 1, ini) != 0;
    g_settings.paper_white_nits = ini_float(ini, "PaperWhiteNits", g_settings.paper_white_nits);
    g_settings.peak_nits = ini_float(ini, "PeakNits", g_settings.peak_nits);
    g_settings.highlight_power = ini_float(ini, "HighlightPower", g_settings.highlight_power);
    g_settings.scene_colour = GetPrivateProfileIntA("HDR", "SceneColour", 1, ini) != 0;
    g_settings.saturation = std::clamp(ini_float(ini, "Saturation", g_settings.saturation), 0.0f, 1.0f);
    g_settings.shadow_depth = std::clamp(ini_float(ini, "ShadowDepth", g_settings.shadow_depth), 0.0f, 1.0f);
    g_settings.saturation_key = (int)GetPrivateProfileIntA("HDR", "SaturationKey", VK_F10, ini);
    g_settings.shadow_key = (int)GetPrivateProfileIntA("HDR", "ShadowKey", VK_F11, ini);
    g_settings.colour_key = (int)GetPrivateProfileIntA("HDR", "SceneColourKey", VK_F8, ini);
    g_settings.stretch_mix = std::clamp(ini_float(ini, "StretchMix", g_settings.stretch_mix), 0.0f, 1.0f);
    g_settings.spray_brightness = std::clamp(ini_float(ini, "SprayBrightness", g_settings.spray_brightness), 0.1f, 1.0f);
    g_settings.sunlit_limit = GetPrivateProfileIntA("HDR", "SunlitLimit", 1, ini) != 0;
    g_settings.sunlit_boost = std::clamp(ini_float(ini, "SunlitBoost", g_settings.sunlit_boost), 0.0f, 1.0f);
    g_settings.sunlit_key = (int)GetPrivateProfileIntA("HDR", "SunlitKey", VK_F5, ini);
    g_settings.mix_key = (int)GetPrivateProfileIntA("HDR", "StretchMixKey", VK_F7, ini);
    g_settings.mirror_resolution = (int)GetPrivateProfileIntA("HDR", "MirrorResolution", 0, ini);
    g_settings.mirror_detail = GetPrivateProfileIntA("HDR", "MirrorDetail", 0, ini) != 0;
    g_settings.capture_frame = (int)GetPrivateProfileIntA("Test", "CaptureFrame", 0, ini);
}

const char kShader[] = R"(
Texture2D<float4> frame : register(t0);
Texture2D<float4> scene : register(t1);
Texture2D<float4> ratio_mid : register(t2);
Texture2D<float4> ratio_high : register(t3);
Texture2D<float4> fit_state : register(t4);
Texture2D<float4> before_text : register(t5); // the picture before the game drew its text and menus over it
SamplerState point_sampler : register(s0);
cbuffer Tone : register(b0) {
    float paper; float peak; float power; float has_scene; float ratio_mip; float use_scene; float blend; float sunlit;
    float scene_colour; float saturation; float shadow_depth; float stretch_mix;
    float has_before_text; float3 unused;
    float4 mirror_area; // left, top, right and bottom of the rear-view mirror in the picture, 0 to 1. All 0 without a mirror
};

// Not a number or infinite, read from the bits: the compiler may assume floats are finite and drop isnan() and isinf().
bool not_finite(float4 v) { return any((asuint(v) & 0x7FFFFFFF) >= 0x7F800000); }
bool not_finite(float3 v) { return not_finite(float4(v, 0)); }

// A scene pixel that holds no usable light: not a number, infinite, or beyond the range of 16-bit float. The game's
// shaders write such values in a few places; an 8-bit target turned them into 0 or 1, a 16-bit one keeps them.
bool bad_scene(float3 s) { return not_finite(s) || any(abs(s) > 60000.0); }

float4 vs(uint id : SV_VertexID, out float2 uv : TEXCOORD0) : SV_Position {
    uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}

float3 srgb_to_linear(float3 c) {
    return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

float luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

// Hue in degrees, 0 to 360 (0 red, 30 orange, 60 yellow, 120 green, 240 blue), of the colour as the screen shows
// it: on linear light, oranges and yellows bunch up near red.
float hue(float3 linear_colour) {
    float3 c = pow(max(linear_colour, 0.0), 1.0 / 2.2);
    float top = max(c.r, max(c.g, c.b)), bottom = min(c.r, min(c.g, c.b)), range = top - bottom;
    if (range <= 1e-6) return 0.0;
    float h = top == c.r ? (c.g - c.b) / range : top == c.g ? 2.0 + (c.b - c.r) / range : 4.0 + (c.r - c.g) / range;
    return frac(h / 6.0) * 360.0;
}

// How much saturation a colour gets, from the colour and the brightest channel of the SDR picture. Golden and yellow
// tones (from about 33 to 75 degrees) get none. Oranges (about 5 to 33 degrees) get none when dark, which are the
// browns, and the full amount when bright. Reds, greens, blues and purples get the full amount. The changes between
// them are soft.
float saturation_weight(float3 c, float brightest) {
    float h = hue(c);
    float yellow = smoothstep(28.0, 38.0, h) * (1.0 - smoothstep(70.0, 85.0, h));
    float orange = smoothstep(3.0, 10.0, h) * (1.0 - smoothstep(28.0, 38.0, h));
    float dark = 1.0 - smoothstep(0.35, 0.7, brightest);
    return 1.0 - max(yellow, orange * dark);
}

bool in_mirror_area(float2 uv) { return all(uv >= mirror_area.xy) && all(uv < mirror_area.zw); }

// Samples of the game's curve from scene to picture, as averages of log brightness: in the midtones (target 0) and
// in the bright areas below white (target 1), each (log picture, log scene, share). Target 2 has the average log
// brightness of the whole picture and scene. The first two targets leave out the rear-view mirror, so that the curve is the
// same with and without it.
struct Ratios { float4 mid : SV_Target0; float4 high : SV_Target1; float4 all : SV_Target2; };
Ratios ps_ratio(float4 pos : SV_Position, float2 uv : TEXCOORD0) {
    float ys = luma(srgb_to_linear(saturate(frame.SampleLevel(point_sampler, uv, 0).rgb)));
    float3 s = scene.SampleLevel(point_sampler, uv, 0).rgb;
    float bad = bad_scene(s) ? 1.0 : 0.0;
    float yh = bad > 0.5 ? 0.0 : luma(max(s, 0.0));
    float ls = log(max(ys, 1e-5)), lh = log(max(yh, 1e-5));
    bool usable = yh > 1e-4 && !in_mirror_area(uv);
    float m = (usable && ys > 0.02 && ys < 0.35) ? 1.0 : 0.0;
    float h = (usable && ys > 0.6 && ys < 0.95) ? 1.0 : 0.0;
    Ratios r;
    r.mid = float4(m * ls, m * lh, m, m * (ls - lh) * (ls - lh)); // w: for the scatter of the ratio
    r.high = float4(h * ls, h * lh, h, (bad < 0.5 && any(s < -0.001)) ? 1.0 : 0.0); // w: the share of negative light
    r.all = float4(ls, lh, 1, bad);                                // w: the share of unusable scene pixels
    return r;
}

// The game's curve from scene to picture, fitted as picture = c * scene^p through the midtones and the bright areas
// below white, and blended into the last fit by `blend` per frame, so it glides instead of jumping as the view
// changes. Output (log c, p, valid, 0). With too few bright samples the exponent keeps its last value. The scene is
// in the game's display encoding, not linear, so p is near 2.2 when the colour filter leaves the picture alone.
float4 ps_fit(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float4 a = ratio_mid.SampleLevel(point_sampler, float2(0.5, 0.5), ratio_mip);
    float4 b = ratio_high.SampleLevel(point_sampler, float2(0.5, 0.5), ratio_mip);
    float4 last = fit_state.SampleLevel(point_sampler, float2(0.5, 0.5), 0);
    if (a.z < 0.01) return last;
    float ls_m = a.x / a.z, lh_m = a.y / a.z;
    float p = last.z > 0.5 ? last.y : 2.2;
    if (b.z > 0.002) {
        float ls_h = b.x / b.z, lh_h = b.y / b.z;
        if (lh_h - lh_m > 0.1) p = clamp((ls_h - ls_m) / (lh_h - lh_m), 0.5, 4.0);
    }
    float4 now = float4(ls_m - p * lh_m, p, 1.0, 0.0);
    if (not_finite(now)) return not_finite(last) ? float4(0, 0, 0, 0) : last;
    return last.z > 0.5 && !not_finite(last) ? lerp(last, now, blend) : now;
}

// How much a pixel counts as a sunlit surface, 0 to 1, such as a sidewalk or a wall in the sun. The world draws it below
// 1, the brightest value of the original game, and the colour filter shows it as nearly white. `expected` is the picture
// that the fitted curve gives for the world value. Three kinds of bright pixels do not count: lights and reflections,
// which the world draws around 1 and above, the glow around them, which is much brighter in the picture than in the
// world, and the sky, which is not warmer than grey.
float sunlit_surface(float3 world, float world_luma, float expected, float picture) {
    float below_lights = 1.0 - smoothstep(0.85, 1.1, world_luma);
    float not_glow = smoothstep(0.3, 0.6, expected / max(picture, 1e-4));
    float warm = 1.0 - smoothstep(0.8, 1.0, world.b / max(world.r, 1e-4));
    return below_lights * not_glow * warm;
}

// How much a pixel belongs to the text and menus that the game draws over the world, 0 to 1. The world behind them says
// nothing about their colour. With the picture from before they were drawn, they are the pixels that changed since.
// Without it, they are the pixels with a channel far brighter than the fitted curve gives for the world behind.
float over_world(float3 frame_colour, float3 picture, float3 world, float2 fit, float2 uv) {
    if (has_before_text > 0.5) {
        float3 change = abs(frame_colour - before_text.Sample(point_sampler, uv).rgb);
        return smoothstep(1.0 / 255.0, 6.0 / 255.0, max(change.r, max(change.g, change.b)));
    }
    float3 expected = saturate(exp(fit.x) * pow(max(world, 1e-5), fit.y));
    float3 excess = picture - expected;
    return smoothstep(0.3, 0.6, max(excess.r, max(excess.g, excess.b)));
}

// The on-screen label: white text at paper white on a darkened box. The label texture is bound as `frame`.
float4 ps_label(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float text = frame.Sample(point_sampler, uv).g;
    return float4(text * paper, text * paper, text * paper, max(text, 0.6));
}

float4 ps(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float3 frame_colour = saturate(frame.Sample(point_sampler, uv).rgb);
    float3 c = srgb_to_linear(frame_colour);
    float ys = luma(c);
    float top = peak / paper;
    float gain;
    float4 a = ratio_mid.SampleLevel(point_sampler, float2(0.5, 0.5), ratio_mip);
    float4 b = ratio_high.SampleLevel(point_sampler, float2(0.5, 0.5), ratio_mip);
    if (use_scene > 2.5) return float4(c * paper, 1.0);                     // off: the SDR picture unchanged
    if (use_scene > 1.5) return float4(a.z, b.z, has_scene, use_scene); // diagnostics: what the shader reads
    float4 fit = fit_state.SampleLevel(point_sampler, float2(0.5, 0.5), 0);
    float3 base = c;
    float stretched = 1.0 + (top - 1.0) * pow(max(ys, 0.0), power);
    float3 scene_raw = scene.Sample(point_sampler, uv).rgb;
    if (use_scene > 0.5 && has_scene > 0.5 && fit.z > 0.5 && !bad_scene(scene_raw)) {
        // Real HDR. The fit (see ps_fit) says which world value the finished picture shows as white: picture = c *
        // world^p is 1 at world = c^(-1/p). Above it, the brightness follows the world's own encoding, gamma 2.2, and
        // not the fitted exponent: that one comes from the colour filter's contrast curve in the midtones, and
        // continued past white it raised the bright areas far too steeply. A bright pixel shows as bright as the world
        // is above white, up to the peak. Midtones stay as the game made them.
        const float world_gamma = 2.2;
        float world_white = exp(-fit.x / max(fit.y, 0.5));
        float3 sc = max(scene_raw, 0.0);
        float yh = luma(sc);
        float wanted = pow(max(yh / max(world_white, 1e-4), 1e-5), world_gamma);
        float w = smoothstep(0.6, 0.95, ys);
        // A soft shoulder: the extra brightness approaches the peak gradually instead of being cut off at it.
        float extra = max(wanted / max(ys, 1e-4) - 1.0, 0.0), room = top - 1.0;
        gain = lerp(1.0, 1.0 + room * extra / (extra + room), w);
        // The game's glow around bright areas is in the picture but not in the world, so next to a dark edge the world
        // gives no boost while the area beyond gets it, which shows as a dim ring. Part of the stretched boost, which
        // follows the picture, fills it; the real highlights come on top.
        gain = max(gain, lerp(1.0, stretched, stretch_mix));
        if (sunlit < 1.0) {
            float expected = exp(fit.x) * pow(max(yh, 1e-5), fit.y);
            gain = 1.0 + (gain - 1.0) * lerp(1.0, sunlit, sunlit_surface(sc, yh, expected, ys));
        }
        // The picture clips each colour channel at white and carries the colour filter's tint. The highlights take
        // the colour of the world's own light instead, through the same gamma, at the brightness of the picture. Text and menus keep
        // their own colour.
        if (scene_colour > 0.5) {
            float3 light = pow(max(sc, 1e-5), world_gamma);
            float3 scene_hue = light / max(luma(light), 1e-5), picture_hue = c / max(ys, 1e-5);
            base = lerp(picture_hue, scene_hue, w * (1.0 - over_world(frame_colour, c, sc, fit.xy, uv))) * ys;
        }
    } else {
        // Stretched: expand the SDR picture. Also for a scene pixel without usable light.
        gain = stretched;
    }
    float3 hdr = base * gain;
    // Deeper darks: below a mid grey, each pixel is darkened by (luma / pivot)^shadow_depth, which is 1 at the pivot,
    // so the midtones and highlights stay as they are.
    const float pivot = 0.18;
    float y = luma(hdr);
    if (shadow_depth > 0.0 && y < pivot) hdr *= pow(max(y, 1e-6) / pivot, shadow_depth);
    // Saturation: colours pushed away from grey at the same brightness. In scRGB a channel may go below 0, which is a
    // colour outside the SDR range that an HDR display can show. Yellows and browns are left out: the road, dirt and
    // the yellow of the game's colour filter. Reds, bright oranges, greens, blues and purples get it, such as tail
    // lights, car paint, signs and foliage.
    y = luma(hdr);
    hdr = y + (hdr - y) * (1.0 + saturation * saturation_weight(hdr, max(c.r, max(c.g, c.b))));
    if (not_finite(hdr)) hdr = c; // never show a broken value: the SDR picture instead
    return float4(hdr * paper, 1.0);
}
)";

const UINT kToneFloats = 20; // the size of the constant buffer Tone in the shader

typedef HRESULT(WINAPI *D3DCompileFn)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *, LPCSTR, LPCSTR,
                                      UINT, UINT, ID3DBlob **, ID3DBlob **);

template <class T> void release(T *&p) {
    if (p) p->Release();
    p = nullptr;
}

/* The game's device, with the texture holding the finished frame that it shares with Direct3D 11. */
struct Source {
    IDirect3DDevice9 *dev9 = nullptr;
    IDirect3DTexture9 *shared9 = nullptr;
    IDirect3DSurface9 *shared9_surface = nullptr;
    IDirect3DQuery9 *done9 = nullptr;
    HANDLE shared_handle = nullptr;
    UINT width = 0, height = 0;
    int frames_until_retry = 0;
    bool told_waiting = false;
    ID3D11Texture2D *shared11 = nullptr;
    ID3D11ShaderResourceView *shared_view = nullptr;
};

/* Everything we create on the Direct3D 11 side: the HDR swap chain, the shaders and the textures of the fit. */
struct Output {
    bool failed = false;
    HWND window = nullptr;
    Source source;
    ID3D11Device *dev11 = nullptr;
    ID3D11DeviceContext *ctx = nullptr;
    IDXGISwapChain1 *chain = nullptr;
    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *ps = nullptr;
    ID3D11SamplerState *sampler = nullptr;
    ID3D11Buffer *tone = nullptr;
    ID3D11PixelShader *ps_ratio = nullptr, *ps_fit = nullptr;
    ID3D11Texture2D *fit[2] = {};
    ID3D11RenderTargetView *fit_rtv[2] = {};
    ID3D11ShaderResourceView *fit_view[2] = {};
    int fit_current = 0;
    LARGE_INTEGER last_fit_time = {};
    ID3D11Texture2D *ratio = nullptr, *ratio_high = nullptr, *ratio_all = nullptr;
    ID3D11RenderTargetView *ratio_rtv = nullptr, *ratio_high_rtv = nullptr, *ratio_all_rtv = nullptr;
    ID3D11ShaderResourceView *ratio_view = nullptr, *ratio_high_view = nullptr, *ratio_all_view = nullptr;
    UINT ratio_mips = 0;
    /* The on-screen label: text drawn with GDI into a texture, shown over the picture for a few seconds. */
    ID3D11PixelShader *ps_label = nullptr;
    ID3D11BlendState *label_blend = nullptr;
    ID3D11Texture2D *label = nullptr;
    ID3D11ShaderResourceView *label_view = nullptr;
    UINT label_width = 0, label_height = 0;
    char label_text[96] = "";
    bool label_drawn = false;
    DWORD label_until = 0;
};
Output g_out;

/* Shows text over the picture for a few seconds, and writes it to the log. */
void show_label(const char *text) {
    std::snprintf(g_out.label_text, sizeof g_out.label_text, "%s", text);
    g_out.label_drawn = false;
    g_out.label_until = GetTickCount() + 3000;
}

void find_share_flag();
DWORD *share_flag_in(IDirect3DDevice9 *dev);
bool share_flag_found();
DWORD share_flag_value();

void release_size_dependent(Source &s) {
    release(s.done9);
    release(s.shared_view);
    release(s.shared11);
    release(s.shared9_surface);
    release(s.shared9);
    s.shared_handle = nullptr;
    s.width = s.height = 0;
}

void fail(const char *what, HRESULT hr) {
    log_line("HDR output off: %s failed (0x%08lX). The game shows its frames through Direct3D 9.", what, (unsigned long)hr);
    g_out.failed = true;
}

/* Windows' SDR content brightness for the display named `device` (as in DXGI_OUTPUT_DESC), in nits, or 0. */
float windows_sdr_white(const wchar_t *device) {
    UINT32 paths = 0, modes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes) != ERROR_SUCCESS) return 0;
    DISPLAYCONFIG_PATH_INFO *path = (DISPLAYCONFIG_PATH_INFO *)std::calloc(paths, sizeof *path);
    DISPLAYCONFIG_MODE_INFO *mode = (DISPLAYCONFIG_MODE_INFO *)std::calloc(modes, sizeof *mode);
    float nits = 0;
    if (path && mode && QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, path, &modes, mode, nullptr) == ERROR_SUCCESS)
        for (UINT32 i = 0; i < paths && !nits; i++) {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {};
            source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
            source.header.size = sizeof source;
            source.header.adapterId = path[i].sourceInfo.adapterId;
            source.header.id = path[i].sourceInfo.id;
            if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS || std::wcscmp(source.viewGdiDeviceName, device) != 0) continue;
            DISPLAYCONFIG_SDR_WHITE_LEVEL white = {};
            white.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
            white.header.size = sizeof white;
            white.header.adapterId = path[i].targetInfo.adapterId;
            white.header.id = path[i].targetInfo.id;
            /* SDRWhiteLevel is in thousandths of 80 nits. */
            if (DisplayConfigGetDeviceInfo(&white.header) == ERROR_SUCCESS) nits = white.SDRWhiteLevel / 1000.0f * 80.0f;
        }
    std::free(path);
    std::free(mode);
    return nits;
}

/* Choose the paper white and peak: the settings when set, otherwise what Windows knows about the display the game
 * window is on. Logs which values are used and where they come from. */
void choose_brightness() {
    float &sdr_white = g_windows_sdr_white, &peak = g_display_peak;
    bool hdr_on = false;
    IDXGIOutput *output = nullptr;
    IDXGIOutput6 *output6 = nullptr;
    if (SUCCEEDED(g_out.chain->GetContainingOutput(&output)) &&
        SUCCEEDED(output->QueryInterface(__uuidof(IDXGIOutput6), (void **)&output6))) {
        DXGI_OUTPUT_DESC1 desc;
        if (SUCCEEDED(output6->GetDesc1(&desc))) {
            peak = desc.MaxLuminance;
            hdr_on = desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
            sdr_white = windows_sdr_white(desc.DeviceName);
        }
    }
    release(output6);
    release(output);
    apply_brightness();
    log_line("Display: HDR %s in Windows, SDR content brightness %.0f nits, reported peak %.0f nits. Using paper white %.0f nits (%s) "
             "and peak %.0f nits (%s).",
             hdr_on ? "on" : "OFF", sdr_white, peak, g_paper_nits,
             g_settings.paper_white_nits > 0 ? "PaperWhiteNits" : sdr_white > 0 ? "Windows" : "fallback", g_peak_nits,
             g_settings.peak_nits > 0 ? "PeakNits" : peak > 0 ? "the display" : "fallback");
}

/* The HDR swap chain on the game window: 16-bit float, scRGB. */
bool create_swapchain() {
    IDXGIDevice *dxgi = nullptr;
    IDXGIAdapter *adapter = nullptr;
    IDXGIFactory2 *factory = nullptr;
    HRESULT hr = g_out.dev11->QueryInterface(__uuidof(IDXGIDevice), (void **)&dxgi);
    if (SUCCEEDED(hr)) hr = dxgi->GetAdapter(&adapter);
    if (SUCCEEDED(hr)) hr = adapter->GetParent(__uuidof(IDXGIFactory2), (void **)&factory);
    release(adapter);
    release(dxgi);
    if (FAILED(hr)) return fail("finding the DXGI factory", hr), false;
    RECT client;
    GetClientRect(g_out.window, &client);
    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = client.right > 0 ? client.right : 1;
    desc.Height = client.bottom > 0 ? client.bottom : 1;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.Scaling = DXGI_SCALING_STRETCH;
    hr = factory->CreateSwapChainForHwnd(g_out.dev11, g_out.window, &desc, nullptr, nullptr, &g_out.chain);
    if (SUCCEEDED(hr)) factory->MakeWindowAssociation(g_out.window, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    release(factory);
    if (FAILED(hr)) return fail("CreateSwapChainForHwnd", hr), false;
    IDXGISwapChain3 *chain3 = nullptr;
    if (SUCCEEDED(g_out.chain->QueryInterface(__uuidof(IDXGISwapChain3), (void **)&chain3))) {
        hr = chain3->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709);
        chain3->Release();
        if (FAILED(hr)) return fail("SetColorSpace1 (scRGB)", hr), false;
    }
    choose_brightness();
    return true;
}

bool create_d3d11(IDirect3DDevice9 *dev9) {
    D3DDEVICE_CREATION_PARAMETERS created = {};
    dev9->GetCreationParameters(&created);
    IDirect3D9 *d3d9 = nullptr;
    dev9->GetDirect3D(&d3d9);
    D3DADAPTER_IDENTIFIER9 id = {};
    if (d3d9) d3d9->GetAdapterIdentifier(created.AdapterOrdinal, 0, &id);
    release(d3d9);

    IDXGIFactory2 *factory = nullptr;
    HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory2), (void **)&factory);
    if (FAILED(hr)) return fail("CreateDXGIFactory1", hr), false;
    IDXGIAdapter1 *adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; i++) {
        DXGI_ADAPTER_DESC1 desc;
        adapter->GetDesc1(&desc);
        if (desc.VendorId == id.VendorId && desc.DeviceId == id.DeviceId) break;
        release(adapter);
    }
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    hr = D3D11CreateDevice(adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &level, 1,
                           D3D11_SDK_VERSION, &g_out.dev11, nullptr, &g_out.ctx);
    release(adapter);
    if (FAILED(hr)) return release(factory), fail("D3D11CreateDevice", hr), false;

    release(factory);
    if (!create_swapchain()) return false;

    HMODULE compiler = LoadLibraryA("d3dcompiler_47.dll");
    D3DCompileFn compile = compiler ? (D3DCompileFn)(void *)GetProcAddress(compiler, "D3DCompile") : nullptr;
    if (!compile) return fail("loading D3DCompile from d3dcompiler_47.dll", E_FAIL), false;
    ID3DBlob *code = nullptr, *errors = nullptr;
    hr = compile(kShader, sizeof kShader - 1, "hdr", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &code, &errors);
    if (SUCCEEDED(hr)) hr = g_out.dev11->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_out.vs);
    release(code);
    if (SUCCEEDED(hr)) hr = compile(kShader, sizeof kShader - 1, "hdr", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &code, &errors);
    if (SUCCEEDED(hr)) hr = g_out.dev11->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_out.ps);
    release(code);
    if (SUCCEEDED(hr)) hr = compile(kShader, sizeof kShader - 1, "hdr", nullptr, nullptr, "ps_fit", "ps_5_0", 0, 0, &code, &errors);
    if (SUCCEEDED(hr)) hr = g_out.dev11->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_out.ps_fit);
    release(code);
    if (SUCCEEDED(hr)) hr = compile(kShader, sizeof kShader - 1, "hdr", nullptr, nullptr, "ps_label", "ps_5_0", 0, 0, &code, &errors);
    if (SUCCEEDED(hr)) hr = g_out.dev11->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_out.ps_label);
    release(code);
    if (SUCCEEDED(hr)) {
        D3D11_BLEND_DESC blend = {};
        blend.RenderTarget[0].BlendEnable = TRUE;
        blend.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
        blend.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        blend.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        blend.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        blend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
        blend.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        hr = g_out.dev11->CreateBlendState(&blend, &g_out.label_blend);
    }
    for (int i = 0; i < 2 && SUCCEEDED(hr); i++) {
        D3D11_TEXTURE2D_DESC fd = {};
        fd.Width = fd.Height = fd.MipLevels = fd.ArraySize = 1;
        fd.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        fd.SampleDesc.Count = 1;
        fd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        const float zero[4] = {};
        D3D11_SUBRESOURCE_DATA init = {zero, 16, 16};
        hr = g_out.dev11->CreateTexture2D(&fd, &init, &g_out.fit[i]);
        if (SUCCEEDED(hr)) hr = g_out.dev11->CreateRenderTargetView(g_out.fit[i], nullptr, &g_out.fit_rtv[i]);
        if (SUCCEEDED(hr)) hr = g_out.dev11->CreateShaderResourceView(g_out.fit[i], nullptr, &g_out.fit_view[i]);
    }
    if (SUCCEEDED(hr)) hr = compile(kShader, sizeof kShader - 1, "hdr", nullptr, nullptr, "ps_ratio", "ps_5_0", 0, 0, &code, &errors);
    if (SUCCEEDED(hr)) hr = g_out.dev11->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_out.ps_ratio);
    release(code);
    if (SUCCEEDED(hr)) {
        D3D11_TEXTURE2D_DESC rd = {};
        rd.Width = 256;
        rd.Height = 128;
        rd.MipLevels = 0;
        rd.ArraySize = 1;
        rd.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        rd.SampleDesc.Count = 1;
        rd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        rd.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        hr = g_out.dev11->CreateTexture2D(&rd, nullptr, &g_out.ratio);
        if (SUCCEEDED(hr)) hr = g_out.dev11->CreateRenderTargetView(g_out.ratio, nullptr, &g_out.ratio_rtv);
        if (SUCCEEDED(hr)) hr = g_out.dev11->CreateShaderResourceView(g_out.ratio, nullptr, &g_out.ratio_view);
        if (SUCCEEDED(hr)) hr = g_out.dev11->CreateTexture2D(&rd, nullptr, &g_out.ratio_high);
        if (SUCCEEDED(hr)) hr = g_out.dev11->CreateRenderTargetView(g_out.ratio_high, nullptr, &g_out.ratio_high_rtv);
        if (SUCCEEDED(hr)) hr = g_out.dev11->CreateShaderResourceView(g_out.ratio_high, nullptr, &g_out.ratio_high_view);
        if (SUCCEEDED(hr)) hr = g_out.dev11->CreateTexture2D(&rd, nullptr, &g_out.ratio_all);
        if (SUCCEEDED(hr)) hr = g_out.dev11->CreateRenderTargetView(g_out.ratio_all, nullptr, &g_out.ratio_all_rtv);
        if (SUCCEEDED(hr)) hr = g_out.dev11->CreateShaderResourceView(g_out.ratio_all, nullptr, &g_out.ratio_all_view);
        if (SUCCEEDED(hr)) {
            g_out.ratio->GetDesc(&rd);
            g_out.ratio_mips = rd.MipLevels;
        }
    }
    if (errors) log_line("Shader compiler: %s", (const char *)errors->GetBufferPointer());
    release(errors);
    if (FAILED(hr)) return fail("compiling the shaders", hr), false;

    D3D11_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX; // the ratios are read from the last mip level
    g_out.dev11->CreateSamplerState(&sampler, &g_out.sampler);
    D3D11_BUFFER_DESC buffer = {};
    buffer.ByteWidth = kToneFloats * sizeof(float);
    buffer.Usage = D3D11_USAGE_DYNAMIC;
    buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    buffer.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = g_out.dev11->CreateBuffer(&buffer, nullptr, &g_out.tone);
    if (FAILED(hr)) return fail("creating the constant buffer", hr), false;
    log_line("HDR output on: scRGB swap chain on the game window.");
    return true;
}

/* Creates a render target texture on the game's device that Direct3D 11 can open: with the share flag set on the
 * device when d3d9.dll refuses a shared handle for a plain device. */
HRESULT create_shared_texture(IDirect3DDevice9 *dev, UINT width, UINT height, D3DFORMAT format, IDirect3DTexture9 **out, HANDLE *handle) {
    HRESULT hr = dev->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, format, D3DPOOL_DEFAULT, out, handle);
    if (hr != D3DERR_INVALIDCALL) return hr;
    find_share_flag();
    DWORD *flag = share_flag_found() ? share_flag_in(dev) : nullptr;
    if (!flag) return hr;
    DWORD before = *flag;
    *flag = share_flag_value();
    hr = dev->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, format, D3DPOOL_DEFAULT, out, handle);
    *flag = before;
    return hr;
}

bool ensure_size(Source &s, UINT width, UINT height) {
    if (s.shared9 && s.width == width && s.height == height) return true;
    if (s.frames_until_retry > 0) return s.frames_until_retry--, false;
    release_size_dependent(s);
    HRESULT hr = create_shared_texture(s.dev9, width, height, D3DFMT_A8R8G8B8, &s.shared9, &s.shared_handle);
    if (hr == D3DERR_INVALIDCALL) {
        if (!s.told_waiting) log_line("Texture sharing is off on the game's device; trying again every 30 frames.");
        s.told_waiting = true;
        s.frames_until_retry = 30;
        return false;
    }
    if (FAILED(hr)) return fail("creating the shared Direct3D 9 texture", hr), false;
    if (s.told_waiting) log_line("Texture sharing is on.");
    s.told_waiting = false;
    s.dev9->CreateQuery(D3DQUERYTYPE_EVENT, &s.done9);
    if (!g_out.dev11 && !create_d3d11(s.dev9)) return false;
    s.shared9->GetSurfaceLevel(0, &s.shared9_surface);
    hr = g_out.dev11->OpenSharedResource(s.shared_handle, __uuidof(ID3D11Texture2D), (void **)&s.shared11);
    if (FAILED(hr)) return fail("opening the shared texture in Direct3D 11", hr), false;
    hr = g_out.dev11->CreateShaderResourceView(s.shared11, nullptr, &s.shared_view);
    if (FAILED(hr)) return fail("creating the shader resource view", hr), false;
    s.width = width;
    s.height = height;

    RECT client;
    GetClientRect(g_out.window, &client);
    DXGI_SWAP_CHAIN_DESC1 desc;
    g_out.chain->GetDesc1(&desc);
    if ((LONG)desc.Width != client.right || (LONG)desc.Height != client.bottom) {
        g_out.ctx->OMSetRenderTargets(0, nullptr, nullptr);
        hr = g_out.chain->ResizeBuffers(0, client.right, client.bottom, DXGI_FORMAT_UNKNOWN, 0);
        if (FAILED(hr)) return fail("resizing the swap chain", hr), false;
    }
    return true;
}

/* Most Wanted 1.3: the game's globals and code that we use. */
namespace mw {
const uintptr_t kSceneSurface = 0x00982960;        // level 0 surface of the full-size scene texture (0x0093E7BC)
const uintptr_t kSceneFormat = 0x008F9AE8;         // D3DFORMAT of the scene and its multisampled render target
const uintptr_t kFSAALevel = 0x00901808;           // g_FSAALevel: the quality of D3DMULTISAMPLE_NONMASKABLE, 0 without FSAA
const uintptr_t kDevice = 0x00982BDC;              // the game's IDirect3DDevice9 *
const uintptr_t kSceneEnabled = 0x009017E0;        // the unused path that would draw the world into the scene texture
const uintptr_t kOverBright = 0x009017FC;          // g_OverBrightEnable, the bloom
const uintptr_t kVisualTreatment = 0x00901828;     // g_VisualTreatment
const uintptr_t kBackBuffer = 0x00982A28;          // IDirect3DSurface9 *: the target the world and the post passes draw into
const uintptr_t kCreatePostTargets = 0x006C2E60;   // creates the post-process targets, on setup and after a reset
const uintptr_t kSetupDevice = 0x006BD7C0;         // reads the back buffer into kBackBuffer, then calls kCreatePostTargets
const uintptr_t kMirrorWidth = 0x008F9008, kMirrorHeight = 0x008F900C; // of the rear-view mirror's texture
const uintptr_t kFormatReads[2] = {0x006C3000, 0x006C309D};
const unsigned char kFormatReadCode[2][6] = {{0x8B, 0x15, 0xE8, 0x9A, 0x8F, 0x00}, {0x8B, 0x0D, 0xE8, 0x9A, 0x8F, 0x00}};

/* Whether `size` bytes at `address` are committed and readable: the game's code and data are there only in speed.exe. */
bool readable(uintptr_t address, size_t size) {
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery((const void *)address, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return false;
    return address + size <= (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
}

bool code_matches() {
    if (!readable(kFormatReads[0], 0x100) || !readable(kSceneFormat, 4)) return false;
    for (int i = 0; i < 2; i++)
        if (std::memcmp((const void *)kFormatReads[i], kFormatReadCode[i], 6) != 0) return false;
    return *(const DWORD *)kSceneFormat == D3DFMT_A8R8G8B8;
}

/* True once install() found the code of speed.exe 1.3 at its addresses; the game's globals are read only then. */
bool g_game_known = false;
int read_int(uintptr_t at) { return g_game_known && readable(at, 4) ? *(volatile int *)at : -1; }

IDirect3DSurface9 *scene_surface() { return g_game_known ? *(IDirect3DSurface9 *volatile *)kSceneSurface : nullptr; }

/* The 16-bit frame. The game draws the world, its post passes and the HUD into the surface in kBackBuffer, which it
 * reads from the device's back buffer at setup and after every reset (0x006BD7C0); it also fills its table of render
 * targets from it (0x006BD0D0, entry 0 is the main view). In 8-bit, every value the shaders compute above 1 is cut at
 * white. Right after the game read the back buffer, we put a 16-bit float render target of the same size and
 * multisampling in kBackBuffer, so the whole frame is drawn in 16-bit. The game owns that target as it owned the back
 * buffer (it releases kBackBuffer before a reset), and we keep the back buffer, to show the frame through Direct3D 9
 * when the HDR output is not used and to release it before the reset. */
IDirect3DSurface9 *g_frame16 = nullptr;    // in kBackBuffer while the swap is on; the game owns it
IDirect3DSurface9 *g_real_back = nullptr;  // the device's back buffer, which the game would otherwise draw into; ours
bool g_frame_on = false;

/* Lets the call instruction at `address` go to `to`, when it goes to `from` now. */
bool redirect_call(uintptr_t address, uintptr_t from, const void *to) {
    unsigned char *call = (unsigned char *)address;
    if (!g_game_known || call[0] != 0xE8 || (uintptr_t)(call + 5) + *(const int *)(call + 1) != from) return false;
    DWORD old;
    VirtualProtect(call + 1, 4, PAGE_EXECUTE_READWRITE, &old);
    *(int *)(call + 1) = (int)((uintptr_t)to - (uintptr_t)(call + 5));
    VirtualProtect(call + 1, 4, old, &old);
    FlushInstructionCache(GetCurrentProcess(), call, 5);
    return true;
}

/* Puts a 16-bit float target in kBackBuffer when the device can render, multisample and copy it as the game needs:
 * the game copies kBackBuffer into its 8-bit textures for the bloom and the colour filter. */
void swap_back_buffer(IDirect3DDevice9 *dev) {
    IDirect3DSurface9 *real = *(IDirect3DSurface9 *volatile *)kBackBuffer;
    if (!dev || !real) return;
    D3DSURFACE_DESC d;
    real->GetDesc(&d);
    IDirect3D9 *d3d = nullptr;
    dev->GetDirect3D(&d3d);
    D3DDEVICE_CREATION_PARAMETERS created = {};
    dev->GetCreationParameters(&created);
    const char *why = nullptr;
    DWORD levels = 0;
    if (!d3d) why = "no Direct3D object";
    else if (FAILED(d3d->CheckDeviceMultiSampleType(created.AdapterOrdinal, created.DeviceType, D3DFMT_A16B16G16R16F, TRUE, d.MultiSampleType, &levels)) ||
             (d.MultiSampleType != D3DMULTISAMPLE_NONE && levels <= d.MultiSampleQuality))
        why = "the card has no 16-bit float target at the game's FSAA level";
    else if (FAILED(d3d->CheckDeviceFormatConversion(created.AdapterOrdinal, created.DeviceType, D3DFMT_A16B16G16R16F, D3DFMT_A8R8G8B8)))
        why = "the card cannot copy a 16-bit float target into an 8-bit one";
    release(d3d);
    IDirect3DSurface9 *target = nullptr;
    HRESULT hr = why ? E_FAIL : dev->CreateRenderTarget(d.Width, d.Height, D3DFMT_A16B16G16R16F, d.MultiSampleType, d.MultiSampleQuality, FALSE, &target, nullptr);
    if (FAILED(hr)) {
        log_line("Real HDR off: the frame stays in 8-bit: %s (0x%08lX).", why ? why : "creating the 16-bit target failed", (unsigned long)hr);
        return;
    }
    g_real_back = real;
    g_frame16 = target;
    *(IDirect3DSurface9 *volatile *)kBackBuffer = target;
    g_frame_on = true;
    log_line("Real HDR: the game draws its frame into a 16-bit float target, %ux%u, multisample %d quality %lu.", d.Width, d.Height,
             (int)d.MultiSampleType, (unsigned long)d.MultiSampleQuality);
}

/* Before a device reset: the game has released kBackBuffer (our target); we release the back buffer we kept. */
void before_reset() {
    release(g_real_back);
    g_frame16 = nullptr;
    g_frame_on = false;
}

/* Sets the size with which the game creates the rear-view mirror's texture, after the post-process targets. */
void set_mirror_resolution() {
    IDirect3DSurface9 *frame = *(IDirect3DSurface9 *volatile *)kBackBuffer;
    int *width = (int *)kMirrorWidth, *height = (int *)kMirrorHeight;
    static const bool known = *width == mirror_resolution::kOriginal && *height == mirror_resolution::kOriginal;
    if (!known) return log_line("Rear-view mirror: its size is not the one of the original game (%dx%d), so we leave it alone.", *width, *height);
    if (!frame) return;
    D3DSURFACE_DESC d;
    frame->GetDesc(&d);
    *width = *height = mirror_resolution::size_for((int)d.Height, g_settings.mirror_resolution);
}

typedef void(__cdecl *CreatePostTargetsFn)();
CreatePostTargetsFn g_create_post_targets;

/* In place of the game's call from its device setup, which comes right after the game read the back buffer into
 * kBackBuffer and before it creates the rear-view mirror and fills its table of render targets: set the resolution of
 * the mirror, swap in the 16-bit target, then create the post-process targets as the game does. */
void __cdecl create_post_targets_hook() {
    set_mirror_resolution();
    if (g_settings.enabled && g_settings.upgrade_scene) swap_back_buffer(*(IDirect3DDevice9 *volatile *)kDevice);
    g_create_post_targets();
    log_line("Game targets created: FSAA level %d, bloom %d, visual treatment %d, frame in %s.", read_int(kFSAALevel), read_int(kOverBright),
             read_int(kVisualTreatment), g_frame_on ? "16-bit float" : "8-bit");
}

/* Redirect the call to kCreatePostTargets inside kSetupDevice to our function. */
void install() {
    g_game_known = code_matches();
    if (!g_game_known) return log_line("Real HDR: speed.exe is not the 1.3 we know; the frame stays in 8-bit.");
    if (!g_settings.upgrade_scene) log_line("Real HDR: off (UpgradeScene = 0); the frame stays in 8-bit.");
    g_create_post_targets = (CreatePostTargetsFn)kCreatePostTargets;
    for (uintptr_t at = kSetupDevice; at < kSetupDevice + 0x400; at++)
        if (redirect_call(at, kCreatePostTargets, (void *)create_post_targets_hook)) return log_line("Hooked the game's device setup at %p.", (void *)at);
    log_line("The game's device setup was not found; the frame stays in 8-bit, and the rear-view mirror in its original resolution.");
}
} // namespace mw

/* A copy of the game's 16-bit frame target at one moment of the frame, in a texture shared with Direct3D 11. */
struct FrameCopy {
    const char *name; // for the log
    D3DFORMAT format;
    IDirect3DTexture9 *shared9 = nullptr;
    IDirect3DSurface9 *shared9_surface = nullptr;
    HANDLE handle = nullptr, opened_handle = nullptr;
    UINT width = 0, height = 0;
    bool failed = false;
    ID3D11Texture2D *tex11 = nullptr;
    ID3D11ShaderResourceView *view = nullptr;

    void release9() {
        release(shared9_surface);
        release(shared9);
        handle = nullptr;
        width = height = 0;
    }

    /* Copy the frame target, resolving its multisampling. True when copied. */
    bool take(IDirect3DDevice9 *dev) {
        IDirect3DSurface9 *src = mw::g_frame16;
        if (failed || !dev || !mw::g_frame_on || !src) return false;
        D3DSURFACE_DESC d;
        src->GetDesc(&d);
        if (!shared9 || width != d.Width || height != d.Height) {
            release9();
            HRESULT hr = create_shared_texture(dev, d.Width, d.Height, format, &shared9, &handle);
            if (FAILED(hr)) {
                log_line("Real HDR: creating the shared texture for %s failed (0x%08lX); going on without it.", name, (unsigned long)hr);
                failed = true;
                return false;
            }
            shared9->GetSurfaceLevel(0, &shared9_surface);
            width = d.Width;
            height = d.Height;
            log_line("Real HDR: copying %s from the 16-bit frame, %ux%u.", name, d.Width, d.Height);
        }
        return SUCCEEDED(dev->StretchRect(src, nullptr, shared9_surface, nullptr, D3DTEXF_NONE));
    }

    /* The copy in Direct3D 11, or null. */
    ID3D11ShaderResourceView *open() {
        if (handle != opened_handle) {
            release(view);
            release(tex11);
            opened_handle = nullptr;
            if (SUCCEEDED(g_out.dev11->OpenSharedResource(handle, __uuidof(ID3D11Texture2D), (void **)&tex11)) &&
                SUCCEEDED(g_out.dev11->CreateShaderResourceView(tex11, nullptr, &view)))
                opened_handle = handle;
            else
                log_line("Real HDR: opening the shared texture for %s in Direct3D 11 failed.", name);
        }
        return view;
    }
};

/* The world: before the bloom, while the target holds the world (after it, the game's post passes draw over it), or at
 * Present. */
FrameCopy g_scene = {"the world", D3DFMT_A16B16G16R16F};
/* The finished picture without the text and menus. It has the format of the finished frame's copy, so a pixel that did
 * not change since is the same in both. */
FrameCopy g_before_text = {"the picture before text and menus", D3DFMT_A8R8G8B8};

/* True when this frame's world was copied before the bloom. */
bool g_scene_copied_before_bloom = false;

/* The game adds its bloom in 0x006DC040, called once per frame from 0x006DF8AB with one argument, after the world and
 * before the post passes draw over the frame target. We copy the world right before it. */
namespace bloom {
const uintptr_t kCall = 0x006DF8AB, kFunction = 0x006DC040;

void __cdecl copy_before_bloom() {
    if (!g_settings.enabled || !mw::g_frame_on || g_settings.mode != MODE_SCENE) return;
    g_scene_copied_before_bloom = g_scene.take(*(IDirect3DDevice9 *volatile *)mw::kDevice);
}

/* The call goes to a stub that saves every register and the flags, copies the world, puts them back and jumps to the
 * game's function, so the function finds the registers and the stack exactly as its caller left them: "pushad;
 * pushfd; call copy_before_bloom; popfd; popad; jmp kFunction". Compiled code may rely on registers that a C++
 * function in between would change. */
void install() {
    if (!mw::g_game_known) return log_line("Bloom: not speed.exe 1.3; the world is copied at Present.");
    unsigned char *stub = (unsigned char *)VirtualAlloc(nullptr, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) return log_line("Bloom: could not allocate the stub; the world is copied at Present.");
    stub[0] = 0x60;                                                            // pushad
    stub[1] = 0x9C;                                                            // pushfd
    stub[2] = 0xE8;                                                            // call copy_before_bloom
    *(int *)(stub + 3) = (int)((uintptr_t)copy_before_bloom - (uintptr_t)(stub + 7));
    stub[7] = 0x9D;                                                            // popfd
    stub[8] = 0x61;                                                            // popad
    stub[9] = 0xE9;                                                            // jmp kFunction
    *(int *)(stub + 10) = (int)(kFunction - (uintptr_t)(stub + 14));
    if (!mw::redirect_call(kCall, kFunction, stub))
        return log_line("Bloom: the call at %p is not the one we know; the world is copied at Present.", (void *)kCall);
    log_line("Bloom: the world is copied before the bloom (the call at %p goes through a stub that keeps the registers).", (void *)kCall);
}
} // namespace bloom

/* The scene of this frame in Direct3D 11: copied before the bloom when the game drew one, otherwise now (with the
 * bloom, when the bloom is off or the hook is not in place). The caller waits for the copy with the query that also
 * waits for the frame. */
ID3D11ShaderResourceView *copy_scene(IDirect3DDevice9 *dev) {
    bool copied = std::exchange(g_scene_copied_before_bloom, false) || g_scene.take(dev);
    return copied ? g_scene.open() : nullptr;
}

/* The game ends the picture of the world with its visual treatment: one rectangle over the whole frame target, drawn
 * without blending or depth from a texture of the same size. Its text and menus come after it. */
namespace text_start {
bool g_copied = false;                        // in this frame
unsigned g_frames_copied, g_frames_estimated; // since the last report

void after_draw_up(IDirect3DDevice9 *dev, UINT count) {
    if (count != 2 || !mw::g_frame_on || !g_settings.enabled || !g_settings.scene_colour || g_settings.mode != MODE_SCENE) return;
    DWORD blend = TRUE, depth = TRUE;
    dev->GetRenderState(D3DRS_ALPHABLENDENABLE, &blend);
    dev->GetRenderState(D3DRS_ZENABLE, &depth);
    if (blend || depth) return;
    IDirect3DSurface9 *target = nullptr;
    dev->GetRenderTarget(0, &target);
    const bool into_frame = target && target == mw::g_frame16;
    release(target);
    if (!into_frame) return;
    IDirect3DBaseTexture9 *base = nullptr;
    IDirect3DTexture9 *texture = nullptr;
    D3DSURFACE_DESC from = {}, to = {};
    if (SUCCEEDED(dev->GetTexture(0, &base)) && base && SUCCEEDED(base->QueryInterface(__uuidof(IDirect3DTexture9), (void **)&texture)))
        texture->GetLevelDesc(0, &from);
    release(texture);
    release(base);
    mw::g_frame16->GetDesc(&to);
    if (from.Width == to.Width && from.Height == to.Height) g_copied = g_before_text.take(dev);
}

/* At Present: the copy of this frame in Direct3D 11, or null. */
ID3D11ShaderResourceView *take_view() {
    ID3D11ShaderResourceView *view = std::exchange(g_copied, false) ? g_before_text.open() : nullptr;
    if (g_settings.scene_colour) view ? g_frames_copied++ : g_frames_estimated++;
    return view;
}
} // namespace text_start

float half_to_float(unsigned short h) {
    unsigned sign = (h >> 15) & 1, exp = (h >> 10) & 31, mant = h & 1023;
    float v = exp == 0 ? std::ldexp((float)mant, -24) : exp == 31 ? 65504.0f : std::ldexp((float)(mant | 1024), (int)exp - 25);
    return sign ? -v : v;
}

/* Reads one texel of a Direct3D 11 texture (level `level`, at x, y) as four floats. */
bool read_texel(ID3D11Texture2D *tex, UINT level, UINT x, UINT y, float out[4]) {
    D3D11_TEXTURE2D_DESC td;
    tex->GetDesc(&td);
    D3D11_TEXTURE2D_DESC sd = {};
    sd.Width = sd.Height = sd.MipLevels = sd.ArraySize = 1;
    sd.Format = td.Format;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *staging = nullptr;
    if (FAILED(g_out.dev11->CreateTexture2D(&sd, nullptr, &staging))) return false;
    D3D11_BOX box = {x, y, 0, x + 1, y + 1, 1};
    g_out.ctx->CopySubresourceRegion(staging, 0, 0, 0, 0, tex, level, &box);
    D3D11_MAPPED_SUBRESOURCE m;
    bool ok = SUCCEEDED(g_out.ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m));
    if (ok) {
        if (td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT)
            for (int i = 0; i < 4; i++) out[i] = half_to_float(((const unsigned short *)m.pData)[i]);
        else if (td.Format == DXGI_FORMAT_R32G32B32A32_FLOAT)
            std::memcpy(out, m.pData, 4 * sizeof(float));
        else
            for (int i = 0; i < 4; i++) out[i] = ((const unsigned char *)m.pData)[i] / 255.0f;
        g_out.ctx->Unmap(staging, 0);
    }
    release(staging);
    return ok;
}

/* The pixels of a render target of the game's device, or an empty picture. */
image_file::Image read_pixels(IDirect3DDevice9 *dev, IDirect3DSurface9 *from) {
    D3DSURFACE_DESC d;
    from->GetDesc(&d);
    IDirect3DSurface9 *copy = nullptr;
    D3DLOCKED_RECT r;
    image_file::Image image;
    if (SUCCEEDED(dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &copy, nullptr)) &&
        SUCCEEDED(dev->GetRenderTargetData(from, copy)) && SUCCEEDED(copy->LockRect(&r, nullptr, D3DLOCK_READONLY))) {
        image = image_file::make(d.Width, d.Height);
        for (UINT y = 0; y < d.Height; y++) {
            const char *row = (const char *)r.pBits + y * r.Pitch;
            for (UINT x = 0; x < d.Width; x++)
                for (int c = 0; c < 4; c++)
                    image.at(x, y)[c] = d.Format == D3DFMT_A16B16G16R16F ? half_to_float(((const unsigned short *)row)[x * 4 + c])
                                                                         : ((const unsigned char *)row)[x * 4 + (c < 3 ? 2 - c : 3)] / 255.0f;
        }
        copy->UnlockRect();
    }
    release(copy);
    return image;
}

/* The rear-view mirror. The game draws the view behind the car into a texture of its own and then draws that texture over
 * the finished picture, before the rest of its HUD, as one triangle fan with positions from -1 to 1. We give it a better
 * target for the view, and draw our own picture of the view in its place, see mirror_picture.h. */
namespace mirror {
const uintptr_t kTexture = 0x00982A7C;         // IDirect3DTexture9 *
const uintptr_t kTarget = 0x00982A80;          // IDirect3DSurface9 *: level 0 of the texture, into which the game draws the view
const uintptr_t kDepth = 0x00982A84;           // IDirect3DSurface9 *: its depth buffer
const uintptr_t kCreateCall = 0x006BD810, kCreate = 0x006BCFA0; // creates the three, before the game fills its table of targets
const uintptr_t kCurrentEffect = 0x00982C80, kFilterEffect = 0x0093DEB8; // the effect of the current draw, and the colour filter's
const uintptr_t kSceneryCall = 0x006BFE5E, kChooseScenery = 0x004FAE40;  // sets which scenery a view shows
const uintptr_t kView = 0x00919730;            // the view of the mirror

/* A part of the picture, from 0 to 1 in both directions. */
struct Area {
    float left, top, right, bottom;
};
Area g_area = {};      // in this frame, empty without a mirror
Area g_last_area = {}; // where it was drawn last, for the log
unsigned g_frames = 0, g_filtered = 0; // frames with a mirror since the last report, and those with the colour filter

mirror_picture::Picture g_picture;
mirror_picture::Filter g_filter; // of this frame, when g_filter_known
bool g_filter_known = false;
bool g_drawing = false; // during our own draws

IDirect3DBaseTexture9 *game_texture() { return mw::g_game_known ? *(IDirect3DBaseTexture9 *volatile *)kTexture : nullptr; }

typedef void(__cdecl *CreateFn)();

/* In place of the game's call that creates the mirror: put our target and depth buffer in the place of the game's. The
 * game releases them before a reset like its own. Its texture stays, and we recognise the draw of the mirror by it. */
void __cdecl create_hook() {
    ((CreateFn)kCreate)();
    if (!g_settings.enabled || !mw::g_frame_on) return;
    IDirect3DSurface9 **target = (IDirect3DSurface9 **)kTarget, **depth = (IDirect3DSurface9 **)kDepth;
    D3DSURFACE_DESC d;
    if (!*target || !*depth || FAILED((*target)->GetDesc(&d))) return;
    if (!g_picture.create(*(IDirect3DDevice9 *volatile *)mw::kDevice, d.Width))
        return log_line("Rear-view mirror: the 16-bit target could not be created, so it stays as in the original game.");
    (*target)->Release();
    (*depth)->Release();
    *target = g_picture.target();
    *depth = g_picture.depth();
    (*target)->AddRef();
    (*depth)->AddRef();
}

typedef void(__cdecl *ChooseSceneryFn)(void *view, unsigned char *slot, unsigned flags);

/* With MirrorDetail, the mirror shows the scenery that the main view shows. The game otherwise gives it only the objects
 * and the simple models that it has for reflections. The flags are at 0x84 of the slot, and these are those of the main
 * view. Bits 0 and 2 stand for split screen and drag races, so they stay. */
void __cdecl choose_scenery_hook(void *view, unsigned char *slot, unsigned flags) {
    ((ChooseSceneryFn)kChooseScenery)(view, slot, flags);
    unsigned &chosen = *(unsigned *)(slot + 0x84);
    if ((uintptr_t)view == kView) chosen = (chosen & 0x5) | 0x6012;
}

void install() {
    if (!mw::g_game_known) return;
    if (!mw::redirect_call(kCreateCall, kCreate, (void *)create_hook))
        log_line("Rear-view mirror: its setup is not the one we know, so it stays as in the original game.");
    if (g_settings.mirror_detail)
        log_line("Rear-view mirror: the scenery of the main view %s.",
                 mw::redirect_call(kSceneryCall, kChooseScenery, (void *)choose_scenery_hook) ? "is on" : "could not be turned on");
}

void before_reset() {
    g_picture.release();
    release(g_filter.shader);
    release(g_filter.curves);
    g_filter_known = false;
}

/* Keeps the colour filter with its settings of this frame, when this pixel shader is the filter. */
void remember_filter(IDirect3DDevice9 *dev) {
    IDirect3DPixelShader9 *shader = nullptr;
    dev->GetPixelShader(&shader);
    if (!shader) return;
    if (shader != g_filter.shader) {
        const uint64_t hash = shader_code::hash_of(shader);
        if (hash != mirror_picture::kFilterHash) {
            static bool told = false;
            if (!told) log_line("Rear-view mirror: shown without the colour filter, because the filter is not the one we know (%016llX).", (unsigned long long)hash);
            told = true;
            return release(shader);
        }
        release(g_filter.shader);
        g_filter.shader = shader;
        shader->AddRef();
    }
    release(shader);
    release(g_filter.curves);
    dev->GetTexture(3, &g_filter.curves);
    dev->GetPixelShaderConstantF(0, g_filter.constants[0], 7);
    g_filter_known = g_filter.curves != nullptr;
}

/* After a DrawPrimitiveUP: when the game ran its colour filter on the world, keep it for the mirror. */
void after_draw_up(IDirect3DDevice9 *dev, UINT count) {
    if (count != 2 || !g_picture.ready() || !mw::g_game_known) return;
    const uintptr_t effect = *(volatile uintptr_t *)kCurrentEffect;
    if (effect && effect == *(volatile uintptr_t *)kFilterEffect) remember_filter(dev);
}

/* True when a DrawPrimitiveUP with this state draws `mirror_texture` into the frame. */
bool is_mirror(IDirect3DDevice9 *dev, IDirect3DBaseTexture9 *mirror_texture, D3DPRIMITIVETYPE type, UINT count) {
    if (!mw::g_frame_on || !mirror_texture || type != D3DPT_TRIANGLEFAN || count != 2) return false;
    IDirect3DBaseTexture9 *texture = nullptr;
    IDirect3DSurface9 *target = nullptr;
    dev->GetTexture(0, &texture);
    dev->GetRenderTarget(0, &target);
    const bool yes = texture == mirror_texture && target == mw::g_frame16;
    release(texture);
    release(target);
    return yes;
}

/* The area that the triangle fan covers, for a frame of this size. */
Area area_of(const void *vertices, UINT stride, UINT width, UINT height) {
    float left = 1, top = 1, right = -1, bottom = -1;
    for (UINT i = 0; i < 4; i++) {
        const float *position = (const float *)((const char *)vertices + i * stride);
        left = std::min(left, position[0]), right = std::max(right, position[0]);
        top = std::min(top, -position[1]), bottom = std::max(bottom, -position[1]);
    }
    /* Direct3D 9 places the centre of a pixel half a pixel further to the top left than Direct3D 11. */
    const float x = 0.5f / width, y = 0.5f / height;
    return {(left + 1) / 2 + x, (top + 1) / 2 + y, (right + 1) / 2 + x, (bottom + 1) / 2 + y};
}

/* Draws the game's triangle fan with `image` into `target`, in place of the texture of the game. The game's own shader
 * returns twice the brightness of the image, so we use ours. */
HRESULT draw_image(IDirect3DDevice9 *dev, IDirect3DSurface9 *target, IDirect3DTexture9 *image, const void *vertices, UINT stride) {
    if (target != mw::g_frame16) {
        dev->SetDepthStencilSurface(nullptr);
        dev->SetRenderTarget(0, target);
    }
    dev->SetTexture(0, image);
    dev->SetPixelShader(g_picture.plain_shader());
    mirror_picture::Picture::set_sampler(dev, 0);
    return dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, vertices, stride);
}

/* In place of the game's draw of the mirror. The mirror also goes into our copy of the world, with its light, and into the
 * copy of the picture before text and menus, so the HDR output shows it like the rest of the world. False when the game
 * must draw it itself. */
bool draw(IDirect3DDevice9 *dev, const void *vertices, UINT stride) {
    D3DSURFACE_DESC d;
    mw::g_frame16->GetDesc(&d);
    g_area = g_last_area = area_of(vertices, stride, d.Width, d.Height);
    g_frames++;
    if (!g_picture.ready()) return false;
    const UINT width = (UINT)std::lround((g_area.right - g_area.left) * d.Width), height = (UINT)std::lround((g_area.bottom - g_area.top) * d.Height);
    g_drawing = true;
    bool drawn = false;
    {
        mirror_picture::SavedState state(dev, g_picture.state());
        if (g_picture.make(dev, width, height, g_filter_known ? &g_filter : nullptr)) {
            g_filtered += g_filter_known;
            state.restore();
            drawn = SUCCEEDED(draw_image(dev, mw::g_frame16, g_picture.shown(), vertices, stride));
            if (g_scene_copied_before_bloom) draw_image(dev, g_scene.shared9_surface, g_picture.light(), vertices, stride);
            if (text_start::g_copied) draw_image(dev, g_before_text.shared9_surface, g_picture.shown(), vertices, stride);
        }
    }
    if (!drawn) {
        /* The game draws its own texture, so it needs the view. */
        IDirect3DSurface9 *level = nullptr;
        ((IDirect3DTexture9 *)game_texture())->GetSurfaceLevel(0, &level);
        if (level) dev->StretchRect(g_picture.target(), nullptr, level, nullptr, D3DTEXF_NONE);
        release(level);
    }
    g_drawing = false;
    return drawn;
}

/* At Present: the area of the mirror in this frame. */
Area take_area() {
    g_filter_known = false;
    return std::exchange(g_area, Area{});
}

/* After a draw into our target: log what the game really draws into, once and after every change. */
void log_target(IDirect3DDevice9 *dev, IDirect3DSurface9 *target) {
    static D3DVIEWPORT9 told = {};
    D3DVIEWPORT9 now = {};
    dev->GetViewport(&now);
    if (std::memcmp(&now, &told, sizeof now) == 0) return;
    told = now;
    D3DSURFACE_DESC colour = {}, z = {};
    target->GetDesc(&colour);
    IDirect3DSurface9 *depth = nullptr;
    dev->GetDepthStencilSurface(&depth);
    if (depth) depth->GetDesc(&z);
    release(depth);
    log_line("Rear-view mirror: the game draws into %ux%u, format %d, %d samples, with a depth buffer of %ux%u, format %d, %d samples. "
             "Viewport %lu %lu %lu %lu.",
             colour.Width, colour.Height, (int)colour.Format, (int)colour.MultiSampleType, z.Width, z.Height, (int)z.Format, (int)z.MultiSampleType,
             (unsigned long)now.X, (unsigned long)now.Y, (unsigned long)now.Width, (unsigned long)now.Height);
}
} // namespace mirror

/* The log line about the rear-view mirror: where it was drawn, and the picture and the HDR output at its centre. */
void report_mirror(int frame, Source &src) {
    const unsigned frames = std::exchange(mirror::g_frames, 0);
    if (!frames) return;
    const mirror::Area &a = mirror::g_last_area;
    const float x = (a.left + a.right) / 2, y = (a.top + a.bottom) / 2;
    float picture[4] = {}, out[4] = {};
    read_texel(src.shared11, 0, (UINT)(src.width * x), (UINT)(src.height * y), picture);
    ID3D11Texture2D *target = nullptr;
    if (SUCCEEDED(g_out.chain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void **)&target))) {
        D3D11_TEXTURE2D_DESC td;
        target->GetDesc(&td);
        read_texel(target, 0, (UINT)(td.Width * x), (UINT)(td.Height * y), out);
        release(target);
    }
    /* The picture is stored as blue, green, red. */
    log_line("Frame %d: rear-view mirror in %u frames since the last report, %u with the colour filter, from (%.3f %.3f) to (%.3f %.3f) of the "
             "picture; at its centre, picture %.3f %.3f %.3f, HDR output %.3f %.3f %.3f.",
             frame, frames, std::exchange(mirror::g_filtered, 0), a.left, a.top, a.right, a.bottom, picture[2], picture[1], picture[0], out[0], out[1],
             out[2]);
    if (!mirror::g_picture.light_surface()) return;
    const image_file::Image light = read_pixels(src.dev9, mirror::g_picture.light_surface());
    float brightest = 0;
    size_t above_white = 0;
    for (size_t i = 0; i < light.rgba.size(); i += 4) {
        const float top = std::max({light.rgba[i], light.rgba[i + 1], light.rgba[i + 2]});
        brightest = std::max(brightest, top);
        above_white += top > 1;
    }
    log_line("Frame %d: rear-view mirror shown in %ux%u; brightest light %.3f, %.2f %% of it above white.", frame, light.width, light.height, brightest,
             light.rgba.empty() ? 0.0 : 400.0 * above_white / light.rgba.size());
}

/* For a few frames, the log gets the state of the game and of each step, so one run tells what happened. */
void report(int frame, Source &src, ID3D11ShaderResourceView *scene) {
    RECT r = {};
    GetClientRect(g_out.window, &r);
    float picture[4] = {}, out[4] = {}, centre_scene[4] = {}, mid[4] = {}, high[4] = {};
    read_texel(src.shared11, 0, src.width / 2, src.height / 2, picture);
    ID3D11Texture2D *target = nullptr;
    if (SUCCEEDED(g_out.chain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void **)&target))) {
        D3D11_TEXTURE2D_DESC td;
        target->GetDesc(&td);
        read_texel(target, 0, td.Width / 2, td.Height / 2, out);
        release(target);
    }
    D3DSURFACE_DESC sd = {};
    if (IDirect3DSurface9 *game_scene = mw::scene_surface()) game_scene->GetDesc(&sd);
    log_line("Frame %d: window %ldx%ld, mode %d, scene drawing %d, bloom %d, visual treatment %d, scene format %d.", frame, r.right,
             r.bottom, g_settings.mode, mw::read_int(mw::kSceneEnabled), mw::read_int(mw::kOverBright),
             mw::read_int(mw::kVisualTreatment), (int)sd.Format);
    if (scene && g_scene.tex11 && g_out.ratio) {
        read_texel(g_scene.tex11, 0, g_scene.width / 2, g_scene.height / 2, centre_scene);
        read_texel(g_out.ratio, g_out.ratio_mips - 1, 0, 0, mid);
        read_texel(g_out.ratio_high, g_out.ratio_mips - 1, 0, 0, high);
        float fit[4] = {}, all[4] = {};
        read_texel(g_out.fit[g_out.fit_current], 0, 0, 0, fit);
        read_texel(g_out.ratio_all, g_out.ratio_mips - 1, 0, 0, all);
        log_line("Frame %d: real HDR: curve exponent %.3f, log c %.3f, world value shown as white %.3f; midtones share %.3f, bright areas share %.4f; "
                 "unusable scene pixels %.5f, negative %.5f; scene centre %.3f %.3f %.3f.",
                 frame, fit[1], fit[0], fit[1] > 0 ? std::exp(-fit[0] / std::max(fit[1], 0.5f)) : 0.0f, mid[2], high[2], all[3], high[3],
                 centre_scene[0], centre_scene[1], centre_scene[2]);
    }
    log_line("Frame %d: picture centre %.3f %.3f %.3f; HDR output centre %.3f %.3f %.3f (1.0 = 80 nits).", frame, picture[0], picture[1],
             picture[2], out[0], out[1], out[2]);
    if (text_start::g_frames_copied || text_start::g_frames_estimated)
        log_line("Frame %d: highlight colour from the scene since the last report: text and menus found by comparing in %u frames, by estimate in %u.",
                 frame, std::exchange(text_start::g_frames_copied, 0), std::exchange(text_start::g_frames_estimated, 0));
    report_mirror(frame, src);
    rain_spray::Counts spray = rain_spray::take_counts();
    if (spray.splash || spray.mist || spray.unreadable || spray.failed)
        log_line("Frame %d: rain spray since the last report: %u splash draws and %u mist draws limited to %.2f, %u mist draws left alone, "
                 "%u unreadable images, %u without our shader.",
                 frame, spray.splash, spray.mist, g_settings.spray_brightness, spray.mist_left_alone, spray.unreadable, spray.failed);
}

/* Draws the label text with GDI into a texture sized for the text and for a picture of this size. */
bool draw_label_text(UINT picture_width, UINT picture_height) {
    const label_text::Size size = label_text::measure(g_out.label_text, (int)picture_width, (int)picture_height);
    const UINT w = (UINT)size.width, h = (UINT)size.height;
    if (!g_out.label || g_out.label_width != w || g_out.label_height != h) {
        release(g_out.label_view);
        release(g_out.label);
        D3D11_TEXTURE2D_DESC d = {};
        d.Width = w;
        d.Height = h;
        d.MipLevels = d.ArraySize = 1;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        d.MiscFlags = D3D11_RESOURCE_MISC_GDI_COMPATIBLE;
        if (FAILED(g_out.dev11->CreateTexture2D(&d, nullptr, &g_out.label)) ||
            FAILED(g_out.dev11->CreateShaderResourceView(g_out.label, nullptr, &g_out.label_view))) {
            release(g_out.label);
            return false;
        }
        g_out.label_width = w;
        g_out.label_height = h;
    }
    IDXGISurface1 *surface = nullptr;
    HDC dc = nullptr;
    if (FAILED(g_out.label->QueryInterface(__uuidof(IDXGISurface1), (void **)&surface)) || FAILED(surface->GetDC(TRUE, &dc))) {
        release(surface);
        return false;
    }
    label_text::draw(dc, g_out.label_text, size);
    surface->ReleaseDC(nullptr);
    surface->Release();
    return true;
}

/* Draws the label over the picture in the top left corner while it is shown. */
void draw_label(ID3D11RenderTargetView *rtv, UINT width, UINT height) {
    if (!g_out.label_text[0] || (LONG)(GetTickCount() - g_out.label_until) >= 0) return;
    if (!g_out.label_drawn) {
        g_out.ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ID3D11ShaderResourceView *none[5] = {};
        g_out.ctx->PSSetShaderResources(0, 5, none);
        if (!draw_label_text(width, height)) return;
        g_out.label_drawn = true;
    }
    float margin = (float)g_out.label_height * 0.5f;
    D3D11_VIEWPORT vp = {margin, margin, (float)g_out.label_width, (float)g_out.label_height, 0, 1};
    g_out.ctx->OMSetRenderTargets(1, &rtv, nullptr);
    g_out.ctx->OMSetBlendState(g_out.label_blend, nullptr, 0xffffffff);
    g_out.ctx->RSSetViewports(1, &vp);
    g_out.ctx->PSSetShader(g_out.ps_label, nullptr, 0);
    g_out.ctx->PSSetShaderResources(0, 1, &g_out.label_view);
    g_out.ctx->Draw(3, 0);
    g_out.ctx->OMSetBlendState(nullptr, nullptr, 0xffffffff);
    ID3D11ShaderResourceView *none = nullptr;
    g_out.ctx->PSSetShaderResources(0, 1, &none);
}

/* Draws the HDR output into the swap chain's buffer, with the highlights from the scene (mode 1) or by expanding the
 * SDR picture (mode 0). */
bool draw_output(Source &s, ID3D11ShaderResourceView *scene, ID3D11ShaderResourceView *before_text, const mirror::Area &mirror_area,
                 int mode) {
    ID3D11ShaderResourceView *frame = s.shared_view;
    ID3D11Texture2D *target = nullptr;
    HRESULT hr = g_out.chain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void **)&target);
    if (FAILED(hr)) return fail("getting the swap chain buffer", hr), false;
    ID3D11RenderTargetView *rtv = nullptr;
    hr = g_out.dev11->CreateRenderTargetView(target, nullptr, &rtv);
    D3D11_TEXTURE2D_DESC td;
    target->GetDesc(&td);
    target->Release();
    if (FAILED(hr)) return fail("creating the render target view", hr), false;

    D3D11_MAPPED_SUBRESOURCE mapped;
    if (SUCCEEDED(g_out.ctx->Map(g_out.tone, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        float *tone = (float *)mapped.pData;
        tone[0] = g_paper_nits / 80.0f;
        tone[1] = g_peak_nits / 80.0f;
        tone[2] = g_settings.highlight_power;
        tone[3] = scene ? 1.0f : 0.0f;
        tone[4] = (float)(g_out.ratio_mips ? g_out.ratio_mips - 1 : 0);
        tone[5] = (float)mode;
        /* How much of a new fit to take this frame: a time constant of half a second, whatever the frame rate. */
        LARGE_INTEGER now, frequency;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&frequency);
        double seconds = g_out.last_fit_time.QuadPart ? (double)(now.QuadPart - g_out.last_fit_time.QuadPart) / frequency.QuadPart : 1.0;
        g_out.last_fit_time = now;
        tone[6] = (float)(1.0 - std::exp(-std::min(seconds, 1.0) / 0.5));
        tone[7] = g_settings.sunlit_limit ? g_settings.sunlit_boost : 1.0f;
        tone[8] = g_settings.scene_colour ? 1.0f : 0.0f;
        tone[9] = g_settings.saturation;
        tone[10] = g_settings.shadow_depth;
        tone[11] = g_settings.stretch_mix;
        tone[12] = before_text ? 1.0f : 0.0f;
        tone[13] = tone[14] = tone[15] = 0.0f;
        tone[16] = mirror_area.left;
        tone[17] = mirror_area.top;
        tone[18] = mirror_area.right;
        tone[19] = mirror_area.bottom;
        g_out.ctx->Unmap(g_out.tone, 0);
    }
    g_out.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_out.ctx->IASetInputLayout(nullptr);
    g_out.ctx->VSSetShader(g_out.vs, nullptr, 0);
    g_out.ctx->PSSetSamplers(0, 1, &g_out.sampler);
    g_out.ctx->PSSetConstantBuffers(0, 1, &g_out.tone);
    if (scene && mode == MODE_SCENE) {
        /* The ratios of the finished picture to the scene, averaged down to one pixel. */
        D3D11_VIEWPORT rvp = {0, 0, 256, 128, 0, 1};
        ID3D11ShaderResourceView *inputs[2] = {frame, scene};
        ID3D11RenderTargetView *targets[3] = {g_out.ratio_rtv, g_out.ratio_high_rtv, g_out.ratio_all_rtv};
        g_out.ctx->OMSetRenderTargets(3, targets, nullptr);
        g_out.ctx->RSSetViewports(1, &rvp);
        g_out.ctx->PSSetShader(g_out.ps_ratio, nullptr, 0);
        g_out.ctx->PSSetShaderResources(0, 2, inputs);
        g_out.ctx->Draw(3, 0);
        g_out.ctx->OMSetRenderTargets(0, nullptr, nullptr);
        g_out.ctx->GenerateMips(g_out.ratio_view);
        g_out.ctx->GenerateMips(g_out.ratio_high_view);
        g_out.ctx->GenerateMips(g_out.ratio_all_view);
        /* Blend the new fit into the last one: read fit[current], write fit[other], then swap. */
        int other = 1 - g_out.fit_current;
        D3D11_VIEWPORT fvp = {0, 0, 1, 1, 0, 1};
        ID3D11ShaderResourceView *fit_inputs[5] = {nullptr, nullptr, g_out.ratio_view, g_out.ratio_high_view, g_out.fit_view[g_out.fit_current]};
        g_out.ctx->OMSetRenderTargets(1, &g_out.fit_rtv[other], nullptr);
        g_out.ctx->RSSetViewports(1, &fvp);
        g_out.ctx->PSSetShader(g_out.ps_fit, nullptr, 0);
        g_out.ctx->PSSetShaderResources(0, 5, fit_inputs);
        g_out.ctx->Draw(3, 0);
        g_out.ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ID3D11ShaderResourceView *none5[5] = {};
        g_out.ctx->PSSetShaderResources(0, 5, none5);
        g_out.fit_current = other;
    }
    D3D11_VIEWPORT vp = {0, 0, (float)td.Width, (float)td.Height, 0, 1};
    g_out.ctx->OMSetRenderTargets(1, &rtv, nullptr);
    g_out.ctx->RSSetViewports(1, &vp);
    g_out.ctx->PSSetShader(g_out.ps, nullptr, 0);
    ID3D11ShaderResourceView *inputs[6] = {frame, scene, scene ? g_out.ratio_view : nullptr,
                                            scene ? g_out.ratio_high_view : nullptr, g_out.fit_view[g_out.fit_current], before_text};
    g_out.ctx->PSSetShaderResources(0, 6, inputs);
    g_out.ctx->Draw(3, 0);
    ID3D11ShaderResourceView *none[6] = {};
    g_out.ctx->PSSetShaderResources(0, 6, none);
    draw_label(rtv, td.Width, td.Height);
    rtv->Release();
    return true;
}

/* Shows the mode over the picture. "Real" when the player picked it but the game has no 16-bit float scene shows
 * what is actually used. */
void announce_mode() {
    show_label(g_settings.mode == MODE_OFF       ? "HDR: Off"
               : g_settings.mode == MODE_STRETCH ? "HDR: Stretched"
               : mw::g_frame_on                  ? "HDR: Real"
                                                 : "HDR: Real not available, stretched");
}

void announce_brightness() {
    char text[96];
    std::snprintf(text, sizeof text, "HDR: paper white %.0f nits, peak %.0f nits", g_paper_nits, g_peak_nits);
    show_label(text);
}

/* Settings that the player changes in the game, through the ASI Settings interface
 * (github.com/ThirteenAG/FusionFixUtils, asi_settings): Fusion Fix's "Plugins" options page shows them. settings.json
 * and text.en.json, built into this plugin as resources, describe them; the ids, ranges and defaults there must match
 * this table. We keep the values in AppRecipes.HdrOutput.NFSMW.ini, so the description marks them "storage": "native"
 * and editors outside the game leave the ini alone. */
namespace menu {
enum class Kind { Int, Float, Bool };

struct Setting {
    const char *key; // the key in [HDR]; the id is "HDR.<key>"
    Kind kind;
    float min, max;
    int decimals;    // of a Float in the ini and the interface
    void *target;
};

const Setting kTable[] = {
    {"Mode", Kind::Int, 0, 3, 0, &g_settings.mode},
    {"PaperWhiteNits", Kind::Float, 0, 1000, 0, &g_settings.paper_white_nits},
    {"PeakNits", Kind::Float, 0, 4000, 0, &g_settings.peak_nits},
    {"SceneColour", Kind::Bool, 0, 1, 0, &g_settings.scene_colour},
    {"Saturation", Kind::Float, 0, 1, 2, &g_settings.saturation},
    {"ShadowDepth", Kind::Float, 0, 1, 2, &g_settings.shadow_depth},
    {"StretchMix", Kind::Float, 0, 1, 2, &g_settings.stretch_mix},
    {"SprayBrightness", Kind::Float, 0.1f, 1, 2, &g_settings.spray_brightness},
    {"SunlitLimit", Kind::Bool, 0, 1, 0, &g_settings.sunlit_limit},
    {"SunlitBoost", Kind::Float, 0, 1, 2, &g_settings.sunlit_boost},
    {"UpgradeScene", Kind::Bool, 0, 1, 0, &g_settings.upgrade_scene},
    {"HighlightPower", Kind::Float, 1, 8, 1, &g_settings.highlight_power},
};

const Setting *find(const char *id) {
    if (!id || _strnicmp(id, "HDR.", 4) != 0) return nullptr;
    for (const Setting &s : kTable)
        if (_stricmp(id + 4, s.key) == 0) return &s;
    return nullptr;
}

void format(const Setting &s, char *text, size_t size) {
    if (s.kind == Kind::Bool) std::snprintf(text, size, "%d", *(bool *)s.target ? 1 : 0);
    else if (s.kind == Kind::Int) std::snprintf(text, size, "%d", *(int *)s.target);
    else std::snprintf(text, size, "%.*f", s.decimals, *(float *)s.target);
}

struct Subscriber {
    int32_t token;
    AsiSettingsChanged callback;
    void *context;
};
Subscriber g_subscribers[8];
int32_t g_next_token = 1;

void notify(const char *id) {
    for (const Subscriber &s : g_subscribers)
        if (s.token) s.callback(s.context, id);
}

int32_t ASI_SETTINGS_CALL get(const char *id, char *value, uint32_t size) {
    const Setting *s = find(id);
    if (!s) return ASI_SETTINGS_UNKNOWN_ID;
    char text[32];
    format(*s, text, sizeof text);
    if (value && size) std::snprintf(value, size, "%s", text);
    return (int32_t)std::strlen(text);
}

int32_t ASI_SETTINGS_CALL set(const char *id, const char *value) {
    const Setting *s = find(id);
    if (!s || !value) return s ? ASI_SETTINGS_INVALID_VALUE : ASI_SETTINGS_UNKNOWN_ID;
    char *end = nullptr;
    float v = std::strtof(value, &end);
    if (end == value || !std::isfinite(v) || v < s->min || v > s->max) return ASI_SETTINGS_INVALID_VALUE;
    if (s->kind == Kind::Int && (v != std::floor(v) || (s->target == &g_settings.mode && v == 2))) return ASI_SETTINGS_INVALID_VALUE;
    if (s->kind == Kind::Bool && v != 0 && v != 1) return ASI_SETTINGS_INVALID_VALUE;
    if (s->kind == Kind::Bool) *(bool *)s->target = v != 0;
    else if (s->kind == Kind::Int) *(int *)s->target = (int)v;
    else *(float *)s->target = v;
    apply_brightness();
    char text[32], ini[MAX_PATH];
    format(*s, text, sizeof text);
    std::snprintf(ini, sizeof ini, "%sAppRecipes.HdrOutput.NFSMW.ini", g_dir);
    bool written = WritePrivateProfileStringA("HDR", s->key, text, ini) != 0;
    log_line("Settings: %s = %s, changed in the game%s.", s->key, text, written ? "" : " (could not write the ini)");
    if (s->target == &g_settings.mode) announce_mode();
    else if (s->target == &g_settings.paper_white_nits || s->target == &g_settings.peak_nits) announce_brightness();
    else if (s->target == &g_settings.scene_colour)
        show_label(g_settings.scene_colour ? "Highlight colour: from the scene" : "Highlight colour: from the picture");
    else if (s->target == &g_settings.stretch_mix) {
        char label[96];
        std::snprintf(label, sizeof label, "Stretched share: %.0f%%", g_settings.stretch_mix * 100);
        show_label(label);
    } else if (s->target == &g_settings.sunlit_limit || s->target == &g_settings.sunlit_boost) {
        char label[96];
        if (g_settings.sunlit_limit) std::snprintf(label, sizeof label, "Calm sunlit surfaces: ON, boost %.0f%%", g_settings.sunlit_boost * 100);
        else std::snprintf(label, sizeof label, "Calm sunlit surfaces: OFF");
        show_label(label);
    } else if (s->target == &g_settings.spray_brightness) {
        char label[96];
        std::snprintf(label, sizeof label, "Rain spray brightness: %.0f%%", g_settings.spray_brightness * 100);
        show_label(label);
    } else if (s->target == &g_settings.saturation || s->target == &g_settings.shadow_depth) {
        char label[96];
        if (s->target == &g_settings.saturation) std::snprintf(label, sizeof label, "Saturation: %.0f%%", g_settings.saturation * 100);
        else std::snprintf(label, sizeof label, "Shadow depth: %.1f", g_settings.shadow_depth);
        show_label(label);
    }
    notify(id);
    return ASI_SETTINGS_OK;
}

int32_t ASI_SETTINGS_CALL subscribe(AsiSettingsChanged callback, void *context) {
    if (!callback) return ASI_SETTINGS_INVALID_VALUE;
    for (Subscriber &s : g_subscribers)
        if (!s.token) return s = {g_next_token++, callback, context}, s.token;
    return ASI_SETTINGS_INTERNAL;
}

int32_t ASI_SETTINGS_CALL unsubscribe(int32_t token) {
    for (Subscriber &s : g_subscribers)
        if (s.token == token) return s = {}, ASI_SETTINGS_OK;
    return ASI_SETTINGS_UNKNOWN_ID;
}

int32_t ASI_SETTINGS_CALL reload() {
    read_settings();
    apply_brightness();
    for (const Setting &s : kTable) {
        char id[40];
        std::snprintf(id, sizeof id, "HDR.%s", s.key);
        notify(id);
    }
    return ASI_SETTINGS_OK;
}

/* The mode the player picked can be "Real" while no 16-bit float scene exists; the reason is given here. */
int32_t ASI_SETTINGS_CALL get_state(const char *id, char *reason, uint32_t size) {
    const Setting *s = find(id);
    if (!s) return ASI_SETTINGS_UNKNOWN_ID;
    const char *text = "";
    if (s->target == &g_settings.mode && g_settings.mode == MODE_SCENE && !mw::g_frame_on)
        text = "Real HDR is not available now, so the picture is stretched; the log says why.";
    if (reason && size) std::snprintf(reason, size, "%s", text);
    return 0;
}

const AsiSettingsApi kApi = {sizeof(AsiSettingsApi), ASI_SETTINGS_VERSION, "AppRecipes.HdrOutput.NFSMW", get, set, nullptr, nullptr,
                             subscribe, unsubscribe, reload, get_state};
} // namespace menu

/* The toggle key cycles: highlights from the scene, stretched picture, off. Off shows the finished SDR picture
 * unchanged at paper white. (Handing the window back to Direct3D 9 left the picture frozen: once a flip swap chain was
 * on the window, Direct3D 9's frames no longer reached the screen.) The menu page shows the mode. */
void toggle() {
    if (g_settings.mode == MODE_OFF) g_settings.mode = MODE_SCENE, log_line("Toggle key: HDR real, from the scene.");
    else if (g_settings.mode == MODE_SCENE) g_settings.mode = MODE_STRETCH, log_line("Toggle key: HDR stretched.");
    else g_settings.mode = MODE_OFF, log_line("Toggle key: HDR off, the picture as without HDR.");
    announce_mode();
    menu::notify("HDR.Mode");
}

/* True once when `key` goes down while the game window is in front. `was_down` keeps the key's last state. */
bool pressed(int key, bool &was_down) {
    bool down = (GetAsyncKeyState(key) & 0x8000) != 0;
    if (down == was_down) return false;
    was_down = down;
    return down && g_out.window && GetForegroundWindow() == GetAncestor(g_out.window, GA_ROOT);
}

/* Sets a float setting to the next of `steps` after its value, back to the first after the last. */
void step(const char *id, float value, const float *steps, int count) {
    int next = 0;
    while (next < count && steps[next] <= value + 1e-3f) next++;
    char text[16];
    std::snprintf(text, sizeof text, "%.2f", steps[next < count ? next : 0]);
    menu::set(id, text);
}

void *hook_code(void *function, void *hook);

/* Draw capture, for finding which draw call of the game gives a pixel a wrong value. The capture key (F6) records
 * the next frame: after every draw call into the game's scene, its multisampled render target or the back buffer, we
 * read five pixels (the centre of the screen and four points a tenth of the screen around it) and log each draw that
 * changes one of them, with the new value and the draw's state: blend, alpha test, colour write, shaders, the
 * textures of stages 0 to 3 and the pixel shader constants c0 to c7. Each pixel and vertex shader involved is saved
 * as a file of its bytecode in scripts\HdrCapture, to be disassembled afterwards. The HDR output and the pictures of the
 * rear-view mirror are saved there too. Reading back each draw stalls the frame, once. */
namespace capture {
typedef HRESULT(STDMETHODCALLTYPE *DrawPrimitiveFn)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, UINT);
typedef HRESULT(STDMETHODCALLTYPE *DrawIndexedPrimitiveFn)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
typedef HRESULT(STDMETHODCALLTYPE *DrawPrimitiveUPFn)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, const void *, UINT);
typedef HRESULT(STDMETHODCALLTYPE *DrawIndexedPrimitiveUPFn)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, UINT, UINT, const void *, D3DFORMAT,
                                                             const void *, UINT);
enum { VT_DRAW_PRIMITIVE = 81, VT_DRAW_INDEXED_PRIMITIVE = 82, VT_DRAW_PRIMITIVE_UP = 83, VT_DRAW_INDEXED_PRIMITIVE_UP = 84 };
DrawPrimitiveFn g_draw;
DrawIndexedPrimitiveFn g_draw_indexed;
DrawPrimitiveUPFn g_draw_up;
DrawIndexedPrimitiveUPFn g_draw_indexed_up;

bool g_requested = false, g_active = false;
FILE *g_file = nullptr;
int g_draws = 0, g_lines = 0;
const int kPoints = 5;
const float kPointX[kPoints] = {0.5f, 0.4f, 0.6f, 0.5f, 0.5f}, kPointY[kPoints] = {0.5f, 0.5f, 0.5f, 0.4f, 0.6f};
struct Last {
    IDirect3DSurface9 *target;
    float value[kPoints][4];
    bool seen[kPoints];
};
Last g_last[4];
void *g_saved_shaders[64];
int g_saved_count = 0;
IDirect3DSurface9 *g_one[2] = {}, *g_sys[2] = {}; // 1x1 render target and system memory copy: [0] 16-bit float, [1] 8-bit

/* The value of one pixel of a render target, through a 1x1 copy. */
bool read_pixel(IDirect3DDevice9 *dev, IDirect3DSurface9 *target, const D3DSURFACE_DESC &d, UINT x, UINT y, float out[4]) {
    int kind = d.Format == D3DFMT_A16B16G16R16F ? 0 : (d.Format == D3DFMT_A8R8G8B8 || d.Format == D3DFMT_X8R8G8B8) ? 1 : -1;
    if (kind < 0) return false;
    D3DFORMAT format = kind == 0 ? D3DFMT_A16B16G16R16F : D3DFMT_A8R8G8B8;
    if (!g_one[kind] && FAILED(dev->CreateRenderTarget(1, 1, format, D3DMULTISAMPLE_NONE, 0, FALSE, &g_one[kind], nullptr))) return false;
    if (!g_sys[kind] && FAILED(dev->CreateOffscreenPlainSurface(1, 1, format, D3DPOOL_SYSTEMMEM, &g_sys[kind], nullptr))) return false;
    RECT r = {(LONG)x, (LONG)y, (LONG)x + 1, (LONG)y + 1};
    if (FAILED(dev->StretchRect(target, &r, g_one[kind], nullptr, D3DTEXF_NONE)) || FAILED(dev->GetRenderTargetData(g_one[kind], g_sys[kind])))
        return false;
    D3DLOCKED_RECT lr;
    if (FAILED(g_sys[kind]->LockRect(&lr, nullptr, D3DLOCK_READONLY))) return false;
    if (kind == 0) {
        const unsigned short *h = (const unsigned short *)lr.pBits;
        for (int i = 0; i < 4; i++) out[i] = half_to_float(h[i]);
    } else {
        const unsigned char *b = (const unsigned char *)lr.pBits; // B G R A
        out[0] = b[2] / 255.0f, out[1] = b[1] / 255.0f, out[2] = b[0] / 255.0f, out[3] = b[3] / 255.0f;
    }
    g_sys[kind]->UnlockRect();
    return true;
}

/* Saves the bytecode of a shader once, as scripts\HdrCapture\<ps|vs>_<pointer>.bin. */
void save_shader(void *shader, bool pixel) {
    if (!shader) return;
    for (int i = 0; i < g_saved_count; i++)
        if (g_saved_shaders[i] == shader) return;
    if (g_saved_count < 64) g_saved_shaders[g_saved_count++] = shader;
    UINT size = 0;
    HRESULT hr = pixel ? ((IDirect3DPixelShader9 *)shader)->GetFunction(nullptr, &size) : ((IDirect3DVertexShader9 *)shader)->GetFunction(nullptr, &size);
    if (FAILED(hr) || !size) return;
    void *code = std::malloc(size);
    hr = pixel ? ((IDirect3DPixelShader9 *)shader)->GetFunction(code, &size) : ((IDirect3DVertexShader9 *)shader)->GetFunction(code, &size);
    char path[MAX_PATH];
    std::snprintf(path, sizeof path, "%sHdrCapture", g_dir);
    CreateDirectoryA(path, nullptr);
    std::snprintf(path, sizeof path, "%sHdrCapture\\%s_%p.bin", g_dir, pixel ? "ps" : "vs", shader);
    if (SUCCEEDED(hr))
        if (FILE *f = std::fopen(path, "wb")) std::fwrite(code, 1, size, f), std::fclose(f);
    std::free(code);
}

const char *target_name(IDirect3DDevice9 *dev, IDirect3DSurface9 *target) {
    if (mw::g_frame_on && target == mw::g_frame16) return "16-bit frame";
    if (target == mw::scene_surface()) return "scene";
    if (mw::g_game_known && target == *(IDirect3DSurface9 *volatile *)0x0093E7B8) return "scene MSAA";
    IDirect3DSurface9 *back = nullptr;
    bool is_back = SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back)) && back == target;
    release(back);
    return is_back ? "back buffer" : nullptr;
}

/* Draws into the device's back buffer since the last Present, while the game's frame goes to our 16-bit target. */
int g_back_buffer_draws = 0;

int take_back_buffer_draws() { return std::exchange(g_back_buffer_draws, 0); }

/* After a draw: count it when it went to the device's back buffer, and in a capture log it when it changed one of the
 * five pixels. */
void after_draw(IDirect3DDevice9 *dev, const char *call, UINT count) {
    if (mw::g_frame_on) {
        IDirect3DSurface9 *now = nullptr;
        if (SUCCEEDED(dev->GetRenderTarget(0, &now)) && now == mw::g_real_back) g_back_buffer_draws++;
        if (now && now == mirror::g_picture.target()) mirror::log_target(dev, now);
        release(now);
    }
    if (!g_active || !g_file) return;
    g_draws++;
    IDirect3DSurface9 *target = nullptr;
    if (FAILED(dev->GetRenderTarget(0, &target)) || !target) return;
    const char *name = target_name(dev, target);
    D3DSURFACE_DESC d;
    target->GetDesc(&d);
    Last *last = nullptr;
    for (Last &l : g_last)
        if (l.target == target || (!l.target && !last)) last = &l;
    if (!name || !last || g_lines > 3000) return release(target);
    last->target = target;
    char changed[512] = "";
    int n = 0;
    for (int p = 0; p < kPoints; p++) {
        float v[4];
        if (!read_pixel(dev, target, d, (UINT)(d.Width * kPointX[p]), (UINT)(d.Height * kPointY[p]), v)) {
            static int told = 0;
            if (told++ < 5) std::fprintf(g_file, "draw %d: could not read %s (%ux%u format %d, multisample %d)\n", g_draws, name, d.Width, d.Height,
                                         (int)d.Format, (int)d.MultiSampleType);
            continue;
        }
        bool differs = !last->seen[p];
        for (int i = 0; i < 4; i++) differs |= std::fabs(v[i] - last->value[p][i]) > 1e-4f;
        if (!differs) continue;
        n += std::snprintf(changed + n, sizeof changed - n, " p%d %s(%.4f %.4f %.4f a%.3f)", p, last->seen[p] ? "" : "first ", v[0], v[1], v[2], v[3]);
        std::memcpy(last->value[p], v, sizeof v);
        last->seen[p] = true;
    }
    if (n) {
        DWORD blend, src, dst, op, sep, atest, aref, afunc, cwrite, srgb, z, zwrite;
        dev->GetRenderState(D3DRS_ALPHABLENDENABLE, &blend);
        dev->GetRenderState(D3DRS_SRCBLEND, &src);
        dev->GetRenderState(D3DRS_DESTBLEND, &dst);
        dev->GetRenderState(D3DRS_BLENDOP, &op);
        dev->GetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, &sep);
        dev->GetRenderState(D3DRS_ALPHATESTENABLE, &atest);
        dev->GetRenderState(D3DRS_ALPHAREF, &aref);
        dev->GetRenderState(D3DRS_ALPHAFUNC, &afunc);
        dev->GetRenderState(D3DRS_COLORWRITEENABLE, &cwrite);
        dev->GetRenderState(D3DRS_SRGBWRITEENABLE, &srgb);
        dev->GetRenderState(D3DRS_ZENABLE, &z);
        dev->GetRenderState(D3DRS_ZWRITEENABLE, &zwrite);
        IDirect3DPixelShader9 *ps = nullptr;
        IDirect3DVertexShader9 *vs = nullptr;
        dev->GetPixelShader(&ps);
        dev->GetVertexShader(&vs);
        save_shader(ps, true);
        save_shader(vs, false);
        char textures[256] = "";
        int t = 0;
        for (DWORD stage = 0; stage < 4; stage++) {
            IDirect3DBaseTexture9 *base = nullptr;
            IDirect3DTexture9 *tex = nullptr;
            D3DSURFACE_DESC td = {};
            if (SUCCEEDED(dev->GetTexture(stage, &base)) && base && SUCCEEDED(base->QueryInterface(__uuidof(IDirect3DTexture9), (void **)&tex)))
                tex->GetLevelDesc(0, &td);
            t += std::snprintf(textures + t, sizeof textures - t, " t%lu=%p(%ux%u f%d)", (unsigned long)stage, (void *)base, td.Width, td.Height,
                               (int)td.Format);
            release(tex);
            release(base);
        }
        float c[8][4] = {};
        if (ps) dev->GetPixelShaderConstantF(0, &c[0][0], 8);
        std::fprintf(g_file, "draw %d %s(%u) into %s:%s\n  blend %lu src %lu dst %lu op %lu separate %lu, alpha test %lu ref %lu func %lu, "
                             "colour write %lX, sRGB write %lu, z %lu write %lu, ps %p vs %p,%s\n",
                     g_draws, call, count, name, changed, blend, src, dst, op, sep, atest, aref, afunc, cwrite, srgb, z, zwrite, (void *)ps, (void *)vs,
                     textures);
        std::fprintf(g_file, "  ps c0-c7:");
        for (int i = 0; i < 8; i++) std::fprintf(g_file, " (%.3f %.3f %.3f %.3f)", c[i][0], c[i][1], c[i][2], c[i][3]);
        std::fputc('\n', g_file);
        g_lines += 3;
        release(ps);
        release(vs);
    }
    release(target);
}

/* The limit of the rain spray for one draw call. With HDR off the spray is only cut at white, as without the add-on. */
struct LimitSpray : rain_spray::Draw {
    explicit LimitSpray(IDirect3DDevice9 *dev) : Draw(dev, mw::g_frame_on, g_settings.mode == MODE_OFF ? 1.0f : g_settings.spray_brightness) {}
};

HRESULT STDMETHODCALLTYPE draw_hook(IDirect3DDevice9 *dev, D3DPRIMITIVETYPE type, UINT start, UINT count) {
    LimitSpray limit(dev);
    HRESULT hr = g_draw(dev, type, start, count);
    after_draw(dev, "DrawPrimitive", count);
    return hr;
}
HRESULT STDMETHODCALLTYPE draw_indexed_hook(IDirect3DDevice9 *dev, D3DPRIMITIVETYPE type, INT base, UINT min, UINT vertices, UINT start, UINT count) {
    LimitSpray limit(dev);
    HRESULT hr = g_draw_indexed(dev, type, base, min, vertices, start, count);
    after_draw(dev, "DrawIndexedPrimitive", count);
    return hr;
}
HRESULT STDMETHODCALLTYPE draw_up_hook(IDirect3DDevice9 *dev, D3DPRIMITIVETYPE type, UINT count, const void *data, UINT stride) {
    if (mirror::g_drawing) return g_draw_up(dev, type, count, data, stride);
    if (mirror::is_mirror(dev, mirror::game_texture(), type, count) && mirror::draw(dev, data, stride)) return S_OK;
    LimitSpray limit(dev);
    HRESULT hr = g_draw_up(dev, type, count, data, stride);
    after_draw(dev, "DrawPrimitiveUP", count);
    if (SUCCEEDED(hr)) {
        text_start::after_draw_up(dev, count);
        mirror::after_draw_up(dev, count);
    }
    return hr;
}
HRESULT STDMETHODCALLTYPE draw_indexed_up_hook(IDirect3DDevice9 *dev, D3DPRIMITIVETYPE type, UINT min, UINT vertices, UINT count, const void *indices,
                                               D3DFORMAT format, const void *data, UINT stride) {
    LimitSpray limit(dev);
    HRESULT hr = g_draw_indexed_up(dev, type, min, vertices, count, indices, format, data, stride);
    after_draw(dev, "DrawIndexedPrimitiveUP", count);
    return hr;
}

/* The draw methods are hooked in their code: d3d9.dll keeps a method table per device and may give a device another
 * one, so a hook in the table can be bypassed. Once, for every later device too. */
void install(IDirect3DDevice9 *dev) {
    if (g_draw || g_draw_indexed || g_draw_up || g_draw_indexed_up) return;
    void **vt = *(void ***)dev;
    g_draw = (DrawPrimitiveFn)hook_code(vt[VT_DRAW_PRIMITIVE], (void *)draw_hook);
    g_draw_indexed = (DrawIndexedPrimitiveFn)hook_code(vt[VT_DRAW_INDEXED_PRIMITIVE], (void *)draw_indexed_hook);
    g_draw_up = (DrawPrimitiveUPFn)hook_code(vt[VT_DRAW_PRIMITIVE_UP], (void *)draw_up_hook);
    g_draw_indexed_up = (DrawIndexedPrimitiveUPFn)hook_code(vt[VT_DRAW_INDEXED_PRIMITIVE_UP], (void *)draw_indexed_up_hook);
    log_line("Capture hooks: DrawPrimitive %s, DrawIndexedPrimitive %s, DrawPrimitiveUP %s, DrawIndexedPrimitiveUP %s.",
             g_draw ? "on" : "NOT HOOKED", g_draw_indexed ? "on" : "NOT HOOKED", g_draw_up ? "on" : "NOT HOOKED",
             g_draw_indexed_up ? "on" : "NOT HOOKED");
}

/* The HDR output of this frame. */
image_file::Image read_output() {
    ID3D11Texture2D *target = nullptr, *staging = nullptr;
    image_file::Image image;
    if (FAILED(g_out.chain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void **)&target))) return image;
    D3D11_TEXTURE2D_DESC d;
    target->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = d.MiscFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(g_out.dev11->CreateTexture2D(&d, nullptr, &staging))) {
        g_out.ctx->CopyResource(staging, target);
        if (SUCCEEDED(g_out.ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m))) {
            image = image_file::make(d.Width, d.Height);
            for (UINT y = 0; y < d.Height; y++)
                for (UINT i = 0; i < d.Width * 4; i++) image.at(0, y)[i] = half_to_float(((const unsigned short *)((const char *)m.pData + y * m.RowPitch))[i]);
            g_out.ctx->Unmap(staging, 0);
        }
    }
    release(staging);
    release(target);
    return image;
}

/* During a capture, before the frame is shown: save the HDR output, at a quarter of its size, and the pictures of the
 * rear-view mirror in scripts\HdrCapture. In the .bmp files everything above white is cut, and the .pfm files have the
 * exact values. */
void save_pictures(IDirect3DDevice9 *dev, const mirror::Area &area) {
    if (!g_active) return;
    char path[MAX_PATH];
    auto file = [&path](const char *name) {
        std::snprintf(path, sizeof path, "%sHdrCapture\\%s", g_dir, name);
        return path;
    };
    std::snprintf(path, sizeof path, "%sHdrCapture", g_dir);
    CreateDirectoryA(path, nullptr);
    const float white = g_paper_nits / 80.0f;
    const image_file::Image output = read_output();
    if (output.rgba.empty()) return log_line("Capture: the HDR output could not be read.");
    bool saved = image_file::write_bmp(file("output.bmp"), image_file::reduce(output, 4), white, true);
    if (area.right > area.left) {
        const unsigned left = (unsigned)(area.left * output.width), top = (unsigned)(area.top * output.height);
        const image_file::Image part = image_file::crop(output, left, top, (unsigned)(area.right * output.width) - left, (unsigned)(area.bottom * output.height) - top);
        saved &= image_file::write_bmp(file("mirror-output.bmp"), part, white, true) && image_file::write_pfm(file("mirror-output.pfm"), part);
        if (mirror::g_picture.light_surface()) {
            const image_file::Image light = read_pixels(dev, mirror::g_picture.light_surface());
            saved &= image_file::write_bmp(file("mirror-light.bmp"), light, 1, false) && image_file::write_pfm(file("mirror-light.pfm"), light) &&
                     image_file::write_bmp(file("mirror-filtered.bmp"), read_pixels(dev, mirror::g_picture.shown_surface()), 1, false);
        }
    }
    log_line("Capture: the pictures %s HdrCapture%s.", saved ? "are in" : "could not all be saved in", area.right > area.left ? "" : ", without a mirror in this frame");
}

/* At each Present: end a capture that ran during the frame, and start one when the key asked for it. */
void on_present(IDirect3DDevice9 *dev) {
    if (g_active) {
        g_active = false;
        if (g_file) {
            std::fprintf(g_file, "End of the frame: %d draw calls.\n", g_draws);
            std::fclose(g_file);
            g_file = nullptr;
        }
        for (int i = 0; i < 2; i++) release(g_one[i]), release(g_sys[i]);
        log_line("Capture: %d draw calls recorded in AppRecipes.HdrOutput.NFSMW.capture.log, shaders in HdrCapture.", g_draws);
        show_label("HDR capture done");
    }
    if (!g_requested) return;
    g_requested = false;
    char path[MAX_PATH];
    std::snprintf(path, sizeof path, "%sAppRecipes.HdrOutput.NFSMW.capture.log", g_dir);
    g_file = std::fopen(path, "w");
    if (!g_file) return log_line("Capture: could not create %s.", path);
    D3DSURFACE_DESC sd = {};
    if (IDirect3DSurface9 *scene = mw::scene_surface()) scene->GetDesc(&sd);
    std::fprintf(g_file, "Capture of one frame. Points p0 to p4 at (x, y) of the render target: (0.5 0.5) (0.4 0.5) (0.6 0.5) (0.5 0.4) (0.5 0.6).\n"
                         "Scene format %d, scene drawing %d, bloom %d, visual treatment %d, FSAA level %d, mode %d.\n",
                 (int)sd.Format, mw::read_int(mw::kSceneEnabled), mw::read_int(mw::kOverBright), mw::read_int(mw::kVisualTreatment),
                 mw::read_int(mw::kFSAALevel), g_settings.mode);
    std::memset(g_last, 0, sizeof g_last);
    g_draws = g_lines = 0;
    g_active = true;
    (void)dev;
}
} // namespace capture

void check_toggle_key() {
    static bool capture_down = false;
    if (pressed(VK_F6, capture_down)) {
        capture::g_requested = true;
        show_label("HDR capture: recording the next frame");
        log_line("Capture key: recording the next frame.");
    }
    static bool mode_down = false, saturation_down = false, shadow_down = false, colour_down = false, mix_down = false, sunlit_down = false;
    static const float kSaturationSteps[] = {0.0f, 0.1f, 0.2f, 0.3f, 0.5f};
    static const float kShadowSteps[] = {0.0f, 0.2f, 0.4f, 0.6f, 0.8f};
    static const float kMixSteps[] = {0.0f, 0.25f, 0.5f, 0.75f, 1.0f};
    if (pressed(g_settings.toggle_key, mode_down)) toggle();
    if (pressed(g_settings.sunlit_key, sunlit_down)) menu::set("HDR.SunlitLimit", g_settings.sunlit_limit ? "0" : "1");
    if (pressed(g_settings.mix_key, mix_down)) step("HDR.StretchMix", g_settings.stretch_mix, kMixSteps, 5);
    if (pressed(g_settings.saturation_key, saturation_down)) step("HDR.Saturation", g_settings.saturation, kSaturationSteps, 5);
    if (pressed(g_settings.shadow_key, shadow_down)) step("HDR.ShadowDepth", g_settings.shadow_depth, kShadowSteps, 5);
    if (pressed(g_settings.colour_key, colour_down)) menu::set("HDR.SceneColour", g_settings.scene_colour ? "0" : "1");
}

/* Returns true when we showed the frame, so Direct3D 9 must not. */
bool show_frame(IDirect3DDevice9 *dev9, HWND override) {
    if (g_out.failed || !g_settings.enabled) return false;
    Source &s = g_out.source;
    if (s.dev9 && s.dev9 != dev9) return false;
    D3DPRESENT_PARAMETERS pp = {};
    IDirect3DSwapChain9 *chain9 = nullptr;
    if (SUCCEEDED(dev9->GetSwapChain(0, &chain9))) {
        chain9->GetPresentParameters(&pp);
        chain9->Release();
    }
    if (!pp.Windowed) {
        static bool told = false;
        if (!told) log_line("HDR output waits: the game is in exclusive fullscreen. Set Fusion Fix's Display Mode to Borderless Fullscreen.");
        told = true;
        return false;
    }
    HWND window = override ? override : pp.hDeviceWindow;
    if (!g_out.window) {
        if (!window || !IsWindowVisible(window)) return false;
        g_out.window = window;
    }
    if (window != g_out.window) return false;
    if (!s.dev9) {
        s.dev9 = dev9;
        dev9->AddRef();
    }
    check_toggle_key();
    IDirect3DSurface9 *back = nullptr;
    HRESULT hr = dev9->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
    if (FAILED(hr)) return fail("GetBackBuffer", hr), false;
    D3DSURFACE_DESC bd;
    back->GetDesc(&bd);
    if (!ensure_size(s, bd.Width, bd.Height)) return back->Release(), false;
    /* The game draws its frame into our 16-bit target; a frame drawn on the back buffer itself, such as a video, is
     * shown from there. */
    bool from_frame16 = mw::g_frame_on && capture::take_back_buffer_draws() == 0;
    hr = dev9->StretchRect(from_frame16 ? mw::g_frame16 : back, nullptr, s.shared9_surface, nullptr, D3DTEXF_NONE);
    back->Release();
    if (FAILED(hr)) return fail("StretchRect into the shared texture", hr), false;
    ID3D11ShaderResourceView *scene = g_settings.mode == MODE_SCENE && from_frame16 ? copy_scene(dev9) : nullptr;
    ID3D11ShaderResourceView *before_text = scene ? text_start::take_view() : nullptr;
    const mirror::Area mirror_area = mirror::take_area();
    if (s.done9) {
        s.done9->Issue(D3DISSUE_END);
        while (s.done9->GetData(nullptr, 0, D3DGETDATA_FLUSH) == S_FALSE) {}
    }
    static int frame = 0;
    if (frame == 0) announce_mode();
    if (g_settings.capture_frame > 0 && frame == g_settings.capture_frame) capture::g_requested = true;
    if (!draw_output(s, scene, before_text, mirror_area, g_settings.mode)) return false;
    capture::save_pictures(dev9, mirror_area);
    frame++;
    /* The first frame, then every ten seconds, whatever the frame rate. */
    static DWORD last_report = 0;
    if (frame == 1 || GetTickCount() - last_report >= 10000) {
        last_report = GetTickCount();
        report(frame, s, scene);
    }
    hr = g_out.chain->Present(0, 0);
    if (FAILED(hr)) return fail("Present of the swap chain", hr), false;
    capture::on_present(dev9);
    return true;
}

/* Present and Reset are hooked in their code in d3d9.dll, below any vtable hook of other plugins. Both begin with the
 * hot-patch prologue "mov edi, edi; push ebp; mov ebp, esp", which we move into a trampoline. */
typedef HRESULT(STDMETHODCALLTYPE *PresentFn)(IDirect3DDevice9 *, const RECT *, const RECT *, HWND, const RGNDATA *);
typedef HRESULT(STDMETHODCALLTYPE *ResetFn)(IDirect3DDevice9 *, D3DPRESENT_PARAMETERS *);
typedef HRESULT(STDMETHODCALLTYPE *CreateDeviceFn)(IDirect3D9 *, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS *, IDirect3DDevice9 **);
enum { VT_CREATE_TEXTURE = 23, VT_RESET = 16, VT_PRESENT = 17, VT_CREATE_DEVICE = 16 };

const unsigned char kHotPatch[] = {0x8b, 0xff, 0x55, 0x8b, 0xec};

/* Hooks a function in its code: its first instructions move into a trampoline, which the returned pointer calls, and
 * a jump to `hook` takes their place. Two beginnings are known: the hot-patch prologue "mov edi, edi; push ebp; mov
 * ebp, esp" (5 bytes), and "push imm8; mov eax, imm32" (7 bytes), with which some of d3d9.dll's methods start. Neither
 * holds a relative address, so they run unchanged from the trampoline. Returns null for any other beginning. */
void *hook_code(void *function, void *hook) {
    unsigned char *target = (unsigned char *)function;
    size_t size = 0;
    if (std::memcmp(target, kHotPatch, sizeof kHotPatch) == 0) size = 5;
    else if (target[0] == 0x6a && target[2] == 0xb8) size = 7;
    if (!size) return nullptr;
    unsigned char *tramp = (unsigned char *)VirtualAlloc(nullptr, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) return nullptr;
    std::memcpy(tramp, target, size);
    tramp[size] = 0xe9;
    *(int *)(tramp + size + 1) = (int)((target + size) - (tramp + size + 5));
    DWORD old;
    VirtualProtect(target, size, PAGE_EXECUTE_READWRITE, &old);
    target[0] = 0xe9;
    *(int *)(target + 1) = (int)((unsigned char *)hook - (target + 5));
    for (size_t i = 5; i < size; i++) target[i] = 0x90;
    VirtualProtect(target, size, old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, size);
    return tramp;
}

PresentFn g_present;
ResetFn g_reset;
CreateDeviceFn g_create_device;

HRESULT STDMETHODCALLTYPE present_hook(IDirect3DDevice9 *dev, const RECT *src, const RECT *dst, HWND window, const RGNDATA *dirty) {
    if (show_frame(dev, window)) return S_OK;
    /* Shown through Direct3D 9: the game's frame is in our 16-bit target, unless it drew on the back buffer itself. */
    if (mw::g_frame_on && capture::take_back_buffer_draws() == 0) dev->StretchRect(mw::g_frame16, nullptr, mw::g_real_back, nullptr, D3DTEXF_NONE);
    return g_present(dev, src, dst, window, dirty);
}

HRESULT STDMETHODCALLTYPE reset_hook(IDirect3DDevice9 *dev, D3DPRESENT_PARAMETERS *params) {
    if (dev == g_out.source.dev9) {
        release_size_dependent(g_out.source);
        g_scene.release9();
        g_before_text.release9();
    }
    mirror::before_reset();
    mw::before_reset();
    return g_reset(dev, params);
}

void hook_device(IDirect3DDevice9 *dev) {
    void **vt = *(void ***)dev;
    if (!g_present) {
        g_present = (PresentFn)hook_code(vt[VT_PRESENT], (void *)present_hook);
        if (!g_present) log_line("HDR output off: Present in d3d9.dll does not start with the hot-patch prologue.");
    }
    if (!g_reset) {
        g_reset = (ResetFn)hook_code(vt[VT_RESET], (void *)reset_hook);
        if (!g_reset) log_line("Reset in d3d9.dll does not start with the hot-patch prologue; a display change may stop the HDR output.");
    }
    capture::install(dev);
    D3DDEVICE_CREATION_PARAMETERS created = {};
    dev->GetCreationParameters(&created);
    log_line("Hooked the Direct3D 9 device %p (focus window %p).", (void *)dev, (void *)created.hFocusWindow);
}

HRESULT STDMETHODCALLTYPE create_device_hook(IDirect3D9 *d3d, UINT adapter, D3DDEVTYPE type, HWND focus, DWORD flags,
                                             D3DPRESENT_PARAMETERS *params, IDirect3DDevice9 **out) {
    HRESULT hr = g_create_device(d3d, adapter, type, focus, flags, params, out);
    if (SUCCEEDED(hr) && out && *out) hook_device(*out);
    return hr;
}

/* We hook the d3d9.dll export Direct3DCreate9 and the CreateDevice of the object it returns. */
typedef IDirect3D9 *(WINAPI *Create9Fn)(UINT);
Create9Fn g_create9;

IDirect3D9 *WINAPI create9_hook(UINT version) {
    IDirect3D9 *d3d = g_create9(version);
    if (d3d && !g_create_device) {
        void **vt = *(void ***)d3d;
        g_create_device = (CreateDeviceFn)vt[VT_CREATE_DEVICE];
        DWORD protect;
        VirtualProtect(&vt[VT_CREATE_DEVICE], sizeof(void *), PAGE_READWRITE, &protect);
        vt[VT_CREATE_DEVICE] = (void *)create_device_hook;
        VirtualProtect(&vt[VT_CREATE_DEVICE], sizeof(void *), protect, &protect);
    }
    return d3d;
}

/* The field of a device object that lets it share textures: the dword at [device + offset] set to value. */
struct ShareFlag {
    bool found = false;
    DWORD offset = 0, value = 0;
};
ShareFlag g_share_flag;

bool can_share(IDirect3DDevice9 *dev) {
    IDirect3DTexture9 *t = nullptr;
    HANDLE h = nullptr;
    HRESULT hr = dev->CreateTexture(16, 16, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &t, &h);
    release(t);
    return SUCCEEDED(hr) && h;
}

/* In CreateTexture, the first relative call goes to the helper, and in the helper "83 BE <offset> <value>" is
 * "cmp dword [esi + offset], value", with esi the device. */
bool read_share_flag(IDirect3DDevice9 *dev) {
    const unsigned char *create = (const unsigned char *)(*(void ***)dev)[VT_CREATE_TEXTURE];
    const unsigned char *helper = nullptr;
    for (int i = 0; i < 0x80 && !helper; i++)
        if (create[i] == 0xe8) helper = create + i + 5 + *(const int *)(create + i + 1);
    if (!helper) return false;
    for (int i = 0; i < 0x60; i++) {
        if (helper[i] != 0x83 || helper[i + 1] != 0xbe) continue;
        DWORD offset = *(const DWORD *)(helper + i + 2);
        if (offset < 0x100 || offset > 0x10000) continue;
        g_share_flag.offset = offset;
        g_share_flag.value = helper[i + 6];
        return true;
    }
    return false;
}

DWORD *share_flag_in(IDirect3DDevice9 *dev) { return (DWORD *)((unsigned char *)dev + g_share_flag.offset); }

void find_share_flag() {
    static bool tried = false;
    if (tried) return;
    tried = true;
    HWND window = CreateWindowExA(0, "STATIC", "", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, nullptr, nullptr);
    IDirect3D9 *d3d = g_create9 ? g_create9(D3D_SDK_VERSION) : nullptr;
    D3DPRESENT_PARAMETERS pp = {};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.hDeviceWindow = window;
    pp.BackBufferWidth = pp.BackBufferHeight = 16;
    IDirect3DDevice9 *plain = nullptr;
    if (d3d && g_create_device)
        g_create_device(d3d, 0, D3DDEVTYPE_HAL, window, D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_MULTITHREADED, &pp, &plain);
    if (plain && !can_share(plain) && read_share_flag(plain)) {
        DWORD *field = share_flag_in(plain), before = *field;
        *field = g_share_flag.value;
        bool on = can_share(plain);
        *field = before;
        g_share_flag.found = on && !can_share(plain);
    }
    release(plain);
    release(d3d);
    if (window) DestroyWindow(window);
    if (g_share_flag.found)
        log_line("Texture sharing for plain devices: [device+0x%lX] = %lu, confirmed on a throwaway device.",
                 (unsigned long)g_share_flag.offset, (unsigned long)g_share_flag.value);
    else
        log_line("Could not find how d3d9.dll turns texture sharing on for plain devices.");
}

bool share_flag_found() { return g_share_flag.found; }
DWORD share_flag_value() { return g_share_flag.value; }

void install() {
    HMODULE d3d9 = GetModuleHandleA("d3d9.dll");
    if (!d3d9) d3d9 = LoadLibraryA("d3d9.dll");
    if (!d3d9) return log_line("HDR output off: d3d9.dll did not load.");
    g_create9 = (Create9Fn)hook_code((void *)GetProcAddress(d3d9, "Direct3DCreate9"), (void *)create9_hook);
    if (!g_create9) return log_line("HDR output off: Direct3DCreate9 in d3d9.dll does not start with the hot-patch prologue.");
    mw::install();
    mirror::install();
    if (g_settings.upgrade_scene) bloom::install();
    log_line("Waiting for the Direct3D 9 device.");
}

} // namespace

extern "C" __declspec(dllexport) const AsiSettingsApi *ASI_SETTINGS_CALL AsiSettings_GetApi(uint32_t) { return &menu::kApi; }

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
        DWORD n = GetModuleFileNameA(self, g_dir, MAX_PATH);
        while (n > 0 && g_dir[n - 1] != '\\') n--;
        g_dir[n] = 0;
        std::snprintf(g_log, sizeof g_log, "%sAppRecipes.HdrOutput.NFSMW.log", g_dir);
        read_settings();
        if (g_settings.enabled) install();
        else log_line("HDR output off (Enabled = 0).");
    }
    return TRUE;
}
