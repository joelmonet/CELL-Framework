// Original Cell Framework implementation; see LICENSE.
#pragma once
// OpenGL 3.3 core entry points used by the GPU canvas, loaded through the
// platform's GetProcAddress. Constants are the published OpenGL values, so
// no system glext.h is needed.
#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>

namespace cell::ui::detail::gl {
using Enum = unsigned;
using Uint = unsigned;
using Int = int;
using Sizei = int;
using Float = float;
using Bitfield = unsigned;
using Sizeiptr = std::ptrdiff_t;

inline constexpr Enum TEXTURE_2D = 0x0DE1, TEXTURE0 = 0x84C0, TEXTURE1 = 0x84C1, TEXTURE2 = 0x84C2, TEXTURE3 = 0x84C3;
inline constexpr Enum RGBA8 = 0x8058, R32F = 0x822E, RGBA = 0x1908, BGRA = 0x80E1, RED = 0x1903;
inline constexpr Enum UNSIGNED_BYTE = 0x1401, FLOAT = 0x1406;
inline constexpr Enum TEXTURE_MIN_FILTER = 0x2801, TEXTURE_MAG_FILTER = 0x2800, NEAREST = 0x2600, LINEAR = 0x2601;
inline constexpr Enum TEXTURE_WRAP_S = 0x2802, TEXTURE_WRAP_T = 0x2803, CLAMP_TO_EDGE = 0x812F;
inline constexpr Enum FRAMEBUFFER = 0x8D40, READ_FRAMEBUFFER = 0x8CA8, DRAW_FRAMEBUFFER = 0x8CA9, COLOR_ATTACHMENT0 = 0x8CE0;
inline constexpr Enum FRAMEBUFFER_COMPLETE = 0x8CD5;
inline constexpr Enum VERTEX_SHADER = 0x8B31, FRAGMENT_SHADER = 0x8B30, COMPILE_STATUS = 0x8B81, LINK_STATUS = 0x8B82;
inline constexpr Enum ARRAY_BUFFER = 0x8892, STREAM_DRAW = 0x88E0;
inline constexpr Enum TRIANGLE_STRIP = 0x0005;
inline constexpr Enum BLEND = 0x0BE2, SCISSOR_TEST = 0x0C11;
inline constexpr Enum ZERO = 0, ONE = 1, SRC_COLOR = 0x0300, ONE_MINUS_SRC_COLOR = 0x0301, SRC_ALPHA = 0x0302,
                      ONE_MINUS_SRC_ALPHA = 0x0303, DST_ALPHA = 0x0304, ONE_MINUS_DST_ALPHA = 0x0305, DST_COLOR = 0x0306;
inline constexpr Enum FUNC_ADD = 0x8006;
inline constexpr Bitfield COLOR_BUFFER_BIT = 0x4000;
inline constexpr Enum PACK_ALIGNMENT = 0x0D05, UNPACK_ALIGNMENT = 0x0CF5, UNPACK_ROW_LENGTH = 0x0CF2;
inline constexpr Enum RENDERER = 0x1F01, VERSION = 0x1F02, NO_ERROR = 0;

struct Functions {
    const unsigned char* (*GetString)(Enum){};
    Enum (*GetError)(){};
    void (*Viewport)(Int, Int, Sizei, Sizei){};
    void (*Enable)(Enum){};
    void (*Disable)(Enum){};
    void (*Scissor)(Int, Int, Sizei, Sizei){};
    void (*ClearColor)(Float, Float, Float, Float){};
    void (*Clear)(Bitfield){};
    void (*BlendFuncSeparate)(Enum, Enum, Enum, Enum){};
    void (*BlendEquation)(Enum){};
    void (*GenTextures)(Sizei, Uint*){};
    void (*DeleteTextures)(Sizei, const Uint*){};
    void (*BindTexture)(Enum, Uint){};
    void (*ActiveTexture)(Enum){};
    void (*TexImage2D)(Enum, Int, Int, Sizei, Sizei, Int, Enum, Enum, const void*){};
    void (*TexSubImage2D)(Enum, Int, Int, Int, Sizei, Sizei, Enum, Enum, const void*){};
    void (*TexParameteri)(Enum, Enum, Int){};
    void (*PixelStorei)(Enum, Int){};
    void (*ReadPixels)(Int, Int, Sizei, Sizei, Enum, Enum, void*){};
    void (*GenFramebuffers)(Sizei, Uint*){};
    void (*DeleteFramebuffers)(Sizei, const Uint*){};
    void (*BindFramebuffer)(Enum, Uint){};
    void (*FramebufferTexture2D)(Enum, Enum, Enum, Uint, Int){};
    Enum (*CheckFramebufferStatus)(Enum){};
    void (*BlitFramebuffer)(Int, Int, Int, Int, Int, Int, Int, Int, Bitfield, Enum){};
    Uint (*CreateShader)(Enum){};
    void (*ShaderSource)(Uint, Sizei, const char* const*, const Int*){};
    void (*CompileShader)(Uint){};
    void (*GetShaderiv)(Uint, Enum, Int*){};
    void (*GetShaderInfoLog)(Uint, Sizei, Sizei*, char*){};
    void (*DeleteShader)(Uint){};
    Uint (*CreateProgram)(){};
    void (*AttachShader)(Uint, Uint){};
    void (*LinkProgram)(Uint){};
    void (*GetProgramiv)(Uint, Enum, Int*){};
    void (*GetProgramInfoLog)(Uint, Sizei, Sizei*, char*){};
    void (*DeleteProgram)(Uint){};
    void (*UseProgram)(Uint){};
    Int (*GetUniformLocation)(Uint, const char*){};
    void (*Uniform1i)(Int, Int){};
    void (*Uniform1f)(Int, Float){};
    void (*Uniform2f)(Int, Float, Float){};
    void (*Uniform4f)(Int, Float, Float, Float, Float){};
    void (*UniformMatrix3fv)(Int, Sizei, unsigned char, const Float*){};
    void (*GenVertexArrays)(Sizei, Uint*){};
    void (*DeleteVertexArrays)(Sizei, const Uint*){};
    void (*BindVertexArray)(Uint){};
    void (*GenBuffers)(Sizei, Uint*){};
    void (*DeleteBuffers)(Sizei, const Uint*){};
    void (*BindBuffer)(Enum, Uint){};
    void (*BufferData)(Enum, Sizeiptr, const void*, Enum){};
    void (*VertexAttribPointer)(Uint, Int, Enum, unsigned char, Sizei, const void*){};
    void (*EnableVertexAttribArray)(Uint){};
    void (*VertexAttribDivisor)(Uint, Uint){};
    void (*DrawArrays)(Enum, Int, Sizei){};
    void (*DrawArraysInstanced)(Enum, Int, Sizei, Sizei){};
    void (*Finish)(){};
    void (*Flush)(){};

    using Loader = void* (*)(const char*, void*);
    // False, with the missing name in `missing`, when an entry point is absent.
    bool load(Loader loader, void* user, std::string& missing) {
        bool ok = true;
        const auto get = [&](auto& target, const char* name) {
            target = reinterpret_cast<std::remove_reference_t<decltype(target)>>(loader(name, user));
            if (!target && ok) { ok = false; missing = name; }
        };
#define CELL_GL(name) get(name, "gl" #name)
        CELL_GL(GetString); CELL_GL(GetError); CELL_GL(Viewport); CELL_GL(Enable); CELL_GL(Disable); CELL_GL(Scissor);
        CELL_GL(ClearColor); CELL_GL(Clear); CELL_GL(BlendFuncSeparate); CELL_GL(BlendEquation); CELL_GL(GenTextures);
        CELL_GL(DeleteTextures); CELL_GL(BindTexture); CELL_GL(ActiveTexture); CELL_GL(TexImage2D); CELL_GL(TexSubImage2D);
        CELL_GL(TexParameteri); CELL_GL(PixelStorei); CELL_GL(ReadPixels); CELL_GL(GenFramebuffers); CELL_GL(DeleteFramebuffers);
        CELL_GL(BindFramebuffer); CELL_GL(FramebufferTexture2D); CELL_GL(CheckFramebufferStatus); CELL_GL(BlitFramebuffer);
        CELL_GL(CreateShader); CELL_GL(ShaderSource); CELL_GL(CompileShader); CELL_GL(GetShaderiv); CELL_GL(GetShaderInfoLog);
        CELL_GL(DeleteShader); CELL_GL(CreateProgram); CELL_GL(AttachShader); CELL_GL(LinkProgram); CELL_GL(GetProgramiv);
        CELL_GL(GetProgramInfoLog); CELL_GL(DeleteProgram); CELL_GL(UseProgram); CELL_GL(GetUniformLocation); CELL_GL(Uniform1i);
        CELL_GL(Uniform1f); CELL_GL(Uniform2f); CELL_GL(Uniform4f); CELL_GL(UniformMatrix3fv); CELL_GL(GenVertexArrays);
        CELL_GL(DeleteVertexArrays); CELL_GL(BindVertexArray); CELL_GL(GenBuffers); CELL_GL(DeleteBuffers); CELL_GL(BindBuffer);
        CELL_GL(BufferData); CELL_GL(VertexAttribPointer); CELL_GL(EnableVertexAttribArray); CELL_GL(VertexAttribDivisor);
        CELL_GL(DrawArrays); CELL_GL(DrawArraysInstanced); CELL_GL(Finish); CELL_GL(Flush);
#undef CELL_GL
        return ok;
    }
};
} // namespace cell::ui::detail::gl
