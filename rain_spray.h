/* The spray that cars throw up on wet roads, drawn with a limited brightness.
 *
 * The game's particle shader returns 2 * texture * vertex colour. On an 8-bit target the result is cut at 1. On our
 * 16-bit target it is not, so the spray reaches almost twice the brightness of white and is shown as a highlight. For
 * the draws of the spray we use our own copy of the shader, which cuts the result at 1 and multiplies the colour by a
 * brightness.
 *
 * The spray has two images. FX_WATER02_BLEND, the splash, is used only by water effects. FX_SMK06_BLEND, the mist, is
 * also used for tyre smoke and dirt, so we limit it only while splashes are being drawn, which on the road is in the
 * rain. We recognise the shaders and the images by a hash of their contents. */
#ifndef RAIN_SPRAY_H
#define RAIN_SPRAY_H

#include <windows.h>
#include <d3d9.h>
#include <d3dcompiler.h>
#include <cstdint>
#include <cstring>

namespace rain_spray {

enum class Shader : int { Other, Plain, Shadow, ShadowCompared };
enum class Image : int { Unreadable = -1, Other, Splash, Mist };

const DWORD kRainMemoryMs = 3000; // the mist counts as spray for this long after a splash was drawn
const UINT kBrightnessRegister = 31;

/* Counts since the last report, for the log. */
struct Counts {
    unsigned splash, mist, mist_left_alone, unreadable, failed;
};

struct State {
    struct Known {
        IDirect3DPixelShader9 *shader; // we keep a reference, so the address cannot be used for another shader
        Shader kind;
    };
    Known known[512];
    int known_count;
    IDirect3DPixelShader9 *limited[4]; // by Shader
    bool compile_failed;
    DWORD last_splash;
    bool splash_seen;
    Counts counts;
};
inline State g_state;

inline uint64_t hash_bytes(uint64_t hash, const void *data, size_t size) {
    const unsigned char *bytes = (const unsigned char *)data;
    for (size_t i = 0; i < size; i++) hash = (hash ^ bytes[i]) * 0x100000001b3ull;
    return hash;
}
const uint64_t kHashStart = 0xcbf29ce484222325ull;

/* Which of the particle shaders this is. The hash leaves out the comments in the bytecode. */
inline Shader identify(IDirect3DPixelShader9 *shader) {
    DWORD code[1024];
    UINT size = 0;
    if (FAILED(shader->GetFunction(nullptr, &size)) || size > sizeof code || FAILED(shader->GetFunction(code, &size))) return Shader::Other;
    uint64_t hash = kHashStart;
    for (UINT i = 0; i < size / 4;) {
        if ((code[i] & 0xffff) == D3DSIO_COMMENT) {
            i += 1 + ((code[i] >> 16) & 0x7fff);
            continue;
        }
        hash = hash_bytes(hash, &code[i], 4);
        if (code[i++] == D3DPS_END()) break;
    }
    switch (hash) {
    case 0xe516b180f09a8c9bull: return Shader::Plain;
    case 0x1d724dea000c6688ull: return Shader::Shadow;
    case 0x848315df57c2432full: return Shader::ShadowCompared;
    default: return Shader::Other;
    }
}

inline Shader kind_of(IDirect3DPixelShader9 *shader) {
    State &s = g_state;
    for (int i = 0; i < s.known_count; i++)
        if (s.known[i].shader == shader) return s.known[i].kind;
    Shader kind = identify(shader);
    if (s.known_count < (int)(sizeof s.known / sizeof s.known[0])) {
        shader->AddRef();
        s.known[s.known_count++] = {shader, kind};
    }
    return kind;
}

/* Which image a texture holds. We store the answer in the texture itself, so each one is read once. */
inline Image image_of(IDirect3DBaseTexture9 *base) {
    static const GUID kTag = {0x6d1f7c52, 0x3f0e, 0x4b7a, {0x9a, 0x41, 0x5e, 0x27, 0xc8, 0x13, 0xd0, 0x66}};
    int stored = 0;
    DWORD stored_size = sizeof stored;
    if (SUCCEEDED(base->GetPrivateData(kTag, &stored, &stored_size))) return (Image)stored;
    Image image = Image::Other;
    IDirect3DTexture9 *texture = nullptr;
    if (SUCCEEDED(base->QueryInterface(__uuidof(IDirect3DTexture9), (void **)&texture))) {
        D3DSURFACE_DESC d;
        bool splash_size = false, mist_size = false;
        if (SUCCEEDED(texture->GetLevelDesc(0, &d)) && (d.Format == D3DFMT_DXT3 || d.Format == D3DFMT_DXT2)) {
            splash_size = d.Width == 64 && d.Height == 64;
            mist_size = d.Width == 32 && d.Height == 32;
        }
        if (splash_size || mist_size) {
            D3DLOCKED_RECT lock;
            if (SUCCEEDED(texture->LockRect(0, &lock, nullptr, D3DLOCK_READONLY))) {
                uint64_t hash = kHashStart;
                for (UINT row = 0; row < d.Height / 4; row++)
                    hash = hash_bytes(hash, (const unsigned char *)lock.pBits + row * lock.Pitch, d.Width / 4 * 16);
                texture->UnlockRect(0);
                if (splash_size && hash == 0x2bf301ee366851baull) image = Image::Splash;
                if (mist_size && hash == 0x93286b9d8a015374ull) image = Image::Mist;
            } else {
                image = Image::Unreadable;
            }
        }
        texture->Release();
    }
    int value = (int)image;
    base->SetPrivateData(kTag, &value, sizeof value, 0);
    return image;
}

const char kLimitedShader[] = R"(
sampler2D diffuse_sampler : register(s0);
sampler2D shadow_sampler : register(s1);
float brightness : register(c31);
float4 main(float4 colour : COLOR0, float2 uv : TEXCOORD0
#if SHADOW
            , float4 shadow_uv : TEXCOORD1
#endif
            ) : COLOR0 {
    float4 result = saturate(2.0 * tex2D(diffuse_sampler, uv) * colour);
#if SHADOW == 1
    result.rgb *= saturate(tex2Dproj(shadow_sampler, shadow_uv).x + 0.5);
#elif SHADOW == 2
    float depth = tex2D(shadow_sampler, shadow_uv.xy / shadow_uv.w).x;
    result.rgb *= saturate((shadow_uv.z / shadow_uv.w - depth >= 0.0 ? 0.0 : 1.0) + 0.3);
#endif
    result.rgb *= brightness;
    return result;
}
)";

inline IDirect3DPixelShader9 *limited_shader(IDirect3DDevice9 *dev, Shader kind) {
    State &s = g_state;
    IDirect3DPixelShader9 *&shader = s.limited[(int)kind];
    if (shader || s.compile_failed) return shader;
    HMODULE compiler = LoadLibraryA("d3dcompiler_47.dll");
    auto compile = compiler ? (decltype(&D3DCompile))(void *)GetProcAddress(compiler, "D3DCompile") : nullptr;
    const char *shadow = kind == Shader::Plain ? "0" : kind == Shader::Shadow ? "1" : "2";
    D3D_SHADER_MACRO macros[] = {{"SHADOW", shadow}, {nullptr, nullptr}};
    ID3DBlob *code = nullptr, *errors = nullptr;
    if (!compile || FAILED(compile(kLimitedShader, sizeof kLimitedShader - 1, nullptr, macros, nullptr, "main", "ps_2_0", 0, 0, &code, &errors)) ||
        FAILED(dev->CreatePixelShader((const DWORD *)code->GetBufferPointer(), &shader))) {
        s.compile_failed = true;
        shader = nullptr;
    }
    if (code) code->Release();
    if (errors) errors->Release();
    return shader;
}

/* Put one of these around a draw call. For a draw of the spray it sets our shader, and puts the game's shader and
 * constant back afterwards. A brightness of 1 only cuts the result at 1, as an 8-bit target does. */
class Draw {
public:
    Draw(IDirect3DDevice9 *dev, bool on, float brightness) {
        if (!on) return;
        DWORD blend = FALSE;
        if (FAILED(dev->GetRenderState(D3DRS_ALPHABLENDENABLE, &blend)) || !blend) return;
        if (FAILED(dev->GetPixelShader(&game_)) || !game_) return;
        Shader kind = kind_of(game_);
        if (kind == Shader::Other || !is_spray(dev)) return;
        IDirect3DPixelShader9 *ours = limited_shader(dev, kind);
        if (!ours) {
            g_state.counts.failed++;
            return;
        }
        float value[4] = {brightness, 0, 0, 0};
        dev->GetPixelShaderConstantF(kBrightnessRegister, constant_, 1);
        dev->SetPixelShaderConstantF(kBrightnessRegister, value, 1);
        dev->SetPixelShader(ours);
        dev_ = dev;
    }
    ~Draw() {
        if (dev_) {
            dev_->SetPixelShader(game_);
            dev_->SetPixelShaderConstantF(kBrightnessRegister, constant_, 1);
        }
        if (game_) game_->Release();
    }
    Draw(const Draw &) = delete;
    Draw &operator=(const Draw &) = delete;

private:
    static bool is_spray(IDirect3DDevice9 *dev) {
        IDirect3DBaseTexture9 *texture = nullptr;
        if (FAILED(dev->GetTexture(0, &texture)) || !texture) return false;
        Image image = image_of(texture);
        texture->Release();
        State &s = g_state;
        DWORD now = GetTickCount();
        if (image == Image::Splash) {
            s.splash_seen = true;
            s.last_splash = now;
            s.counts.splash++;
            return true;
        }
        if (image == Image::Mist) {
            bool wet = s.splash_seen && now - s.last_splash < kRainMemoryMs;
            wet ? s.counts.mist++ : s.counts.mist_left_alone++;
            return wet;
        }
        if (image == Image::Unreadable) s.counts.unreadable++;
        return false;
    }

    IDirect3DDevice9 *dev_ = nullptr;
    IDirect3DPixelShader9 *game_ = nullptr;
    float constant_[4] = {};
};

inline Counts take_counts() {
    Counts counts = g_state.counts;
    g_state.counts = {};
    return counts;
}

} // namespace rain_spray
#endif
