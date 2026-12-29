/* The picture in the rear-view mirror, in the same quality as the world.
 *
 * The game draws the view behind the car into an 8-bit image without anti-aliasing. It never runs its colour filter (the
 * "visual treatment") on that image, and its HUD shader shows it at twice its brightness, so much of it is cut at white.
 *
 * Here the game draws that view into a multisampled 16-bit float target. We then make two images of the size that the
 * mirror has on the screen: `light`, with the light of the view, also above white, and `shown`, the same view through the
 * colour filter of the game, with the shader and the settings that the game used for the world in this frame. The two
 * belong together like the world and the finished picture, so the HDR output can treat them in the same way. */
#ifndef MIRROR_PICTURE_H
#define MIRROR_PICTURE_H

#include <windows.h>
#include <d3d9.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <cstdint>
#include <cstring>

namespace mirror_picture {

const uint64_t kFilterHash = 0x36987e55e51ae6fbull; // the colour filter's pixel shader, see shader_code.h

/* The colour filter of the game. Its images are the picture (stage 0), a blurred picture with the luminance in alpha
 * (1), the darker edges of the screen (2) and the curves by luminance (3). The constants are c0 to c6. */
struct Filter {
    IDirect3DPixelShader9 *shader = nullptr;
    IDirect3DBaseTexture9 *curves = nullptr;
    float constants[7][4] = {};
};

const char kShaders[] = R"(
sampler2D image : register(s0);
float4 size : register(c0); // of a pixel of the target in xy, and of the image in zw, in texture coordinates

// Not a number and negative light become 0, and infinite light becomes a large value.
float3 usable(float3 light) { return light > 0.0 ? min(light, 1000.0) : 0.0; }

// The image is square, but the mirror is about four times as wide as high, so many rows end up in one pixel. The eight
// samples cover all of them.
float4 reduce(float2 uv : TEXCOORD0) : COLOR0 {
    float4 sum = 0;
    for (int i = 0; i < 8; i++) {
        float4 texel = tex2D(image, uv + float2(0, ((i + 0.5) / 8 - 0.5) * size.y));
        sum += float4(usable(texel.rgb), texel.a);
    }
    return sum / 8;
}

// The first image of the blur: a quarter of the size, with the luminance in alpha.
float4 luminance(float2 uv : TEXCOORD0) : COLOR0 {
    float3 c = 0.25 * (tex2D(image, uv + size.zw * float2(-1, -1)).rgb + tex2D(image, uv + size.zw * float2(1, -1)).rgb +
                       tex2D(image, uv + size.zw * float2(-1, 1)).rgb + tex2D(image, uv + size.zw * float2(1, 1)).rgb);
    return float4(c, dot(c, float3(0.2126, 0.7152, 0.0722)));
}

// The blur of the game, with its weights. size.xy is the step.
float4 blur(float2 uv : TEXCOORD0) : COLOR0 {
    return (tex2D(image, uv + 1.5 * size.xy) + tex2D(image, uv - 1.5 * size.xy)) / 3 +
           (tex2D(image, uv + 3 * size.xy) + tex2D(image, uv - 3 * size.xy)) / 6;
}

float4 plain(float2 uv : TEXCOORD0) : COLOR0 { return tex2D(image, uv); }
)";

template <class T> void drop(T *&p) {
    if (p) p->Release();
    p = nullptr;
}

/* The state of the device at one moment, to put back after our own draws. */
class SavedState {
public:
    SavedState(IDirect3DDevice9 *dev, IDirect3DStateBlock9 *block) : dev_(dev), block_(block) {
        block_->Capture();
        dev_->GetRenderTarget(0, &target_);
        dev_->GetDepthStencilSurface(&depth_);
    }
    ~SavedState() {
        restore();
        drop(target_);
        drop(depth_);
    }
    void restore() {
        dev_->SetRenderTarget(0, target_);
        dev_->SetDepthStencilSurface(depth_);
        block_->Apply();
    }
    SavedState(const SavedState &) = delete;
    SavedState &operator=(const SavedState &) = delete;

private:
    IDirect3DDevice9 *dev_;
    IDirect3DStateBlock9 *block_;
    IDirect3DSurface9 *target_ = nullptr, *depth_ = nullptr;
};

class Picture {
public:
    /* Creates the target for the view, with `size` pixels in both directions. False when the graphics card cannot. */
    bool create(IDirect3DDevice9 *dev, UINT size) {
        release();
        IDirect3D9 *d3d = nullptr;
        D3DDEVICE_CREATION_PARAMETERS made = {};
        dev->GetDirect3D(&d3d);
        dev->GetCreationParameters(&made);
        for (D3DMULTISAMPLE_TYPE samples : {D3DMULTISAMPLE_4_SAMPLES, D3DMULTISAMPLE_2_SAMPLES, D3DMULTISAMPLE_NONE}) {
            if (FAILED(d3d->CheckDeviceMultiSampleType(made.AdapterOrdinal, made.DeviceType, D3DFMT_A16B16G16R16F, TRUE, samples, nullptr)) ||
                FAILED(d3d->CheckDeviceMultiSampleType(made.AdapterOrdinal, made.DeviceType, D3DFMT_D24S8, TRUE, samples, nullptr)))
                continue;
            if (SUCCEEDED(dev->CreateRenderTarget(size, size, D3DFMT_A16B16G16R16F, samples, 0, FALSE, &target_, nullptr)) &&
                SUCCEEDED(dev->CreateDepthStencilSurface(size, size, D3DFMT_D24S8, samples, 0, FALSE, &depth_, nullptr)))
                break;
            drop(target_);
            drop(depth_);
        }
        d3d->Release();
        if (target_ && make_image(dev, size, size, D3DFMT_A16B16G16R16F, view_) && make_neutral(dev) && make_shaders(dev) &&
            SUCCEEDED(dev->CreateStateBlock(D3DSBT_ALL, &state_)))
            return true;
        release();
        return false;
    }

    bool ready() const { return state_ != nullptr; }
    IDirect3DSurface9 *target() const { return target_; }
    IDirect3DSurface9 *depth() const { return depth_; }
    IDirect3DStateBlock9 *state() const { return state_; }
    /* Shows an image as it is. */
    IDirect3DPixelShader9 *plain_shader() const { return shaders_[Plain]; }
    IDirect3DTexture9 *light() const { return light_.texture; }
    IDirect3DTexture9 *shown() const { return shown_.texture; }
    IDirect3DSurface9 *light_surface() const { return light_.surface; }
    IDirect3DSurface9 *shown_surface() const { return shown_.surface; }

    /* Makes `light` and `shown` from the view in the target, for a mirror of this size on the screen. Without a filter,
     * `shown` is the light cut at white. It changes the state of the device, so put a SavedState around it. */
    bool make(IDirect3DDevice9 *dev, UINT width, UINT height, const Filter *filter) {
        if (!make_images(dev, width, height)) return false;
        if (FAILED(dev->StretchRect(target_, nullptr, view_.surface, nullptr, D3DTEXF_NONE))) return false;
        set_states(dev);
        pass(dev, Reduce, view_, light_);
        if (FAILED(dev->StretchRect(light_.surface, nullptr, shown_.surface, nullptr, D3DTEXF_NONE))) return false;
        if (!filter) return true;
        dev->StretchRect(light_.surface, nullptr, cut_.surface, nullptr, D3DTEXF_NONE);
        pass(dev, Luminance, cut_, blur_[0]);
        for (int i = 0; i < 2; i++) {
            pass(dev, Blur, blur_[0], blur_[1], 1, 0);
            pass(dev, Blur, blur_[1], blur_[0], 0, 1);
        }
        /* The filter returns an alpha of 1. `shown` keeps the alpha of the mirror, which is its outline. */
        dev->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
        dev->SetPixelShader(filter->shader);
        dev->SetPixelShaderConstantF(0, filter->constants[0], 7);
        dev->SetTexture(1, blur_[0].texture);
        dev->SetTexture(2, neutral_);
        dev->SetTexture(3, filter->curves);
        draw(dev, cut_, shown_);
        return true;
    }

    /* Everything here must be released before a device reset. */
    void release() {
        drop(target_);
        drop(depth_);
        drop(view_);
        drop_images();
        drop(neutral_);
        drop(state_);
        for (IDirect3DPixelShader9 *&shader : shaders_) drop(shader);
    }

private:
    enum Pass { Reduce, Luminance, Blur, Plain, kPasses };
    struct Image {
        IDirect3DTexture9 *texture = nullptr;
        IDirect3DSurface9 *surface = nullptr;
        UINT width = 0, height = 0;
    };

    static void drop(Image &image) {
        mirror_picture::drop(image.surface);
        mirror_picture::drop(image.texture);
        image.width = image.height = 0;
    }
    template <class T> static void drop(T *&p) { mirror_picture::drop(p); }

    void drop_images() {
        for (Image *image : {&light_, &shown_, &cut_, &blur_[0], &blur_[1]}) drop(*image);
    }

    static bool make_image(IDirect3DDevice9 *dev, UINT width, UINT height, D3DFORMAT format, Image &image) {
        if (FAILED(dev->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, format, D3DPOOL_DEFAULT, &image.texture, nullptr))) return false;
        image.width = width, image.height = height;
        return SUCCEEDED(image.texture->GetSurfaceLevel(0, &image.surface));
    }

    bool make_images(IDirect3DDevice9 *dev, UINT width, UINT height) {
        if (light_.width == width && light_.height == height) return true;
        drop_images();
        const UINT blur_width = std::max(width / 4, 1u), blur_height = std::max(height / 4, 1u);
        if (width && height && make_image(dev, width, height, D3DFMT_A16B16G16R16F, light_) && make_image(dev, width, height, D3DFMT_A8R8G8B8, shown_) &&
            make_image(dev, width, height, D3DFMT_A8R8G8B8, cut_) && make_image(dev, blur_width, blur_height, D3DFMT_A8R8G8B8, blur_[0]) &&
            make_image(dev, blur_width, blur_height, D3DFMT_A8R8G8B8, blur_[1]))
            return true;
        drop_images();
        return false;
    }

    /* The image for the edges of the screen. This one leaves every pixel as it is. */
    bool make_neutral(IDirect3DDevice9 *dev) {
        D3DLOCKED_RECT r;
        if (FAILED(dev->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &neutral_, nullptr)) || FAILED(neutral_->LockRect(0, &r, nullptr, 0)))
            return false;
        *(DWORD *)r.pBits = D3DCOLOR_ARGB(255, 0, 0, 255);
        neutral_->UnlockRect(0);
        return true;
    }

    bool make_shaders(IDirect3DDevice9 *dev) {
        const char *const names[kPasses] = {"reduce", "luminance", "blur", "plain"};
        HMODULE compiler = LoadLibraryA("d3dcompiler_47.dll");
        auto compile = compiler ? (decltype(&D3DCompile))(void *)GetProcAddress(compiler, "D3DCompile") : nullptr;
        for (int i = 0; i < kPasses && compile; i++) {
            ID3DBlob *code = nullptr, *errors = nullptr;
            if (SUCCEEDED(compile(kShaders, sizeof kShaders - 1, nullptr, nullptr, nullptr, names[i], "ps_2_0", 0, 0, &code, &errors)))
                dev->CreatePixelShader((const DWORD *)code->GetBufferPointer(), &shaders_[i]);
            drop(code);
            drop(errors);
            if (!shaders_[i]) return false;
        }
        return compile != nullptr;
    }

    static void set_states(IDirect3DDevice9 *dev) {
        dev->SetDepthStencilSurface(nullptr);
        for (D3DRENDERSTATETYPE off : {D3DRS_ZENABLE, D3DRS_ALPHABLENDENABLE, D3DRS_ALPHATESTENABLE, D3DRS_FOGENABLE, D3DRS_STENCILENABLE,
                                       D3DRS_SCISSORTESTENABLE, D3DRS_SRGBWRITEENABLE, D3DRS_CLIPPLANEENABLE})
            dev->SetRenderState(off, FALSE);
        dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        dev->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
        dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xf);
        for (DWORD stage = 0; stage < 4; stage++) set_sampler(dev, stage);
        dev->SetVertexShader(nullptr);
        dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);
    }

public:
    static void set_sampler(IDirect3DDevice9 *dev, DWORD stage) {
        dev->SetSamplerState(stage, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
        dev->SetSamplerState(stage, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
        dev->SetSamplerState(stage, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        dev->SetSamplerState(stage, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        dev->SetSamplerState(stage, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        dev->SetSamplerState(stage, D3DSAMP_SRGBTEXTURE, FALSE);
    }

private:
    /* For the blur, (step_x, step_y) is its direction. */
    void pass(IDirect3DDevice9 *dev, Pass which, const Image &from, const Image &to, float step_x = 1, float step_y = 1) {
        const float size[4] = {step_x / to.width, step_y / to.height, 1.0f / from.width, 1.0f / from.height};
        dev->SetPixelShader(shaders_[which]);
        dev->SetPixelShaderConstantF(0, size, 1);
        draw(dev, from, to);
    }

    static void draw(IDirect3DDevice9 *dev, const Image &from, const Image &to) {
        const float right = to.width - 0.5f, bottom = to.height - 0.5f;
        const struct { float x, y, z, w, u, v; } corners[4] = {
            {-0.5f, -0.5f, 0, 1, 0, 0}, {right, -0.5f, 0, 1, 1, 0}, {-0.5f, bottom, 0, 1, 0, 1}, {right, bottom, 0, 1, 1, 1}};
        dev->SetTexture(0, nullptr);
        dev->SetRenderTarget(0, to.surface);
        dev->SetTexture(0, from.texture);
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, corners, sizeof corners[0]);
    }

    IDirect3DSurface9 *target_ = nullptr, *depth_ = nullptr; // the game draws the view into them
    Image view_;                                             // the view without multisampling
    Image light_, shown_;
    Image cut_, blur_[2]; // what the filter reads: the light cut at white, and its blur
    IDirect3DTexture9 *neutral_ = nullptr;
    IDirect3DPixelShader9 *shaders_[kPasses] = {};
    IDirect3DStateBlock9 *state_ = nullptr;
};

} // namespace mirror_picture
#endif
