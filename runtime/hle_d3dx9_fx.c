// ID3DXEffect without an HLSL compiler: every effect source the game loads is recognised by the FNV-1a
// hash of its text and mapped to a hand-written table (parameters, techniques, passes) whose pixel shaders
// were translated to GLSL by hand. Vertex processing stays fixed function (none of the game's passes has
// a VertexShader), see gfx.h for how the PS is combined with the FFP vertex stage.
//
// Handles (D3DXHANDLE): 0x100 + parameter index, 0x200 + technique index, 0x300 + technique * 16 + pass;
// anything else is taken as a guest pointer to a name (D3DX accepts names wherever a handle is expected).
// Parameters are listed in declaration order. Float values live in a per-effect table and are uploaded as
// uniforms at every draw of an active pass (so CommitChanges is implicit for them).
//
// Pass state, as D3DX applies it at BeginPass:
//   - PixelShader -> gfx_cur_ps.
//   - each sampler the pass's shader uses gets a register s0, s1, ... in declaration order (fxc's
//     allocation); the sampler's "Texture = <param>" goes to device stage = register (SetTexture), its listed
//     sampler states to that stage's sampler states; states it does not list stay whatever the device has.
//     A sampler without Texture (TexSample_Empty) samples whatever the game set on that stage.
//   - listed render states (AlphaBlendEnable = True, ...) go to the device render states.
//   Begin (flags 0, the only value the game uses) saves every state the technique's passes set and End
//   restores it (D3DX's state block), including the stage textures.
// MRT: a pass returning a struct with COLOR0..COLORn writes o_color, o_color1.. (all members, zero-initialised
// ones as 0, as the compiled shader does); nout = n + 1 sets glDrawBuffers. D3D9 alpha test uses oC0.alpha.
// Matrix convention: float2x2 parameters are stored row-major as (_11, _12, _21, _22) (SetMatrix takes them
// from the D3DXMATRIX) in a vec4 uniform; HLSL mul(row vector v, M) is written out in GLSL as
// vec2(v.x * m.x + v.y * m.z, v.x * m.y + v.y * m.w). (No 4x4 matrix parameters in the game's effects; the
// rule for them would be glUniformMatrix4fv(transpose = GL_FALSE) on the D3D matrix and mul(v, M) -> M * v.)
// HLSL -> GLSL notes: tex2D -> texture, lerp -> mix, clamp(x, a, b) -> min(max(x, a), b) (HLSL semantics,
// also for a > b), implicit truncation (float3 * float2 -> float2) written as .xy, scalar -> float4 splat.
#include "gfx.h"
#include "com_util.h"

// ---- effect definitions ------------------------------------------------------------------------------
enum { P_FLOAT, P_SAMPLER, P_TEXTURE, P_MAT2 };
typedef struct {
    const char *name; int type, nfloats; float def[4];   // P_FLOAT: def = initial value
    int tex;                                             // P_SAMPLER: index of the texture parameter, -1 = none
    u32 st[6][2];                                        // P_SAMPLER: listed sampler states (D3DSAMP_*, value), 0-terminated
} fx_param_def;
typedef struct {
    const char *name; const char *ps;
    int nout;                   // colour outputs written
    int nsamp; int samp[4];     // sampler parameter per register s0..
    u32 rs[5][2];               // render states set by the pass, 0-terminated
} fx_pass_def;
typedef struct { const char *name; int npasses; fx_pass_def pass[2]; } fx_tech_def;
#define FX_PARAMS 24
#define FX_TECHS 6
typedef struct {
    u32 hash, len;
    const char *label;
    int nparams; fx_param_def param[FX_PARAMS];
    int ntech; fx_tech_def tech[FX_TECHS];
    const char *ps_common;    // declarations shared by the passes (put before each pass body)
} fx_def;

#define SAMP(n) {n, P_SAMPLER, 0, {0}, -1}
#define SAMPT(n, t, ...) {n, P_SAMPLER, 0, {0}, t, {__VA_ARGS__}}
#define TEX(n) {n, P_TEXTURE, 0, {0}, -1}
#define FLT(n, k, ...) {n, P_FLOAT, k, {__VA_ARGS__}, -1}
#define LINEAR_MINMAG {D3DSAMP_MINFILTER, D3DTEXF_LINEAR}, {D3DSAMP_MAGFILTER, D3DTEXF_LINEAR}
#define POINT_MINMAG {D3DSAMP_MINFILTER, D3DTEXF_POINT}, {D3DSAMP_MAGFILTER, D3DTEXF_POINT}
#define RS_2D_PASS {{D3DRS_ALPHABLENDENABLE, 1}, {D3DRS_ALPHATESTENABLE, 0}, {D3DRS_ZENABLE, 0}, {D3DRS_ZWRITEENABLE, 0}}
#define MRT2 "out vec4 o_color1;\n"
#define MRT3 "out vec4 o_color1;\nout vec4 o_color2;\n"

// fx #0: character drawing (6672 bytes, loaded from 0x51017f). Techniques:
//   TecCharaDraw      ps_2_0 PS_CharaSmooth_Edge:   transparent texels with >= 2 opaque 4-neighbours get their average
//                     (alpha 1), with exactly one get fEdgeColor; opaque texels next to >= 2 transparent neighbours get
//                     alpha 1/count. Result * COLOR0 + COLOR1.
//   TecCharaDrawEx    ps_3_0 PS_CharaSmooth_EdgeEx: same edge rule, plus smoothing of opaque texels from equal neighbours.
//   TecCharaDraw_Edge ps_2_0 PS_Chara_Edge:         outline only: transparent texels with exactly one opaque neighbour
//                     get fEdgeColor * COLOR0 + COLOR1, everything else outputs 0.
// Sampler TexSample_Empty has no texture/states in the effect: it is register s0 = device stage 0.
#define CHARA_COMMON                                                                                          \
    "uniform sampler2D TexSample_Empty;\n"                                                                    \
    "uniform vec2 fTexelX;\n"                                                                                 \
    "uniform vec4 fEdgeColor;\n"                                                                              \
    "vec4 tx(float x, float y) { return texture(TexSample_Empty, vec2(x, y)); }\n"
static const char ps_chara_smooth_edge[] =
    "void main() {\n"
    "    vec2 uv = v_tex0.xy;\n"
    "    vec4 outc = tx(uv.x, uv.y), color;\n"
    "    int iCnt = 0, iAlphaCnt = 0;\n"
    "    if (outc.a == 0.0) {\n"
    "        outc = vec4(0.0);\n"
    "        color = tx(uv.x + fTexelX.x, uv.y); if (color.a != 0.0) { outc += color; iCnt++; }\n"
    "        color = tx(uv.x - fTexelX.x, uv.y); if (color.a != 0.0) { outc += color; iCnt++; }\n"
    "        color = tx(uv.x, uv.y + fTexelX.y); if (color.a != 0.0) { outc += color; iCnt++; }\n"
    "        color = tx(uv.x, uv.y - fTexelX.y); if (color.a != 0.0) { outc += color; iCnt++; }\n"
    "        if (iCnt > 1) { outc.rgb /= float(iCnt); outc.a = 1.0; }\n"
    "        else if (iCnt == 1) outc = fEdgeColor;\n"
    "    } else {\n"
    "        if (tx(uv.x, uv.y - fTexelX.y).a == 0.0) iAlphaCnt++;\n"
    "        if (tx(uv.x + fTexelX.x, uv.y).a == 0.0) iAlphaCnt++;\n"
    "        if (tx(uv.x, uv.y + fTexelX.y).a == 0.0) iAlphaCnt++;\n"
    "        if (tx(uv.x - fTexelX.x, uv.y).a == 0.0) iAlphaCnt++;\n"
    "        if (iAlphaCnt > 1) outc.a = 1.0 / float(iAlphaCnt);\n"
    "    }\n"
    "    vec4 c = outc * v_diffuse + v_specular;\n"
    "    d3d_alpha_test(c.a);\n"
    "    o_color = c;\n"
    "}\n";
static const char ps_chara_smooth_edge_ex[] =
    "void main() {\n"
    "    vec2 uv = v_tex0.xy;\n"
    "    vec4 outc = tx(uv.x, uv.y), color;\n"
    "    vec4 ct[4];\n"
    "    int iCnt = 0, iAlphaCnt = 0;\n"
    "    if (outc.a == 0.0) {\n"
    "        outc = vec4(0.0);\n"
    "        color = tx(uv.x + fTexelX.x, uv.y); if (color.a != 0.0) { outc += color; iCnt++; }\n"
    "        color = tx(uv.x - fTexelX.x, uv.y); if (color.a != 0.0) { outc += color; iCnt++; }\n"
    "        color = tx(uv.x, uv.y + fTexelX.y); if (color.a != 0.0) { outc += color; iCnt++; }\n"
    "        color = tx(uv.x, uv.y - fTexelX.y); if (color.a != 0.0) { outc += color; iCnt++; }\n"
    "        if (iCnt > 1) { outc.rgb /= float(iCnt); outc.a = 1.0; }\n"
    "        else if (iCnt == 1) outc = fEdgeColor;\n"
    "    } else {\n"
    "        color = vec4(0.0);\n"
    "        ct[0] = tx(uv.x, uv.y - fTexelX.y); if (ct[0].a == 0.0) iAlphaCnt++;\n"
    "        ct[1] = tx(uv.x + fTexelX.x, uv.y); if (ct[1].a == 0.0) iAlphaCnt++;\n"
    "        ct[2] = tx(uv.x, uv.y + fTexelX.y); if (ct[2].a == 0.0) iAlphaCnt++;\n"
    "        ct[3] = tx(uv.x - fTexelX.x, uv.y); if (ct[3].a == 0.0) iAlphaCnt++;\n"
    "        if (iAlphaCnt <= 1) {\n"
    // any(a - b) == 0  <=>  a == b
    "            if (all(equal(ct[0], ct[1]))) { color += ct[0]; iCnt++; }\n"
    "            if (all(equal(ct[1], ct[2]))) { color += ct[1]; iCnt++; }\n"
    "            if (all(equal(ct[2], ct[3]))) { color += ct[2]; iCnt++; }\n"
    "            if (all(equal(ct[3], ct[0]))) { color += ct[3]; iCnt++; }\n"
    "            if (iCnt == 4) { }\n"
    "            else if (iCnt != 0) outc = color / float(iCnt);\n"
    "            else outc = (ct[0] + ct[1] + ct[2] + ct[3] + outc) * 0.2;\n"
    "        } else {\n"
    "            outc.a = 1.0 / float(iAlphaCnt);\n"
    "        }\n"
    "    }\n"
    "    vec4 c = outc * v_diffuse + v_specular;\n"
    "    d3d_alpha_test(c.a);\n"
    "    o_color = c;\n"
    "}\n";
static const char ps_chara_edge[] =
    "void main() {\n"
    "    vec2 uv = v_tex0.xy;\n"
    "    vec4 c = vec4(0.0);\n"
    "    if (tx(uv.x, uv.y).a == 0.0) {\n"
    "        int iCnt = 0;\n"
    "        if (tx(uv.x + fTexelX.x, uv.y).a != 0.0) iCnt++;\n"
    "        if (tx(uv.x - fTexelX.x, uv.y).a != 0.0) iCnt++;\n"
    "        if (tx(uv.x, uv.y + fTexelX.y).a != 0.0) iCnt++;\n"
    "        if (tx(uv.x, uv.y - fTexelX.y).a != 0.0) iCnt++;\n"
    "        if (iCnt == 1) c = fEdgeColor * v_diffuse + v_specular;\n"
    "    }\n"
    "    d3d_alpha_test(c.a);\n"
    "    o_color = c;\n"
    "}\n";

// fx #1: MagicCircuit gauge (1274 bytes). TecMagicCircuitDraw ps_2_0: texture * COLOR0 + COLOR1, then a highlight
// band: where |(u - fSU) / fWidth - fValue| (or that minus 1, wrapping) is below 0.35, rgb is lerped towards fColor.
#define MC_COMMON                                                                                             \
    "uniform sampler2D TexSample_Empty;\n"                                                                    \
    "uniform float fValue, fSU, fWidth, fColor;\n"
static const char ps_magic_circuit[] =
    "void main() {\n"
    "    vec4 c = texture(TexSample_Empty, v_tex0.xy) * v_diffuse + v_specular;\n"
    "    float fpos = abs(((v_tex0.x - fSU) / fWidth) - fValue);\n"
    "    bool lit = true;\n"
    "    if (fpos >= 0.35) { fpos = abs(fpos - 1.0); if (fpos >= 0.35) lit = false; }\n"
    "    if (lit) { fpos = 1.0 - (fpos / 0.35); c.rgb = mix(c.rgb, vec3(fColor), fpos); }\n"
    "    d3d_alpha_test(c.a);\n"
    "    o_color = c;\n"
    "}\n";

// fx #2: bloom / monochrome (5707 bytes, "TecBloom_*", "TecMono*"). Bloom passes work in a sub-rectangle of
// the textures: uv = diff_uv + texcoord * diff_wh.
//   TecBloom_Make P0 PS_TecBloom_0: 7-tap horizontal box blur of diffuse_texture (point) -> COLOR1
//                 P1 PS_TecBloom_1: 7-tap vertical box blur of temp_textureA (linear)  -> COLOR2
//   TecBloom_Blt  PS_TecBloom_2:      temp_textureB (linear) lerped towards src_texture (point) by its alpha * fValue,
//                                     alpha = src alpha == 0 ? 0 : 1; * COLOR0 + COLOR1 -> COLOR0
//   TecBloom_Fill PS_TecBloom_2_Fill: temp_textureB (point) * COLOR0 + COLOR1 -> COLOR0
//   TecMono / TecMonoFill: (stage-0 texture / tex_r) * COLOR0 + COLOR1, rgb pulled towards the grey average by
//                 fPower.rgb (1 = original colour)
// The bloom shaders return a 3-member struct: unwritten members are 0.
#define BLOOM_COMMON                                                                                          \
    MRT3                                                                                                      \
    "uniform sampler2D TexSample_Empty, TexSample_Target, DiffuseTextureSampler, Tex_TempA, Tex_TempB,\n"     \
    "                  Tex_TempB_Point, Tex_Src;\n"                                                           \
    "uniform float fValue, fShift;\n"                                                                         \
    "uniform vec2 diff_uv, diff_wh, diff_texel, src_uv, src_wh;\n"                                            \
    "uniform vec4 fPower;\n"                                                                                  \
    "void PSFunc_Mono(inout vec4 pF) {\n"                                                                     \
    "    float col = (pF.x + pF.y + pF.z) / 3.0;\n"                                                           \
    "    pF.xyz = col + (pF.xyz - col) * fPower.xyz;\n"                                                       \
    "}\n"
static const char ps_bloom_0[] =
    "void main() {\n"
    "    vec4 outv = vec4(0.0);\n"
    "    vec2 uvsample = v_tex0.xy * diff_wh;\n"
    "    vec2 uvstep = vec2(diff_texel.x * fValue * fShift, 0.0);\n"
    "    uvsample -= uvstep * 3.0;\n"
    "    for (int i = 0; i < 7; i++) {\n"
    "        vec2 uvtmp = vec2(min(max(uvsample.x, 0.0), diff_wh.x - diff_texel.x * 0.5), uvsample.y);\n"
    "        outv += texture(DiffuseTextureSampler, diff_uv + uvtmp);\n"
    "        uvsample += uvstep;\n"
    "    }\n"
    "    outv /= 7.0;\n"
    "    d3d_alpha_test(0.0);\n"
    "    o_color = vec4(0.0); o_color1 = outv; o_color2 = vec4(0.0);\n"
    "}\n";
static const char ps_bloom_1[] =
    "void main() {\n"
    "    vec4 outv = vec4(0.0);\n"
    "    vec2 uvsample = v_tex0.xy * diff_wh;\n"
    "    vec2 uvstep = vec2(0.0, diff_texel.y * fValue * fShift);\n"
    "    uvsample -= uvstep * 3.0;\n"
    "    for (int i = 0; i < 7; i++) {\n"
    "        vec2 uvtmp = vec2(uvsample.x, min(max(uvsample.y, 0.0), diff_wh.y - diff_texel.y * 0.5));\n"
    "        outv += texture(Tex_TempA, diff_uv + uvtmp);\n"
    "        uvsample += uvstep;\n"
    "    }\n"
    "    outv /= 7.0;\n"
    "    d3d_alpha_test(0.0);\n"
    "    o_color = vec4(0.0); o_color1 = vec4(0.0); o_color2 = outv;\n"
    "}\n";
static const char ps_bloom_2[] =
    "void main() {\n"
    "    vec2 tc = diff_uv + v_tex0.xy * diff_wh;\n"
    "    vec4 srctx_color = texture(Tex_Src, src_uv + v_tex0.xy * src_wh);\n"
    "    vec4 outv = texture(Tex_TempB, tc);\n"
    "    outv = mix(outv, srctx_color, srctx_color.a * fValue);\n"
    "    outv.a = srctx_color.a == 0.0 ? 0.0 : 1.0;\n"
    "    vec4 c = outv * v_diffuse + v_specular;\n"
    "    d3d_alpha_test(c.a);\n"
    "    o_color = c; o_color1 = vec4(0.0); o_color2 = vec4(0.0);\n"
    "}\n";
static const char ps_bloom_2_fill[] =
    "void main() {\n"
    "    vec4 c = texture(Tex_TempB_Point, diff_uv + v_tex0.xy * diff_wh) * v_diffuse + v_specular;\n"
    "    d3d_alpha_test(c.a);\n"
    "    o_color = c; o_color1 = vec4(0.0); o_color2 = vec4(0.0);\n"
    "}\n";
static const char ps_mono[] =
    "void main() {\n"
    "    vec4 c = texture(TexSample_Empty, v_tex0.xy) * v_diffuse + v_specular;\n"
    "    PSFunc_Mono(c);\n"
    "    d3d_alpha_test(c.a);\n"
    "    o_color = c;\n"
    "}\n";
static const char ps_mono_fill[] =
    "void main() {\n"
    "    vec4 c = texture(TexSample_Target, v_tex0.xy) * v_diffuse + v_specular;\n"
    "    PSFunc_Mono(c);\n"
    "    d3d_alpha_test(c.a);\n"
    "    o_color = c;\n"
    "}\n";

// fx #3: "sakura" bloom (3446 bytes).
//   TecSakuraBloom        PS_0_Bloom:   stage-0 texture * COLOR0 + COLOR1 -> COLOR0 and COLOR1
//   TecSakuraBloom_Ready  PS_0_Ready:   COLOR1 = COLOR2 = (0,0,0,1), COLOR0 = 0
//   TecSakuraBloom_Update P0 PS_0_Update0: 9-tap weighted blur of targetTex0 along bloom_texelA -> COLOR2
//                         P1 PS_0_Update1: same of targetTex1 along bloom_texelB             -> COLOR1
#define SAKURA_COMMON                                                                                         \
    MRT3                                                                                                      \
    "uniform sampler2D TexSample_Empty, Tex_Target0, Tex_Target1;\n"                                          \
    "uniform vec2 bloom_texelA, bloom_texelB;\n"                                                              \
    "vec4 blur9(sampler2D s, vec2 uv, vec2 d) {\n"                                                            \
    "    return texture(s, uv + d * 4.0) * 0.05 + texture(s, uv + d * 3.0) * 0.075 + texture(s, uv + d * 2.0) * 0.1\n" \
    "         + texture(s, uv + d * 1.0) * 0.15 + texture(s, uv + d * 0.0) * 0.25 + texture(s, uv + d * -1.0) * 0.15\n" \
    "         + texture(s, uv + d * -2.0) * 0.1 + texture(s, uv + d * -3.0) * 0.075 + texture(s, uv + d * -4.0) * 0.05;\n" \
    "}\n"
static const char ps_sakura_bloom[] =   // (OUTPUT_PS0: two outputs)
    "void main() {\n"
    "    vec4 c = texture(TexSample_Empty, v_tex0.xy) * v_diffuse + v_specular;\n"
    "    d3d_alpha_test(c.a);\n"
    "    o_color = c; o_color1 = c; o_color2 = vec4(0.0);\n"
    "}\n";
static const char ps_sakura_ready[] =
    "void main() {\n"
    "    d3d_alpha_test(0.0);\n"
    "    o_color = vec4(0.0); o_color1 = vec4(0.0, 0.0, 0.0, 1.0); o_color2 = vec4(0.0, 0.0, 0.0, 1.0);\n"
    "}\n";
static const char ps_sakura_update0[] =
    "void main() {\n"
    "    vec4 c = blur9(Tex_Target0, v_tex0.xy, bloom_texelA) * v_diffuse + v_specular;\n"
    "    d3d_alpha_test(0.0);\n"
    "    o_color = vec4(0.0); o_color1 = vec4(0.0); o_color2 = c;\n"
    "}\n";
static const char ps_sakura_update1[] =   // (OUTPUT_PS0: two outputs)
    "void main() {\n"
    "    vec4 c = blur9(Tex_Target1, v_tex0.xy, bloom_texelB) * v_diffuse + v_specular;\n"
    "    d3d_alpha_test(0.0);\n"
    "    o_color = vec4(0.0); o_color1 = c; o_color2 = vec4(0.0);\n"
    "}\n";

// fx #4: pattern fade (1983 bytes). TecFade_ExFade0 / ExFade1 (identical): stage-0 texture * COLOR0 + COLOR1 with
// alpha replaced by a threshold of the fade pattern tex_Fade (red channel) driven by fPower (1 = fully transparent).
#define FADE_COMMON                                                                                           \
    "uniform sampler2D TexSample_Empty, TexSample_Fade;\n"                                                    \
    "uniform float fPower;\n"
static const char ps_exfade[] =
    "void main() {\n"
    "    vec4 c = texture(TexSample_Empty, v_tex0.xy) * v_diffuse + v_specular;\n"
    "    vec4 FadeColor = texture(TexSample_Fade, v_tex0.xy);\n"
    "    float fPow = max(0.0, (1.0 - fPower) * 2.0);\n"
    "    float fAPow = min(max(fPow - 1.0, 0.0), 1.0);\n"
    "    float fBPow = 1.0 - min(max(fPow, 0.0), 1.0);\n"
    "    c.a = min(max(fAPow + max(0.0, FadeColor.x - fBPow), 0.0), 1.0);\n"
    "    d3d_alpha_test(c.a);\n"
    "    o_color = c;\n"
    "}\n";

// fx #5: 2D normal-map refraction (TecNormal, TecNormalAngle; two passes each).
//   P0: diffuse_texture sampled at an offset given by normal_texture (x mirrored) * diff_texel * fPower, clamped to
//       [0, diff_size] -> COLOR1 (COLOR0 = 0). The Angle variant maps texcoords through diff_texel_matrix.
//   P1: temp_texture * COLOR0 + COLOR1, alpha * normal_texture alpha -> COLOR0.
#define NORMAL_COMMON                                                                                         \
    MRT2                                                                                                      \
    "uniform sampler2D Tex_Temp, TexSample_Normal, TexSample_Diffuse;\n"                                      \
    "uniform vec2 diff_texel, diff_uv, diff_wh, diff_size;\n"                                                 \
    "uniform float fPower;\n"                                                                                 \
    "uniform vec4 diff_texel_matrix;\n"   /* row-major _11 _12 _21 _22 */                                     \
    "vec2 GetAngPosUV(vec2 uv) {\n"                                                                           \
    "    return vec2(uv.x * diff_texel_matrix.x + uv.y * diff_texel_matrix.z, uv.x * diff_texel_matrix.y + uv.y * diff_texel_matrix.w);\n" \
    "}\n"                                                                                                     \
    "vec3 normal_vec(vec2 uv) {\n"                                                                            \
    "    vec3 n = normalize(2.0 * texture(TexSample_Normal, uv).xyz - 1.0);\n"                                \
    "    n.x = -n.x;\n"                                                                                       \
    "    return n;\n"                                                                                         \
    "}\n"
static const char ps_normal_p0[] =
    "void main() {\n"
    "    vec3 normalVec = normal_vec(v_tex0.xy);\n"
    "    vec2 d_uv = diff_uv + normalVec.xy * diff_texel * fPower + diff_wh * v_tex0.xy;\n"
    "    d_uv = min(max(d_uv, vec2(0.0)), diff_size);\n"
    "    d3d_alpha_test(0.0);\n"
    "    o_color = vec4(0.0); o_color1 = texture(TexSample_Diffuse, d_uv);\n"
    "}\n";
static const char ps_normal_p1[] =
    "void main() {\n"
    "    vec4 normalColor = texture(TexSample_Normal, v_tex0.xy);\n"
    "    vec4 c = texture(Tex_Temp, diff_uv + diff_wh * v_tex0.xy) * v_diffuse + v_specular;\n"
    "    c.a *= normalColor.a;\n"
    "    d3d_alpha_test(c.a);\n"
    "    o_color = c; o_color1 = vec4(0.0);\n"   // (OUTPUT_PS1 has COLOR0 only; o_color1 is not a draw buffer: nout = 1)
    "}\n";
static const char ps_normal_ang_p0[] =
    "void main() {\n"
    "    vec3 normalVec = normal_vec(v_tex0.xy);\n"
    "    vec2 d_uv = diff_uv + GetAngPosUV(v_tex0.xy + normalVec.xy * diff_texel * fPower);\n"
    "    d_uv = min(max(d_uv, vec2(0.0)), diff_size);\n"
    "    d3d_alpha_test(0.0);\n"
    "    o_color = vec4(0.0); o_color1 = texture(TexSample_Diffuse, d_uv);\n"
    "}\n";
static const char ps_normal_ang_p1[] =
    "void main() {\n"
    "    vec4 normalColor = texture(TexSample_Normal, v_tex0.xy);\n"
    "    vec4 c = texture(Tex_Temp, diff_uv + GetAngPosUV(v_tex0.xy)) * v_diffuse + v_specular;\n"
    "    c.a *= normalColor.a;\n"
    "    d3d_alpha_test(c.a);\n"
    "    o_color = c; o_color1 = vec4(0.0);\n"
    "}\n";

// fx #6: horizontal noise distortion (TecNoise, two passes, pass states: blend on, alpha test / Z off).
//   P0: diffuse_texture at diff_uv + texcoord * diff_wh shifted in x by (tex_Noise(0, v).r * 2 - 1) * fValue *
//       diff_uv.x * fPower (wrapping once at diff_wh.x) -> COLOR1 (COLOR0 = 0).
//   P1: temp_texture at the same rectangle * COLOR0 + COLOR1 -> COLOR0.
#define NOISE_COMMON                                                                                          \
    MRT2                                                                                                      \
    "uniform sampler2D DiffuseTextureSampler, Tex_Temp, Tex_Noise;\n"                                         \
    "uniform float fPower, fValue;\n"                                                                         \
    "uniform vec2 diff_uv, diff_wh;\n"
static const char ps_noise_0[] =
    "void main() {\n"
    "    vec2 tc = diff_uv + v_tex0.xy * diff_wh;\n"
    "    vec4 NoiseColor = texture(Tex_Noise, vec2(0.0, v_tex0.y));\n"
    "    float fShift = NoiseColor.r * 2.0 - 1.0;\n"
    "    tc.x += fShift * (fValue * diff_uv.x * fPower);\n"
    "    if (tc.x >= diff_wh.x) tc.x -= diff_wh.x;\n"
    "    d3d_alpha_test(0.0);\n"
    "    o_color = vec4(0.0); o_color1 = texture(DiffuseTextureSampler, tc);\n"
    "}\n";
static const char ps_noise_1[] =
    "void main() {\n"
    "    vec4 c = texture(Tex_Temp, diff_uv + v_tex0.xy * diff_wh) * v_diffuse + v_specular;\n"
    "    d3d_alpha_test(c.a);\n"
    "    o_color = c; o_color1 = vec4(0.0);\n"
    "}\n";

// fx #7: background radial blur (6864 bytes, BgPointBlur; pass states: blend on, alpha test / Z off).
//   P0 PS_0_Normal: 8-tap blur of diffuse_texture along the direction away from the rectangle centre (diff_wh / 2)
//      by fPower * 0.2, scaled by (1 + fColorHosei * fValue) -> COLOR1; the unblurred texel likewise -> COLOR2.
//   P1 PS_1_Normal: temp_texture1 (half-desaturated by fValue) blended with temp_texture0 sampled at an offset
//      along the radial direction scaled by normal_texture.r * fPower * 3 (also half-desaturated), weight
//      alpha * normal.r; alpha 1 -> COLOR0.
#define BGBLUR_COMMON                                                                                         \
    MRT3                                                                                                      \
    "uniform sampler2D DiffuseTextureSampler, Tex_Temp0, Tex_Temp1, Tex_Normal;\n"                            \
    "uniform float fColorHosei, fPower, fValue;\n"                                                            \
    "uniform vec2 diff_centeruv, diff_uv, diff_wh;\n"
static const char ps_bgblur_0[] =
    "void main() {\n"
    "    vec2 tc = diff_uv + v_tex0.xy * diff_wh;\n"
    "    vec2 tcp = diff_wh / 2.0 - tc;\n"
    "    vec4 diff_color = texture(DiffuseTextureSampler, tc);\n"
    "    vec2 nor_v = normalize(tcp) * (fPower * 0.2);\n"
    "    vec4 outv = vec4(0.0);\n"
    "    outv += texture(DiffuseTextureSampler, tc + nor_v * 1.0) * 0.244;\n"
    "    outv += texture(DiffuseTextureSampler, tc + nor_v * 2.0) * 0.189;\n"
    "    outv += texture(DiffuseTextureSampler, tc + nor_v * 3.0) * 0.162;\n"
    "    outv += texture(DiffuseTextureSampler, tc + nor_v * 4.0) * 0.135;\n"
    "    outv += texture(DiffuseTextureSampler, tc + nor_v * 5.0) * 0.108;\n"
    "    outv += texture(DiffuseTextureSampler, tc + nor_v * 6.0) * 0.081;\n"
    "    outv += texture(DiffuseTextureSampler, tc + nor_v * 7.0) * 0.054;\n"
    "    outv += texture(DiffuseTextureSampler, tc + nor_v * 8.0) * 0.027;\n"
    "    d3d_alpha_test(0.0);\n"
    "    o_color = vec4(0.0);\n"
    "    o_color1 = outv * (1.0 + fColorHosei * fValue);\n"
    "    o_color2 = diff_color * (1.0 + fColorHosei * fValue);\n"
    "}\n";
static const char ps_bgblur_1[] =
    "void main() {\n"
    "    vec2 tc = diff_uv + v_tex0.xy * diff_wh;\n"
    "    vec2 tcp = diff_centeruv - tc;\n"
    "    vec4 diff_color = texture(Tex_Temp1, tc);\n"
    "    vec4 normal_color = texture(Tex_Normal, v_tex0.xy);\n"
    "    tcp = normalize(tcp) * normal_color.r * fPower * 3.0;\n"
    "    vec4 OutColor = texture(Tex_Temp0, tc + tcp) * v_diffuse + v_specular;\n"
    "    float alpha = OutColor.a * normal_color.r;\n"
    "    vec4 c = vec4((diff_color.r + diff_color.g + diff_color.b) / 3.0);\n"
    "    c = (c + diff_color) * 0.5;\n"
    "    c = mix(diff_color, c, fValue);\n"
    "    vec4 ColorTmp = vec4((OutColor.r + OutColor.g + OutColor.b) / 3.0);\n"
    "    ColorTmp = (ColorTmp + OutColor) * 0.5;\n"
    "    ColorTmp = mix(OutColor, ColorTmp, fValue);\n"
    "    c = mix(c, ColorTmp, alpha);\n"
    "    c.a = 1.0;\n"
    "    d3d_alpha_test(c.a);\n"
    "    o_color = c; o_color1 = vec4(0.0); o_color2 = vec4(0.0);\n"
    "}\n";

static const fx_def fx_defs[] = {
    {0x30bbd76d, 6672, "chara (fx #0)",
     5, {SAMP("TexSample_Empty"), FLT("fTexelX", 2), FLT("fTexelN", 2), FLT("fEdgeColor", 4), FLT("fRollTexel", 4)},
     3, {{"TecCharaDraw", 1, {{"P0", ps_chara_smooth_edge, 1, 1, {0}}}},
         {"TecCharaDrawEx", 1, {{"P0", ps_chara_smooth_edge_ex, 1, 1, {0}}}},
         {"TecCharaDraw_Edge", 1, {{"P0", ps_chara_edge, 1, 1, {0}}}}},
     CHARA_COMMON},
    {0xb6d8ac93, 1274, "magic circuit (fx #1)",
     5, {SAMP("TexSample_Empty"), FLT("fValue", 1), FLT("fSU", 1), FLT("fWidth", 1, 1), FLT("fColor", 1, 1)},
     1, {{"TecMagicCircuitDraw", 1, {{"P0", ps_magic_circuit, 1, 1, {0}}}}},
     MC_COMMON},
    {0x25dabb34, 5707, "bloom/mono (fx #2)",
     21, {SAMP("TexSample_Empty"), TEX("tex_r"), SAMPT("TexSample_Target", 1), TEX("diffuse_texture"),
          SAMPT("DiffuseTextureSampler", 3, POINT_MINMAG), TEX("temp_textureA"), SAMPT("Tex_TempA", 5, LINEAR_MINMAG),
          TEX("temp_textureB"), SAMPT("Tex_TempB", 7, LINEAR_MINMAG), SAMPT("Tex_TempB_Point", 7, POINT_MINMAG),
          TEX("src_texture"), SAMPT("Tex_Src", 10, POINT_MINMAG), FLT("fValue", 1, 1), FLT("fShift", 1, 1),
          FLT("diff_uv", 2, 1 / 256.0f, 1 / 256.0f), FLT("diff_wh", 2, 1 / 256.0f, 1 / 256.0f), FLT("diff_texel", 2),
          FLT("src_uv", 2, 1 / 256.0f, 1 / 256.0f), FLT("src_wh", 2, 1 / 256.0f, 1 / 256.0f), FLT("src_texel", 2),
          FLT("fPower", 4, 0, 0, 0, 1)},
     5, {{"TecBloom_Blt", 1, {{"P0", ps_bloom_2, 3, 2, {8, 11}}}},
         {"TecBloom_Fill", 1, {{"P0", ps_bloom_2_fill, 3, 1, {9}}}},
         {"TecBloom_Make", 2, {{"P0", ps_bloom_0, 3, 1, {4}}, {"P1", ps_bloom_1, 3, 1, {6}}}},
         {"TecMono", 1, {{"P0", ps_mono, 1, 1, {0}}}},
         {"TecMonoFill", 1, {{"P0", ps_mono_fill, 1, 1, {2}}}}},
     BLOOM_COMMON},
    {0xde740116, 3446, "sakura bloom (fx #3)",
     7, {SAMP("TexSample_Empty"), TEX("targetTex0"), SAMPT("Tex_Target0", 1, LINEAR_MINMAG), TEX("targetTex1"),
         SAMPT("Tex_Target1", 3, LINEAR_MINMAG), FLT("bloom_texelA", 2), FLT("bloom_texelB", 2)},
     3, {{"TecSakuraBloom", 1, {{"P0", ps_sakura_bloom, 2, 1, {0}}}},
         {"TecSakuraBloom_Ready", 1, {{"P0", ps_sakura_ready, 3, 0}}},
         {"TecSakuraBloom_Update", 2, {{"P0", ps_sakura_update0, 3, 1, {2}}, {"P1", ps_sakura_update1, 2, 1, {4}}}}},
     SAKURA_COMMON},
    {0x3b14bb0a, 1983, "pattern fade (fx #4)",
     4, {SAMP("TexSample_Empty"), TEX("tex_Fade"), SAMPT("TexSample_Fade", 1), FLT("fPower", 1)},
     2, {{"TecFade_ExFade0", 1, {{"P0", ps_exfade, 1, 2, {0, 2}}}},
         {"TecFade_ExFade1", 1, {{"P0", ps_exfade, 1, 2, {0, 2}}}}},
     FADE_COMMON},
    {0x95f2ebb1, 3641, "2D normal map (fx #5)",
     13, {TEX("temp_texture"), SAMPT("Tex_Temp", 0), TEX("normal_texture"), SAMPT("TexSample_Normal", 2, LINEAR_MINMAG),
          FLT("normal_texel", 2), TEX("diffuse_texture"), SAMPT("TexSample_Diffuse", 5, LINEAR_MINMAG), FLT("diff_texel", 2),
          FLT("diff_uv", 2), FLT("diff_wh", 2), FLT("diff_size", 2), FLT("fPower", 1), {"diff_texel_matrix", P_MAT2, 4, {0}, -1}},
     2, {{"TecNormal", 2, {{"p0", ps_normal_p0, 2, 2, {3, 6}}, {"p1", ps_normal_p1, 1, 2, {1, 3}}}},
         {"TecNormalAngle", 2, {{"p0", ps_normal_ang_p0, 2, 2, {3, 6}}, {"p1", ps_normal_ang_p1, 1, 2, {1, 3}}}}},
     NORMAL_COMMON},
    {0xdb72a621, 2155, "noise distortion (fx #6)",
     13, {TEX("diffuse_texture"),
          SAMPT("DiffuseTextureSampler", 0, {D3DSAMP_MIPFILTER, D3DTEXF_NONE}, {D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP}, {D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP}),
          TEX("temp_texture"), SAMPT("Tex_Temp", 2), TEX("tex_Noise"), SAMPT("Tex_Noise", 4), FLT("texel_size", 4),
          FLT("fPower", 1, 1), FLT("fValue", 1, 1), FLT("diff_centeruv", 2, 320 / 1024.0f, 240 / 512.0f),
          FLT("diff_uv", 2, 320 / 1024.0f, 240 / 512.0f), FLT("diff_wh", 2, 320 / 1024.0f, 240 / 512.0f), FLT("diff_texel", 2)},
     1, {{"TecNoise", 2, {{"P0", ps_noise_0, 2, 2, {1, 5}, RS_2D_PASS}, {"P1", ps_noise_1, 1, 1, {3}, RS_2D_PASS}}}},
     NOISE_COMMON},
    {0x504583bd, 6864, "background radial blur (fx #7)",
     16, {TEX("diffuse_texture"),
          SAMPT("DiffuseTextureSampler", 0, {D3DSAMP_MIPFILTER, D3DTEXF_NONE}, LINEAR_MINMAG, {D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP}, {D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP}),
          TEX("temp_texture0"), SAMPT("Tex_Temp0", 2, LINEAR_MINMAG), TEX("temp_texture1"), SAMPT("Tex_Temp1", 4, LINEAR_MINMAG),
          TEX("normal_texture"), SAMPT("Tex_Normal", 6, LINEAR_MINMAG), FLT("texel_size", 4), FLT("fColorHosei", 1),
          FLT("fPower", 1, 1), FLT("fValue", 1, 1), FLT("diff_centeruv", 2, 320 / 1024.0f, 240 / 512.0f),
          FLT("diff_uv", 2, 320 / 1024.0f, 240 / 512.0f), FLT("diff_wh", 2, 320 / 1024.0f, 240 / 512.0f), FLT("diff_texel", 2)},
     1, {{"BgPointBlur", 2, {{"P0", ps_bgblur_0, 3, 2, {1, 7}, RS_2D_PASS}, {"P1", ps_bgblur_1, 1, 3, {3, 5, 7}, RS_2D_PASS}}}},
     BGBLUR_COMMON},
};
static const fx_def fx_unknown = {0, 0, "unknown (MBAA_FX_COLLECT)", 0, {{0}}, 0, {{0}}, ""};

// ---- effect objects ----------------------------------------------------------------------------------
#define FX_MAX 256
typedef struct fx_obj {
    int used;
    const fx_def *def;
    float val[FX_PARAMS][16];
    u32 texv[FX_PARAMS];       // P_TEXTURE values (guest texture objects, referenced)
    int tech;                  // current technique
    int in_begin, pass;        // pass = active pass or -1
    u32 begin_flags;
    // state saved by Begin (restored by End)
    gfx_ps *saved_ps;
    u32 saved_stage_tex[4];
    u32 saved_samp[4][D3D_MAX_SAMP];
    u32 saved_rs[8][2];
    int n_saved_rs, n_saved_samp, saved;
    gfx_ps ps[FX_TECHS][2];
} fx_obj;
static fx_obj fxs[FX_MAX];
extern const hle_entry d3dx_effect_vt[];
extern const int d3dx_effect_vt_n;

static fx_obj *FX(u32 *a) {
    gobj *o = G(a[0]);
    if (o->id >= FX_MAX || !fxs[o->id].used) DIE("d3dx: bad effect object %08x", a[0]);
    return &fxs[o->id];
}

static void fx_upload(gfx_linked *l, void *ctx) {
    fx_obj *e = ctx;
    const fx_def *d = e->def;
    if (e->pass < 0) DIE("d3dx: draw with an effect pixel shader outside BeginPass/EndPass");
    const fx_pass_def *pd = &d->tech[e->tech].pass[e->pass];
    for (int i = 0; i < d->nparams && i < 32; i++) {
        const fx_param_def *p = &d->param[i];
        if (p->type == P_TEXTURE) continue;
        if (l->loc[i] == -2) {
            l->loc[i] = glGetUniformLocation(l->prog, p->name);
            if (p->type == P_SAMPLER && l->loc[i] >= 0) {   // unit = the sampler's register in this pass
                int reg = -1;
                for (int r = 0; r < pd->nsamp; r++) if (pd->samp[r] == i) reg = r;
                if (reg < 0) DIE("d3dx: %s: sampler %s used by the GLSL but not listed for the pass", pd->name, p->name);
                glUniform1i(l->loc[i], reg);
            }
        }
        if (l->loc[i] < 0 || p->type == P_SAMPLER) continue;
        const float *v = e->val[i];
        switch (p->nfloats) {
        case 1: glUniform1fv(l->loc[i], 1, v); break;
        case 2: glUniform2fv(l->loc[i], 1, v); break;
        case 3: glUniform3fv(l->loc[i], 1, v); break;
        case 4: glUniform4fv(l->loc[i], 1, v); break;
        default: DIE("d3dx: uniform size %d", p->nfloats);
        }
    }
}

static u32 fx_hash(const u8 *p, u32 n) { u32 h = 2166136261u; while (n--) h = (h ^ *p++) * 16777619u; return h; }

HLE(d3dx9_36, D3DXCreateEffect, 9) {   // (dev, srcdata, srclen, defines, include, flags, pool, ppEffect, ppErrors)
    GFX_ENTER("D3DXCreateEffect");
    u32 h = a[1] ? fx_hash(G(a[1]), a[2]) : 0;
    if (a[8]) GU32(a[8]) = 0;
    const fx_def *d = NULL;
    for (unsigned i = 0; i < sizeof fx_defs / sizeof fx_defs[0]; i++) if (fx_defs[i].hash == h && fx_defs[i].len == a[2]) d = &fx_defs[i];
    if (!d) {
        static int n;
        char path[512];
        snprintf(path, sizeof path, "%s/fx_unknown_%08x_%d.txt", gfx_dump_dir(), h, n++);
        FILE *f = fopen(path, "wb");
        if (f) { if (a[1]) fwrite(G(a[1]), 1, a[2], f); fclose(f); }
        if (!getenv("MBAA_FX_COLLECT"))
            DIE("d3dx: unknown effect source (FNV-1a %08x, %u bytes, from %08x) dumped to %s: translate it in hle_d3dx9_fx.c", h, a[2], a[-1], path);
        LOG("d3dx: unknown effect source (FNV-1a %08x, %u bytes) dumped to %s; continuing without it (MBAA_FX_COLLECT)", h, a[2], path);
        d = &fx_unknown;
    }
    if (a[3] || a[4] || a[5]) DIE("d3dx: D3DXCreateEffect with defines/include/flags (%x %x %x) not implemented", a[3], a[4], a[5]);
    int id = -1;
    for (int i = 0; i < FX_MAX; i++) if (!fxs[i].used) { id = i; break; }
    if (id < 0) DIE("d3dx: too many effects");
    fx_obj *e = &fxs[id];
    memset(e, 0, sizeof *e);
    e->used = 1; e->def = d; e->pass = -1;
    for (int i = 0; i < d->nparams; i++) memcpy(e->val[i], d->param[i].def, sizeof d->param[i].def);
    for (int t = 0; t < d->ntech; t++)
        for (int p = 0; p < d->tech[t].npasses; p++) {
            static char *src[sizeof fx_defs / sizeof fx_defs[0]][FX_TECHS][2];   // per definition, built once
            char **sp = &src[d - fx_defs][t][p];
            if (!*sp) { *sp = malloc(strlen(d->ps_common) + strlen(d->tech[t].pass[p].ps) + 1); strcpy(*sp, d->ps_common); strcat(*sp, d->tech[t].pass[p].ps); }
            e->ps[t][p] = (gfx_ps){d->tech[t].name, *sp, fx_upload, e, d->tech[t].pass[p].nout};
            gfx_program_warm(&e->ps[t][p]);
        }
    gobj *o = (gobj *)com_new_(d3dx_effect_vt, d3dx_effect_vt_n, sizeof(gobj));
    o->id = id;
    GU32(a[7]) = GA(o);
    LOG("D3DXCreateEffect: %s (hash %08x) -> %08x", d->label, h, GA(o));
    return D3D_OK;
}

// ---- pass state ---------------------------------------------------------------------------------------
static void stage_tex(int stage, u32 tex) {   // IDirect3DDevice9::SetTexture semantics
    if (gfx_stage_tex[stage] == tex) return;
    if (tex) gfx_obj_addref(tex);
    if (gfx_stage_tex[stage]) gfx_obj_release(gfx_stage_tex[stage]);
    gfx_stage_tex[stage] = tex;
}
// textures + sampler states of the pass's samplers (BeginPass, and CommitChanges for changed textures)
static void apply_pass_samplers(fx_obj *e, const fx_pass_def *pd) {
    for (int r = 0; r < pd->nsamp; r++) {
        const fx_param_def *s = &e->def->param[pd->samp[r]];
        if (s->tex >= 0) stage_tex(r, e->texv[s->tex]);
        for (int k = 0; k < 6 && s->st[k][0]; k++) d3d_state.samp[r][s->st[k][0]] = s->st[k][1];
    }
}
static void save_state(fx_obj *e) {
    const fx_tech_def *td = &e->def->tech[e->tech];
    e->saved_ps = gfx_cur_ps;
    e->n_saved_samp = 0; e->n_saved_rs = 0;
    for (int p = 0; p < td->npasses; p++) {
        const fx_pass_def *pd = &td->pass[p];
        if (pd->nsamp > e->n_saved_samp) e->n_saved_samp = pd->nsamp;
        for (int k = 0; k < 5 && pd->rs[k][0]; k++) {
            int dup = 0;
            for (int j = 0; j < e->n_saved_rs; j++) if (e->saved_rs[j][0] == pd->rs[k][0]) dup = 1;
            if (!dup) { e->saved_rs[e->n_saved_rs][0] = pd->rs[k][0]; e->saved_rs[e->n_saved_rs][1] = d3d_state.rs[pd->rs[k][0]]; e->n_saved_rs++; }
        }
    }
    for (int r = 0; r < e->n_saved_samp; r++) {
        e->saved_stage_tex[r] = gfx_stage_tex[r];
        if (gfx_stage_tex[r]) gfx_obj_addref(gfx_stage_tex[r]);
        memcpy(e->saved_samp[r], d3d_state.samp[r], sizeof e->saved_samp[r]);
    }
    e->saved = 1;
}
static void restore_state(fx_obj *e) {
    if (!e->saved) return;
    gfx_cur_ps = e->saved_ps;
    for (int r = 0; r < e->n_saved_samp; r++) {
        stage_tex(r, e->saved_stage_tex[r]);
        if (e->saved_stage_tex[r]) gfx_obj_release(e->saved_stage_tex[r]);
        memcpy(d3d_state.samp[r], e->saved_samp[r], sizeof e->saved_samp[r]);
    }
    for (int j = 0; j < e->n_saved_rs; j++) d3d_state.rs[e->saved_rs[j][0]] = e->saved_rs[j][1];
    e->saved = 0;
}

// ---- handles -----------------------------------------------------------------------------------------
static int param_of(fx_obj *e, u32 h) {
    if (h >= 0x100 && h < 0x100 + (u32)e->def->nparams) return (int)(h - 0x100);
    if (h >= 0x10000) for (int i = 0; i < e->def->nparams; i++) if (!strcmp(GS(h), e->def->param[i].name)) return i;
    return -1;
}
static int tech_of(fx_obj *e, u32 h) {
    if (h >= 0x200 && h < 0x200 + (u32)e->def->ntech) return (int)(h - 0x200);
    if (h >= 0x10000) for (int i = 0; i < e->def->ntech; i++) if (!strcmp(GS(h), e->def->tech[i].name)) return i;
    return -1;
}

static u32 ID3DXEffect_QueryInterface(u32 *a) { GFX_ENTER("ID3DXEffect_QueryInterface"); GU32(a[2]) = 0; return E_NOINTERFACE_; }
#define ID3DXEffect_AddRef com_AddRef
static u32 ID3DXEffect_Release(u32 *a) { GFX_ENTER("ID3DXEffect_Release");
    gobj *o = G(a[0]);
    if (--o->refs) return o->refs;
    fx_obj *e = &fxs[o->id];
    for (int t = 0; t < FX_TECHS; t++) for (int p = 0; p < 2; p++) if (gfx_cur_ps == &e->ps[t][p]) gfx_cur_ps = NULL;
    for (int i = 0; i < FX_PARAMS; i++) if (e->texv[i]) gfx_obj_release(e->texv[i]);
    if (e->saved) for (int r = 0; r < e->n_saved_samp; r++) if (e->saved_stage_tex[r]) gfx_obj_release(e->saved_stage_tex[r]);
    e->used = 0;
    o->vtbl = 0;
    gfree(o);
    return 0;
}
static u32 ID3DXEffect_GetParameterByName(u32 *a) { GFX_ENTER("ID3DXEffect_GetParameterByName");   // (hParent, pName)
    fx_obj *e = FX(a);
    if (a[1]) DIE("d3dx: GetParameterByName with a parent handle not implemented");
    int i = a[2] ? param_of(e, a[2]) : -1;
    if (i < 0) { LOG("d3dx: GetParameterByName(\"%s\") -> NULL", a[2] ? GS(a[2]) : ""); return 0; }
    return 0x100 + i;
}
static u32 ID3DXEffect_GetParameter(u32 *a) { GFX_ENTER("ID3DXEffect_GetParameter");   // (hParent, Index)
    fx_obj *e = FX(a);
    if (a[1]) DIE("d3dx: GetParameter with a parent handle not implemented");
    return a[2] < (u32)e->def->nparams ? 0x100 + a[2] : 0;
}
static u32 ID3DXEffect_GetTechniqueByName(u32 *a) { GFX_ENTER("ID3DXEffect_GetTechniqueByName");
    fx_obj *e = FX(a);
    int i = a[1] ? tech_of(e, a[1]) : -1;
    if (i < 0) { LOG("d3dx: GetTechniqueByName(\"%s\") -> NULL", a[1] ? GS(a[1]) : ""); return 0; }
    return 0x200 + i;
}
static u32 ID3DXEffect_GetTechnique(u32 *a) { GFX_ENTER("ID3DXEffect_GetTechnique"); fx_obj *e = FX(a); return a[1] < (u32)e->def->ntech ? 0x200 + a[1] : 0; }
static u32 ID3DXEffect_GetPass(u32 *a) { GFX_ENTER("ID3DXEffect_GetPass");   // (hTechnique, Index)
    fx_obj *e = FX(a); int t = tech_of(e, a[1]);
    return t >= 0 && a[2] < (u32)e->def->tech[t].npasses ? 0x300 + t * 16 + a[2] : 0;
}
static u32 set_floats(fx_obj *e, u32 h, const float *v, u32 n, const char *what) {
    int i = param_of(e, h);
    if (i < 0) { LOG("d3dx: %s on unknown parameter %08x", what, h); return D3DERR_INVALIDCALL; }
    if (e->def->param[i].type != P_FLOAT && e->def->param[i].type != P_MAT2) DIE("d3dx: %s on non-float parameter %s", what, e->def->param[i].name);
    if (e->def->param[i].type == P_MAT2) {
        static int once;
        if (!once++) LOG("d3dx: %s on float2x2 %s: data taken as row-major _11 _12 _21 _22 (unverified)", what, e->def->param[i].name);
    }
    if (n > 16) n = 16;
    memcpy(e->val[i], v, n * 4);
    return D3D_OK;
}
static u32 ID3DXEffect_SetValue(u32 *a) { GFX_ENTER("ID3DXEffect_SetValue");   // (h, pData, Bytes)
    fx_obj *e = FX(a); int i = param_of(e, a[1]);
    if (i >= 0 && e->def->param[i].type == P_TEXTURE) {   // SetValue on a texture: the data is the pointer
        if (a[3] != 4) return D3DERR_INVALIDCALL;
        u32 t = GU32(a[2]);
        if (t) gfx_obj_addref(t);
        if (e->texv[i]) gfx_obj_release(e->texv[i]);
        e->texv[i] = t;
        return D3D_OK;
    }
    return set_floats(e, a[1], G(a[2]), a[3] / 4, "SetValue");
}
static u32 ID3DXEffect_GetValue(u32 *a) { GFX_ENTER("ID3DXEffect_GetValue");
    fx_obj *e = FX(a); int i = param_of(e, a[1]);
    if (i < 0) return D3DERR_INVALIDCALL;
    memcpy(G(a[2]), e->val[i], a[3] > 64 ? 64 : a[3]);
    return D3D_OK;
}
static u32 ID3DXEffect_SetFloat(u32 *a) { GFX_ENTER("ID3DXEffect_SetFloat"); float f = u2f(a[2]); return set_floats(FX(a), a[1], &f, 1, "SetFloat"); }
static u32 ID3DXEffect_SetFloatArray(u32 *a) { GFX_ENTER("ID3DXEffect_SetFloatArray"); return set_floats(FX(a), a[1], G(a[2]), a[3], "SetFloatArray"); }
static u32 ID3DXEffect_SetVector(u32 *a) { GFX_ENTER("ID3DXEffect_SetVector");   // (h, const D3DXVECTOR4 *)
    fx_obj *e = FX(a); int i = param_of(e, a[1]);
    if (i < 0) return D3DERR_INVALIDCALL;
    return set_floats(e, a[1], G(a[2]), e->def->param[i].nfloats < 4 ? (u32)e->def->param[i].nfloats : 4, "SetVector");
}
static u32 ID3DXEffect_SetMatrix(u32 *a) { GFX_ENTER("ID3DXEffect_SetMatrix");   // (h, const D3DXMATRIX *)
    fx_obj *e = FX(a); int i = param_of(e, a[1]);
    if (i < 0) return D3DERR_INVALIDCALL;
    if (e->def->param[i].type != P_MAT2) DIE("d3dx: SetMatrix on %s (only float2x2 parameters are implemented)", e->def->param[i].name);
    const float *m = G(a[2]);
    float v[4] = {m[0], m[1], m[4], m[5]};   // _11 _12 _21 _22
    memcpy(e->val[i], v, sizeof v);
    return D3D_OK;
}
static u32 ID3DXEffect_SetTexture(u32 *a) { GFX_ENTER("ID3DXEffect_SetTexture");   // (h, pTexture)
    fx_obj *e = FX(a); int i = param_of(e, a[1]);
    if (i < 0) { LOG("d3dx: SetTexture on unknown parameter %08x", a[1]); return D3DERR_INVALIDCALL; }
    if (e->def->param[i].type != P_TEXTURE) DIE("d3dx: SetTexture on non-texture parameter %s", e->def->param[i].name);
    if (a[2]) { gfx_tex_id(a[2]); gfx_obj_addref(a[2]); }
    if (e->texv[i]) gfx_obj_release(e->texv[i]);
    e->texv[i] = a[2];
    return D3D_OK;
}
static u32 ID3DXEffect_GetTexture(u32 *a) { GFX_ENTER("ID3DXEffect_GetTexture");   // (h, ppTexture)
    fx_obj *e = FX(a); int i = param_of(e, a[1]);
    if (i < 0 || e->def->param[i].type != P_TEXTURE || !a[2]) return D3DERR_INVALIDCALL;
    if (e->texv[i]) gfx_obj_addref(e->texv[i]);
    GU32(a[2]) = e->texv[i];
    return D3D_OK;
}
static u32 ID3DXEffect_SetTechnique(u32 *a) { GFX_ENTER("ID3DXEffect_SetTechnique");
    fx_obj *e = FX(a); int t = tech_of(e, a[1]);
    if (t < 0) { LOG("d3dx: SetTechnique(%08x) unknown", a[1]); return D3DERR_INVALIDCALL; }
    if (e->in_begin) DIE("d3dx: SetTechnique between Begin and End");
    e->tech = t;
    return D3D_OK;
}
static u32 ID3DXEffect_GetCurrentTechnique(u32 *a) { GFX_ENTER("ID3DXEffect_GetCurrentTechnique"); return 0x200 + FX(a)->tech; }
static u32 ID3DXEffect_ValidateTechnique(u32 *a) { GFX_ENTER("ID3DXEffect_ValidateTechnique"); return tech_of(FX(a), a[1]) >= 0 ? D3D_OK : D3DERR_INVALIDCALL; }
static u32 ID3DXEffect_FindNextValidTechnique(u32 *a) { GFX_ENTER("ID3DXEffect_FindNextValidTechnique");   // (hTechnique, pNext)
    fx_obj *e = FX(a); int t = a[1] ? tech_of(e, a[1]) + 1 : 0;
    if (!a[2]) return D3DERR_INVALIDCALL;
    GU32(a[2]) = t < e->def->ntech ? 0x200 + t : 0;
    return D3D_OK;
}
static u32 ID3DXEffect_IsParameterUsed(u32 *a) { GFX_ENTER("ID3DXEffect_IsParameterUsed"); return param_of(FX(a), a[1]) >= 0; }
#define D3DXFX_DONOTSAVESTATE 1u
#define D3DXFX_DONOTSAVESHADERSTATE 2u
#define D3DXFX_DONOTSAVESAMPLERSTATE 4u
static u32 ID3DXEffect_Begin(u32 *a) { GFX_ENTER("ID3DXEffect_Begin");   // (pPasses, Flags)
    fx_obj *e = FX(a);
    if (e->in_begin) return D3DERR_INVALIDCALL;
    if (e->def->ntech == 0) DIE("d3dx: Begin on an effect without techniques (%s)", e->def->label);
    if (a[2]) DIE("d3dx: ID3DXEffect::Begin flags %x not implemented (only 0, save + restore all state)", a[2]);
    e->in_begin = 1; e->begin_flags = a[2];
    save_state(e);
    if (a[1]) GU32(a[1]) = e->def->tech[e->tech].npasses;
    gfx_stats.fx_begin++;
    gfx_stats_fx(e->def->tech[e->tech].name);
    return D3D_OK;
}
static u32 ID3DXEffect_BeginPass(u32 *a) { GFX_ENTER("ID3DXEffect_BeginPass");
    fx_obj *e = FX(a);
    if (!e->in_begin || e->pass >= 0 || a[1] >= (u32)e->def->tech[e->tech].npasses) return D3DERR_INVALIDCALL;
    e->pass = (int)a[1];
    const fx_pass_def *pd = &e->def->tech[e->tech].pass[e->pass];
    gfx_cur_ps = &e->ps[e->tech][e->pass];
    apply_pass_samplers(e, pd);
    for (int k = 0; k < 5 && pd->rs[k][0]; k++) d3d_state.rs[pd->rs[k][0]] = pd->rs[k][1];
    return D3D_OK;
}
static u32 ID3DXEffect_CommitChanges(u32 *a) { GFX_ENTER("ID3DXEffect_CommitChanges");   // floats are read at draw time
    fx_obj *e = FX(a);
    if (e->pass >= 0) apply_pass_samplers(e, &e->def->tech[e->tech].pass[e->pass]);
    return D3D_OK;
}
static u32 ID3DXEffect_EndPass(u32 *a) { GFX_ENTER("ID3DXEffect_EndPass"); fx_obj *e = FX(a); if (e->pass < 0) return D3DERR_INVALIDCALL; e->pass = -1; return D3D_OK; }
static u32 ID3DXEffect_End(u32 *a) { GFX_ENTER("ID3DXEffect_End");
    fx_obj *e = FX(a);
    if (!e->in_begin) return D3DERR_INVALIDCALL;
    e->in_begin = 0; e->pass = -1;
    restore_state(e);   // (flags 0: D3DX's state block restore)
    return D3D_OK;
}
static u32 ID3DXEffect_GetDevice(u32 *a) { GFX_ENTER("ID3DXEffect_GetDevice"); com_AddRef(&d3d9_device); GU32(a[1]) = d3d9_device; return D3D_OK; }
static u32 ID3DXEffect_OnLostDevice(u32 *a) { GFX_ENTER("ID3DXEffect_OnLostDevice"); return D3D_OK; }
static u32 ID3DXEffect_OnResetDevice(u32 *a) { GFX_ENTER("ID3DXEffect_OnResetDevice"); return D3D_OK; }

const hle_entry d3dx_effect_vt[] = {   // vtable: ID3DXEffect
    IMPL(ID3DXEffect, QueryInterface, 3), IMPL(ID3DXEffect, AddRef, 1),
    IMPL(ID3DXEffect, Release, 1), METHOD_TODO(ID3DXEffect, GetDesc, 2),
    METHOD_TODO(ID3DXEffect, GetParameterDesc, 3), METHOD_TODO(ID3DXEffect, GetTechniqueDesc, 3),
    METHOD_TODO(ID3DXEffect, GetPassDesc, 3), METHOD_TODO(ID3DXEffect, GetFunctionDesc, 3),
    IMPL(ID3DXEffect, GetParameter, 3), IMPL(ID3DXEffect, GetParameterByName, 3),
    METHOD_TODO(ID3DXEffect, GetParameterBySemantic, 3), METHOD_TODO(ID3DXEffect, GetParameterElement, 3),
    IMPL(ID3DXEffect, GetTechnique, 2), IMPL(ID3DXEffect, GetTechniqueByName, 2),
    IMPL(ID3DXEffect, GetPass, 3), METHOD_TODO(ID3DXEffect, GetPassByName, 3),
    METHOD_TODO(ID3DXEffect, GetFunction, 2), METHOD_TODO(ID3DXEffect, GetFunctionByName, 2),
    METHOD_TODO(ID3DXEffect, GetAnnotation, 3), METHOD_TODO(ID3DXEffect, GetAnnotationByName, 3),
    IMPL(ID3DXEffect, SetValue, 4), IMPL(ID3DXEffect, GetValue, 4),
    METHOD_TODO(ID3DXEffect, SetBool, 3), METHOD_TODO(ID3DXEffect, GetBool, 3),
    METHOD_TODO(ID3DXEffect, SetBoolArray, 4), METHOD_TODO(ID3DXEffect, GetBoolArray, 4),
    METHOD_TODO(ID3DXEffect, SetInt, 3), METHOD_TODO(ID3DXEffect, GetInt, 3),
    METHOD_TODO(ID3DXEffect, SetIntArray, 4), METHOD_TODO(ID3DXEffect, GetIntArray, 4),
    IMPL(ID3DXEffect, SetFloat, 3), METHOD_TODO(ID3DXEffect, GetFloat, 3),
    IMPL(ID3DXEffect, SetFloatArray, 4), METHOD_TODO(ID3DXEffect, GetFloatArray, 4),
    IMPL(ID3DXEffect, SetVector, 3), METHOD_TODO(ID3DXEffect, GetVector, 3),
    METHOD_TODO(ID3DXEffect, SetVectorArray, 4), METHOD_TODO(ID3DXEffect, GetVectorArray, 4),
    IMPL(ID3DXEffect, SetMatrix, 3), METHOD_TODO(ID3DXEffect, GetMatrix, 3),
    METHOD_TODO(ID3DXEffect, SetMatrixArray, 4), METHOD_TODO(ID3DXEffect, GetMatrixArray, 4),
    METHOD_TODO(ID3DXEffect, SetMatrixPointerArray, 4), METHOD_TODO(ID3DXEffect, GetMatrixPointerArray, 4),
    METHOD_TODO(ID3DXEffect, SetMatrixTranspose, 3), METHOD_TODO(ID3DXEffect, GetMatrixTranspose, 3),
    METHOD_TODO(ID3DXEffect, SetMatrixTransposeArray, 4), METHOD_TODO(ID3DXEffect, GetMatrixTransposeArray, 4),
    METHOD_TODO(ID3DXEffect, SetMatrixTransposePointerArray, 4),
    METHOD_TODO(ID3DXEffect, GetMatrixTransposePointerArray, 4), METHOD_TODO(ID3DXEffect, SetString, 3),
    METHOD_TODO(ID3DXEffect, GetString, 3), IMPL(ID3DXEffect, SetTexture, 3),
    IMPL(ID3DXEffect, GetTexture, 3), METHOD_TODO(ID3DXEffect, GetPixelShader, 3),
    METHOD_TODO(ID3DXEffect, GetVertexShader, 3), METHOD_TODO(ID3DXEffect, SetArrayRange, 4),
    METHOD_TODO(ID3DXEffect, GetPool, 2), IMPL(ID3DXEffect, SetTechnique, 2),
    IMPL(ID3DXEffect, GetCurrentTechnique, 1), IMPL(ID3DXEffect, ValidateTechnique, 2),
    IMPL(ID3DXEffect, FindNextValidTechnique, 3), IMPL(ID3DXEffect, IsParameterUsed, 3),
    IMPL(ID3DXEffect, Begin, 3), IMPL(ID3DXEffect, BeginPass, 2),
    IMPL(ID3DXEffect, CommitChanges, 1), IMPL(ID3DXEffect, EndPass, 1),
    IMPL(ID3DXEffect, End, 1), IMPL(ID3DXEffect, GetDevice, 2),
    IMPL(ID3DXEffect, OnLostDevice, 1), IMPL(ID3DXEffect, OnResetDevice, 1),
    METHOD_TODO(ID3DXEffect, SetStateManager, 2), METHOD_TODO(ID3DXEffect, GetStateManager, 2),
    METHOD_TODO(ID3DXEffect, BeginParameterBlock, 1), METHOD_TODO(ID3DXEffect, EndParameterBlock, 1),
    METHOD_TODO(ID3DXEffect, ApplyParameterBlock, 2), METHOD_TODO(ID3DXEffect, DeleteParameterBlock, 2),
    METHOD_TODO(ID3DXEffect, CloneEffect, 3), METHOD_TODO(ID3DXEffect, SetRawValue, 5),
};
const int d3dx_effect_vt_n = sizeof(d3dx_effect_vt) / sizeof(d3dx_effect_vt[0]);
