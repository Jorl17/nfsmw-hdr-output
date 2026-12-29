/* Recognises a Direct3D 9 pixel shader of the game by a hash of its bytecode, without the comments in it. */
#ifndef SHADER_CODE_H
#define SHADER_CODE_H

#include <windows.h>
#include <d3d9.h>
#include <cstdint>

namespace shader_code {

const uint64_t kHashStart = 0xcbf29ce484222325ull;

inline uint64_t hash_bytes(uint64_t hash, const void *data, size_t size) {
    const unsigned char *bytes = (const unsigned char *)data;
    for (size_t i = 0; i < size; i++) hash = (hash ^ bytes[i]) * 0x100000001b3ull;
    return hash;
}

/* 0 when the bytecode cannot be read. */
inline uint64_t hash_of(IDirect3DPixelShader9 *shader) {
    DWORD code[1024];
    UINT size = 0;
    if (FAILED(shader->GetFunction(nullptr, &size)) || size > sizeof code || FAILED(shader->GetFunction(code, &size))) return 0;
    uint64_t hash = kHashStart;
    for (UINT i = 0; i < size / 4;) {
        if ((code[i] & 0xffff) == D3DSIO_COMMENT) {
            i += 1 + ((code[i] >> 16) & 0x7fff);
            continue;
        }
        hash = hash_bytes(hash, &code[i], 4);
        if (code[i++] == D3DPS_END()) break;
    }
    return hash;
}

} // namespace shader_code
#endif
