// Direct3D 9 types and constants with fixed-width fields so the layouts match 32-bit Win32 exactly.
// Struct definitions follow tools/mingw/.../d3d9types.h, d3d9caps.h, d3d9.h; the constant block at the
// end is generated from those headers (enum values + #defines), do not hand-edit values there.
#pragma once
#include "com_util.h"

typedef WGUID GUID9;
typedef struct { i32 left, top, right, bottom; } RECT9;   // Win32 RECT

typedef struct {
    u32 BackBufferWidth, BackBufferHeight, BackBufferFormat, BackBufferCount;
    u32 MultiSampleType, MultiSampleQuality, SwapEffect;
    u32 hDeviceWindow, Windowed, EnableAutoDepthStencil, AutoDepthStencilFormat, Flags;
    u32 FullScreen_RefreshRateInHz, PresentationInterval;
} D3DPRESENT_PARAMETERS;

typedef struct { u32 Width, Height, RefreshRate, Format; } D3DDISPLAYMODE;

typedef struct {
    char Driver[512], Description[512], DeviceName[32];
    u32 DriverVersionLowPart, DriverVersionHighPart;      // LARGE_INTEGER (8-aligned at 1056)
    u32 VendorId, DeviceId, SubSysId, Revision;
    GUID9 DeviceIdentifier;
    u32 WHQLLevel;
} D3DADAPTER_IDENTIFIER9;

typedef struct { u32 Caps; i32 DynamicFlowControlDepth, NumTemps, StaticFlowControlDepth; } D3DVSHADERCAPS2_0;
typedef struct { u32 Caps; i32 DynamicFlowControlDepth, NumTemps, StaticFlowControlDepth, NumInstructionSlots; } D3DPSHADERCAPS2_0;

typedef struct {
    u32 DeviceType, AdapterOrdinal, Caps, Caps2, Caps3, PresentationIntervals, CursorCaps, DevCaps;
    u32 PrimitiveMiscCaps, RasterCaps, ZCmpCaps, SrcBlendCaps, DestBlendCaps, AlphaCmpCaps, ShadeCaps;
    u32 TextureCaps, TextureFilterCaps, CubeTextureFilterCaps, VolumeTextureFilterCaps;
    u32 TextureAddressCaps, VolumeTextureAddressCaps, LineCaps;
    u32 MaxTextureWidth, MaxTextureHeight, MaxVolumeExtent, MaxTextureRepeat, MaxTextureAspectRatio, MaxAnisotropy;
    float MaxVertexW, GuardBandLeft, GuardBandTop, GuardBandRight, GuardBandBottom, ExtentsAdjust;
    u32 StencilCaps, FVFCaps, TextureOpCaps, MaxTextureBlendStages, MaxSimultaneousTextures;
    u32 VertexProcessingCaps, MaxActiveLights, MaxUserClipPlanes, MaxVertexBlendMatrices, MaxVertexBlendMatrixIndex;
    float MaxPointSize;
    u32 MaxPrimitiveCount, MaxVertexIndex, MaxStreams, MaxStreamStride;
    u32 VertexShaderVersion, MaxVertexShaderConst, PixelShaderVersion;
    float PixelShader1xMaxValue;
    u32 DevCaps2;
    float MaxNpatchTessellationLevel;
    u32 Reserved5, MasterAdapterOrdinal, AdapterOrdinalInGroup, NumberOfAdaptersInGroup;
    u32 DeclTypes, NumSimultaneousRTs, StretchRectFilterCaps;
    D3DVSHADERCAPS2_0 VS20Caps;
    D3DPSHADERCAPS2_0 PS20Caps;
    u32 VertexTextureFilterCaps, MaxVShaderInstructionsExecuted, MaxPShaderInstructionsExecuted;
    u32 MaxVertexShader30InstructionSlots, MaxPixelShader30InstructionSlots;
} D3DCAPS9;

typedef struct { u32 Format, Type, Usage, Pool, MultiSampleType, MultiSampleQuality, Width, Height; } D3DSURFACE_DESC;
typedef struct { u32 Format, Type, Usage, Pool, Size, FVF; } D3DVERTEXBUFFER_DESC;
typedef struct { u32 Format, Type, Usage, Pool, Size; } D3DINDEXBUFFER_DESC;
typedef struct { i32 Pitch; u32 pBits; } D3DLOCKED_RECT;
typedef struct { u32 X, Y, Width, Height; float MinZ, MaxZ; } D3DVIEWPORT9;
typedef struct { float m[4][4]; } D3DMATRIX;
typedef struct { u16 Stream, Offset; u8 Type, Method, Usage, UsageIndex; } D3DVERTEXELEMENT9;
typedef struct { float r, g, b, a; } D3DCOLORVALUE;
typedef struct { float x, y, z; } D3DVECTOR;
typedef struct { D3DCOLORVALUE Diffuse, Ambient, Specular, Emissive; float Power; } D3DMATERIAL9;
typedef struct {
    u32 Type; D3DCOLORVALUE Diffuse, Specular, Ambient; D3DVECTOR Position, Direction;
    float Range, Falloff, Attenuation0, Attenuation1, Attenuation2, Theta, Phi;
} D3DLIGHT9;
typedef struct { u32 AdapterOrdinal, DeviceType, hFocusWindow, BehaviorFlags; } D3DDEVICE_CREATION_PARAMETERS;
typedef struct { i32 x1, y1, x2, y2; } D3DRECT;
typedef struct { u32 InVBlank, ScanLine; } D3DRASTER_STATUS;
typedef struct { u16 red[256], green[256], blue[256]; } D3DGAMMARAMP;
typedef struct { u32 ClipUnion, ClipIntersection; } D3DCLIPSTATUS9;

_Static_assert(sizeof(RECT9) == 16, "RECT");
_Static_assert(sizeof(D3DPRESENT_PARAMETERS) == 56, "D3DPRESENT_PARAMETERS");
_Static_assert(sizeof(D3DDISPLAYMODE) == 16, "D3DDISPLAYMODE");
_Static_assert(sizeof(D3DADAPTER_IDENTIFIER9) == 1100, "D3DADAPTER_IDENTIFIER9");
_Static_assert(offsetof(D3DADAPTER_IDENTIFIER9, VendorId) == 0x428, "VendorId (game reads +0x428)");
_Static_assert(sizeof(D3DCAPS9) == 304, "D3DCAPS9");
_Static_assert(offsetof(D3DCAPS9, VS20Caps) == 0xf8, "D3DCAPS9.VS20Caps");
_Static_assert(sizeof(D3DSURFACE_DESC) == 32, "D3DSURFACE_DESC");
_Static_assert(sizeof(D3DVERTEXBUFFER_DESC) == 24, "D3DVERTEXBUFFER_DESC");
_Static_assert(sizeof(D3DINDEXBUFFER_DESC) == 20, "D3DINDEXBUFFER_DESC");
_Static_assert(sizeof(D3DLOCKED_RECT) == 8, "D3DLOCKED_RECT");
_Static_assert(sizeof(D3DVIEWPORT9) == 24, "D3DVIEWPORT9");
_Static_assert(sizeof(D3DMATRIX) == 64, "D3DMATRIX");
_Static_assert(sizeof(D3DVERTEXELEMENT9) == 8, "D3DVERTEXELEMENT9");
_Static_assert(sizeof(D3DMATERIAL9) == 68, "D3DMATERIAL9");
_Static_assert(sizeof(D3DLIGHT9) == 104, "D3DLIGHT9");
_Static_assert(sizeof(D3DDEVICE_CREATION_PARAMETERS) == 16, "D3DDEVICE_CREATION_PARAMETERS");
_Static_assert(sizeof(D3DRECT) == 16, "D3DRECT");
_Static_assert(sizeof(D3DGAMMARAMP) == 1536, "D3DGAMMARAMP");

#define D3D_OK                 0u
#define D3D_SDK_VERSION        32u
#define S_OK_                  0u
#define S_FALSE_               1u
#define E_NOINTERFACE_         0x80004002u
#define E_NOTIMPL_             0x80004001u
#define E_INVALIDARG_          0x80070057u
#define E_OUTOFMEMORY_         0x8007000Eu
#define E_FAIL_                0x80004005u
#define D3DDECL_END_STREAM     0xFF
// d3d9caps.h
#define D3DPRESENT_INTERVAL_DEFAULT    0x00000000u
#define D3DPRESENT_INTERVAL_ONE        0x00000001u
#define D3DPRESENT_INTERVAL_TWO        0x00000002u
#define D3DPRESENT_INTERVAL_THREE      0x00000004u
#define D3DPRESENT_INTERVAL_FOUR       0x00000008u
#define D3DPRESENT_INTERVAL_IMMEDIATE  0x80000000u
#define D3DPS_VERSION(ma, mi)  (0xFFFF0000u | ((ma) << 8) | (mi))
#define D3DVS_VERSION(ma, mi)  (0xFFFE0000u | ((ma) << 8) | (mi))
#define D3DTS_WORLDMATRIX(i)   ((i) + 256u)
#define D3DTS_WORLD            256u

// ---- generated from d3d9types.h / d3d9.h ----------------------------------------------------------
// D3DBLEND
#define D3DBLEND_ZERO                        1
#define D3DBLEND_ONE                         2
#define D3DBLEND_SRCCOLOR                    3
#define D3DBLEND_INVSRCCOLOR                 4
#define D3DBLEND_SRCALPHA                    5
#define D3DBLEND_INVSRCALPHA                 6
#define D3DBLEND_DESTALPHA                   7
#define D3DBLEND_INVDESTALPHA                8
#define D3DBLEND_DESTCOLOR                   9
#define D3DBLEND_INVDESTCOLOR                10
#define D3DBLEND_SRCALPHASAT                 11
#define D3DBLEND_BOTHSRCALPHA                12
#define D3DBLEND_BOTHINVSRCALPHA             13
#define D3DBLEND_BLENDFACTOR                 14
#define D3DBLEND_INVBLENDFACTOR              15
#define D3DBLEND_SRCCOLOR2                   16
#define D3DBLEND_INVSRCCOLOR2                17
// D3DBLENDOP
#define D3DBLENDOP_ADD                       1
#define D3DBLENDOP_SUBTRACT                  2
#define D3DBLENDOP_REVSUBTRACT               3
#define D3DBLENDOP_MIN                       4
#define D3DBLENDOP_MAX                       5
// D3DCMPFUNC
#define D3DCMP_NEVER                         1
#define D3DCMP_LESS                          2
#define D3DCMP_EQUAL                         3
#define D3DCMP_LESSEQUAL                     4
#define D3DCMP_GREATER                       5
#define D3DCMP_NOTEQUAL                      6
#define D3DCMP_GREATEREQUAL                  7
#define D3DCMP_ALWAYS                        8
// D3DCULL
#define D3DCULL_NONE                         1
#define D3DCULL_CW                           2
#define D3DCULL_CCW                          3
// D3DDEVTYPE
#define D3DDEVTYPE_HAL                       1
#define D3DDEVTYPE_REF                       2
#define D3DDEVTYPE_SW                        3
#define D3DDEVTYPE_NULLREF                   4
// D3DFILLMODE
#define D3DFILL_POINT                        1
#define D3DFILL_WIREFRAME                    2
#define D3DFILL_SOLID                        3
// D3DFOGMODE
#define D3DFOG_NONE                          0
#define D3DFOG_EXP                           1
#define D3DFOG_EXP2                          2
#define D3DFOG_LINEAR                        3
// D3DFORMAT
#define D3DFMT_UNKNOWN                       0
#define D3DFMT_R8G8B8                        20
#define D3DFMT_A8R8G8B8                      21
#define D3DFMT_X8R8G8B8                      22
#define D3DFMT_R5G6B5                        23
#define D3DFMT_X1R5G5B5                      24
#define D3DFMT_A1R5G5B5                      25
#define D3DFMT_A4R4G4B4                      26
#define D3DFMT_R3G3B2                        27
#define D3DFMT_A8                            28
#define D3DFMT_A8R3G3B2                      29
#define D3DFMT_X4R4G4B4                      30
#define D3DFMT_A2B10G10R10                   31
#define D3DFMT_A8B8G8R8                      32
#define D3DFMT_X8B8G8R8                      33
#define D3DFMT_G16R16                        34
#define D3DFMT_A2R10G10B10                   35
#define D3DFMT_A16B16G16R16                  36
#define D3DFMT_A8P8                          40
#define D3DFMT_P8                            41
#define D3DFMT_L8                            50
#define D3DFMT_A8L8                          51
#define D3DFMT_A4L4                          52
#define D3DFMT_V8U8                          60
#define D3DFMT_L6V5U5                        61
#define D3DFMT_X8L8V8U8                      62
#define D3DFMT_Q8W8V8U8                      63
#define D3DFMT_V16U16                        64
#define D3DFMT_A2W10V10U10                   67
#define D3DFMT_UYVY                          0x59565955
#define D3DFMT_YUY2                          0x32595559
#define D3DFMT_DXT1                          0x31545844
#define D3DFMT_DXT2                          0x32545844
#define D3DFMT_DXT3                          0x33545844
#define D3DFMT_DXT4                          0x34545844
#define D3DFMT_DXT5                          0x35545844
#define D3DFMT_MULTI2_ARGB8                  0x3154454d
#define D3DFMT_G8R8_G8B8                     0x42475247
#define D3DFMT_R8G8_B8G8                     0x47424752
#define D3DFMT_D16_LOCKABLE                  70
#define D3DFMT_D32                           71
#define D3DFMT_D15S1                         73
#define D3DFMT_D24S8                         75
#define D3DFMT_D24X8                         77
#define D3DFMT_D24X4S4                       79
#define D3DFMT_D16                           80
#define D3DFMT_L16                           81
#define D3DFMT_D32F_LOCKABLE                 82
#define D3DFMT_D24FS8                        83
#define D3DFMT_D32_LOCKABLE                  84
#define D3DFMT_S8_LOCKABLE                   85
#define D3DFMT_VERTEXDATA                    100
#define D3DFMT_INDEX16                       101
#define D3DFMT_INDEX32                       102
#define D3DFMT_Q16W16V16U16                  110
#define D3DFMT_R16F                          111
#define D3DFMT_G16R16F                       112
#define D3DFMT_A16B16G16R16F                 113
#define D3DFMT_R32F                          114
#define D3DFMT_G32R32F                       115
#define D3DFMT_A32B32G32R32F                 116
#define D3DFMT_CxV8U8                        117
#define D3DFMT_A1                            118
#define D3DFMT_A2B10G10R10_XR_BIAS           119
#define D3DFMT_BINARYBUFFER                  199
// D3DMULTISAMPLE_TYPE
#define D3DMULTISAMPLE_NONE                  0
#define D3DMULTISAMPLE_NONMASKABLE           1
#define D3DMULTISAMPLE_2_SAMPLES             2
#define D3DMULTISAMPLE_3_SAMPLES             3
#define D3DMULTISAMPLE_4_SAMPLES             4
#define D3DMULTISAMPLE_5_SAMPLES             5
#define D3DMULTISAMPLE_6_SAMPLES             6
#define D3DMULTISAMPLE_7_SAMPLES             7
#define D3DMULTISAMPLE_8_SAMPLES             8
#define D3DMULTISAMPLE_9_SAMPLES             9
#define D3DMULTISAMPLE_10_SAMPLES            10
#define D3DMULTISAMPLE_11_SAMPLES            11
#define D3DMULTISAMPLE_12_SAMPLES            12
#define D3DMULTISAMPLE_13_SAMPLES            13
#define D3DMULTISAMPLE_14_SAMPLES            14
#define D3DMULTISAMPLE_15_SAMPLES            15
#define D3DMULTISAMPLE_16_SAMPLES            16
// D3DPOOL
#define D3DPOOL_DEFAULT                      0
#define D3DPOOL_MANAGED                      1
#define D3DPOOL_SYSTEMMEM                    2
#define D3DPOOL_SCRATCH                      3
// D3DPRIMITIVETYPE
#define D3DPT_POINTLIST                      1
#define D3DPT_LINELIST                       2
#define D3DPT_LINESTRIP                      3
#define D3DPT_TRIANGLELIST                   4
#define D3DPT_TRIANGLESTRIP                  5
#define D3DPT_TRIANGLEFAN                    6
// D3DRENDERSTATETYPE
#define D3DRS_ZENABLE                        7
#define D3DRS_FILLMODE                       8
#define D3DRS_SHADEMODE                      9
#define D3DRS_ZWRITEENABLE                   14
#define D3DRS_ALPHATESTENABLE                15
#define D3DRS_LASTPIXEL                      16
#define D3DRS_SRCBLEND                       19
#define D3DRS_DESTBLEND                      20
#define D3DRS_CULLMODE                       22
#define D3DRS_ZFUNC                          23
#define D3DRS_ALPHAREF                       24
#define D3DRS_ALPHAFUNC                      25
#define D3DRS_DITHERENABLE                   26
#define D3DRS_ALPHABLENDENABLE               27
#define D3DRS_FOGENABLE                      28
#define D3DRS_SPECULARENABLE                 29
#define D3DRS_FOGCOLOR                       34
#define D3DRS_FOGTABLEMODE                   35
#define D3DRS_FOGSTART                       36
#define D3DRS_FOGEND                         37
#define D3DRS_FOGDENSITY                     38
#define D3DRS_RANGEFOGENABLE                 48
#define D3DRS_STENCILENABLE                  52
#define D3DRS_STENCILFAIL                    53
#define D3DRS_STENCILZFAIL                   54
#define D3DRS_STENCILPASS                    55
#define D3DRS_STENCILFUNC                    56
#define D3DRS_STENCILREF                     57
#define D3DRS_STENCILMASK                    58
#define D3DRS_STENCILWRITEMASK               59
#define D3DRS_TEXTUREFACTOR                  60
#define D3DRS_WRAP0                          128
#define D3DRS_WRAP1                          129
#define D3DRS_WRAP2                          130
#define D3DRS_WRAP3                          131
#define D3DRS_WRAP4                          132
#define D3DRS_WRAP5                          133
#define D3DRS_WRAP6                          134
#define D3DRS_WRAP7                          135
#define D3DRS_CLIPPING                       136
#define D3DRS_LIGHTING                       137
#define D3DRS_AMBIENT                        139
#define D3DRS_FOGVERTEXMODE                  140
#define D3DRS_COLORVERTEX                    141
#define D3DRS_LOCALVIEWER                    142
#define D3DRS_NORMALIZENORMALS               143
#define D3DRS_DIFFUSEMATERIALSOURCE          145
#define D3DRS_SPECULARMATERIALSOURCE         146
#define D3DRS_AMBIENTMATERIALSOURCE          147
#define D3DRS_EMISSIVEMATERIALSOURCE         148
#define D3DRS_VERTEXBLEND                    151
#define D3DRS_CLIPPLANEENABLE                152
#define D3DRS_POINTSIZE                      154
#define D3DRS_POINTSIZE_MIN                  155
#define D3DRS_POINTSPRITEENABLE              156
#define D3DRS_POINTSCALEENABLE               157
#define D3DRS_POINTSCALE_A                   158
#define D3DRS_POINTSCALE_B                   159
#define D3DRS_POINTSCALE_C                   160
#define D3DRS_MULTISAMPLEANTIALIAS           161
#define D3DRS_MULTISAMPLEMASK                162
#define D3DRS_PATCHEDGESTYLE                 163
#define D3DRS_DEBUGMONITORTOKEN              165
#define D3DRS_POINTSIZE_MAX                  166
#define D3DRS_INDEXEDVERTEXBLENDENABLE       167
#define D3DRS_COLORWRITEENABLE               168
#define D3DRS_TWEENFACTOR                    170
#define D3DRS_BLENDOP                        171
#define D3DRS_POSITIONDEGREE                 172
#define D3DRS_NORMALDEGREE                   173
#define D3DRS_SCISSORTESTENABLE              174
#define D3DRS_SLOPESCALEDEPTHBIAS            175
#define D3DRS_ANTIALIASEDLINEENABLE          176
#define D3DRS_MINTESSELLATIONLEVEL           178
#define D3DRS_MAXTESSELLATIONLEVEL           179
#define D3DRS_ADAPTIVETESS_X                 180
#define D3DRS_ADAPTIVETESS_Y                 181
#define D3DRS_ADAPTIVETESS_Z                 182
#define D3DRS_ADAPTIVETESS_W                 183
#define D3DRS_ENABLEADAPTIVETESSELLATION     184
#define D3DRS_TWOSIDEDSTENCILMODE            185
#define D3DRS_CCW_STENCILFAIL                186
#define D3DRS_CCW_STENCILZFAIL               187
#define D3DRS_CCW_STENCILPASS                188
#define D3DRS_CCW_STENCILFUNC                189
#define D3DRS_COLORWRITEENABLE1              190
#define D3DRS_COLORWRITEENABLE2              191
#define D3DRS_COLORWRITEENABLE3              192
#define D3DRS_BLENDFACTOR                    193
#define D3DRS_SRGBWRITEENABLE                194
#define D3DRS_DEPTHBIAS                      195
#define D3DRS_WRAP8                          198
#define D3DRS_WRAP9                          199
#define D3DRS_WRAP10                         200
#define D3DRS_WRAP11                         201
#define D3DRS_WRAP12                         202
#define D3DRS_WRAP13                         203
#define D3DRS_WRAP14                         204
#define D3DRS_WRAP15                         205
#define D3DRS_SEPARATEALPHABLENDENABLE       206
#define D3DRS_SRCBLENDALPHA                  207
#define D3DRS_DESTBLENDALPHA                 208
#define D3DRS_BLENDOPALPHA                   209
// D3DRESOURCETYPE
#define D3DRTYPE_SURFACE                     1
#define D3DRTYPE_VOLUME                      2
#define D3DRTYPE_TEXTURE                     3
#define D3DRTYPE_VOLUMETEXTURE               4
#define D3DRTYPE_CUBETEXTURE                 5
#define D3DRTYPE_VERTEXBUFFER                6
#define D3DRTYPE_INDEXBUFFER                 7
// D3DSHADEMODE
#define D3DSHADE_FLAT                        1
#define D3DSHADE_GOURAUD                     2
#define D3DSHADE_PHONG                       3
// D3DSTENCILOP
#define D3DSTENCILOP_KEEP                    1
#define D3DSTENCILOP_ZERO                    2
#define D3DSTENCILOP_REPLACE                 3
#define D3DSTENCILOP_INCRSAT                 4
#define D3DSTENCILOP_DECRSAT                 5
#define D3DSTENCILOP_INVERT                  6
#define D3DSTENCILOP_INCR                    7
#define D3DSTENCILOP_DECR                    8
// D3DSWAPEFFECT
#define D3DSWAPEFFECT_DISCARD                1
#define D3DSWAPEFFECT_FLIP                   2
#define D3DSWAPEFFECT_COPY                   3
#define D3DSWAPEFFECT_OVERLAY                4
#define D3DSWAPEFFECT_FLIPEX                 5
// D3DTEXTUREADDRESS
#define D3DTADDRESS_WRAP                     1
#define D3DTADDRESS_MIRROR                   2
#define D3DTADDRESS_CLAMP                    3
#define D3DTADDRESS_BORDER                   4
#define D3DTADDRESS_MIRRORONCE               5
// D3DTEXTUREFILTERTYPE
#define D3DTEXF_NONE                         0
#define D3DTEXF_POINT                        1
#define D3DTEXF_LINEAR                       2
#define D3DTEXF_ANISOTROPIC                  3
#define D3DTEXF_FLATCUBIC                    4
#define D3DTEXF_GAUSSIANCUBIC                5
#define D3DTEXF_PYRAMIDALQUAD                6
#define D3DTEXF_GAUSSIANQUAD                 7
#define D3DTEXF_CONVOLUTIONMONO              8
// D3DTEXTUREOP
#define D3DTOP_DISABLE                       1
#define D3DTOP_SELECTARG1                    2
#define D3DTOP_SELECTARG2                    3
#define D3DTOP_MODULATE                      4
#define D3DTOP_MODULATE2X                    5
#define D3DTOP_MODULATE4X                    6
#define D3DTOP_ADD                           7
#define D3DTOP_ADDSIGNED                     8
#define D3DTOP_ADDSIGNED2X                   9
#define D3DTOP_SUBTRACT                      10
#define D3DTOP_ADDSMOOTH                     11
#define D3DTOP_BLENDDIFFUSEALPHA             12
#define D3DTOP_BLENDTEXTUREALPHA             13
#define D3DTOP_BLENDFACTORALPHA              14
#define D3DTOP_BLENDTEXTUREALPHAPM           15
#define D3DTOP_BLENDCURRENTALPHA             16
#define D3DTOP_PREMODULATE                   17
#define D3DTOP_MODULATEALPHA_ADDCOLOR        18
#define D3DTOP_MODULATECOLOR_ADDALPHA        19
#define D3DTOP_MODULATEINVALPHA_ADDCOLOR     20
#define D3DTOP_MODULATEINVCOLOR_ADDALPHA     21
#define D3DTOP_BUMPENVMAP                    22
#define D3DTOP_BUMPENVMAPLUMINANCE           23
#define D3DTOP_DOTPRODUCT3                   24
#define D3DTOP_MULTIPLYADD                   25
#define D3DTOP_LERP                          26
// D3DTEXTURESTAGESTATETYPE
#define D3DTSS_COLOROP                       1
#define D3DTSS_COLORARG1                     2
#define D3DTSS_COLORARG2                     3
#define D3DTSS_ALPHAOP                       4
#define D3DTSS_ALPHAARG1                     5
#define D3DTSS_ALPHAARG2                     6
#define D3DTSS_BUMPENVMAT00                  7
#define D3DTSS_BUMPENVMAT01                  8
#define D3DTSS_BUMPENVMAT10                  9
#define D3DTSS_BUMPENVMAT11                  10
#define D3DTSS_TEXCOORDINDEX                 11
#define D3DTSS_BUMPENVLSCALE                 22
#define D3DTSS_BUMPENVLOFFSET                23
#define D3DTSS_TEXTURETRANSFORMFLAGS         24
#define D3DTSS_COLORARG0                     26
#define D3DTSS_ALPHAARG0                     27
#define D3DTSS_RESULTARG                     28
#define D3DTSS_CONSTANT                      32
// D3DSAMPLERSTATETYPE
#define D3DSAMP_ADDRESSU                     1
#define D3DSAMP_ADDRESSV                     2
#define D3DSAMP_ADDRESSW                     3
#define D3DSAMP_BORDERCOLOR                  4
#define D3DSAMP_MAGFILTER                    5
#define D3DSAMP_MINFILTER                    6
#define D3DSAMP_MIPFILTER                    7
#define D3DSAMP_MIPMAPLODBIAS                8
#define D3DSAMP_MAXMIPLEVEL                  9
#define D3DSAMP_MAXANISOTROPY                10
#define D3DSAMP_SRGBTEXTURE                  11
#define D3DSAMP_ELEMENTINDEX                 12
#define D3DSAMP_DMAPOFFSET                   13
// D3DTRANSFORMSTATETYPE
#define D3DTS_VIEW                           2
#define D3DTS_PROJECTION                     3
#define D3DTS_TEXTURE0                       16
#define D3DTS_TEXTURE1                       17
#define D3DTS_TEXTURE2                       18
#define D3DTS_TEXTURE3                       19
#define D3DTS_TEXTURE4                       20
#define D3DTS_TEXTURE5                       21
#define D3DTS_TEXTURE6                       22
#define D3DTS_TEXTURE7                       23
// D3DDECLTYPE
#define D3DDECLTYPE_FLOAT1                   0
#define D3DDECLTYPE_FLOAT2                   1
#define D3DDECLTYPE_FLOAT3                   2
#define D3DDECLTYPE_FLOAT4                   3
#define D3DDECLTYPE_D3DCOLOR                 4
#define D3DDECLTYPE_UBYTE4                   5
#define D3DDECLTYPE_SHORT2                   6
#define D3DDECLTYPE_SHORT4                   7
#define D3DDECLTYPE_UBYTE4N                  8
#define D3DDECLTYPE_SHORT2N                  9
#define D3DDECLTYPE_SHORT4N                  10
#define D3DDECLTYPE_USHORT2N                 11
#define D3DDECLTYPE_USHORT4N                 12
#define D3DDECLTYPE_UDEC3                    13
#define D3DDECLTYPE_DEC3N                    14
#define D3DDECLTYPE_FLOAT16_2                15
#define D3DDECLTYPE_FLOAT16_4                16
#define D3DDECLTYPE_UNUSED                   17
// D3DDECLUSAGE
#define D3DDECLUSAGE_POSITION                0
#define D3DDECLUSAGE_BLENDWEIGHT             1
#define D3DDECLUSAGE_BLENDINDICES            2
#define D3DDECLUSAGE_NORMAL                  3
#define D3DDECLUSAGE_PSIZE                   4
#define D3DDECLUSAGE_TEXCOORD                5
#define D3DDECLUSAGE_TANGENT                 6
#define D3DDECLUSAGE_BINORMAL                7
#define D3DDECLUSAGE_TESSFACTOR              8
#define D3DDECLUSAGE_POSITIONT               9
#define D3DDECLUSAGE_COLOR                   10
#define D3DDECLUSAGE_FOG                     11
#define D3DDECLUSAGE_DEPTH                   12
#define D3DDECLUSAGE_SAMPLE                  13
// D3DDECLMETHOD
#define D3DDECLMETHOD_DEFAULT                0
#define D3DDECLMETHOD_PARTIALU               1
#define D3DDECLMETHOD_PARTIALV               2
#define D3DDECLMETHOD_CROSSUV                3
#define D3DDECLMETHOD_UV                     4
#define D3DDECLMETHOD_LOOKUP                 5
#define D3DDECLMETHOD_LOOKUPPRESAMPLED       6
// D3DLIGHTTYPE
#define D3DLIGHT_POINT                       1
#define D3DLIGHT_SPOT                        2
#define D3DLIGHT_DIRECTIONAL                 3
// D3DQUERYTYPE
#define D3DQUERYTYPE_VCACHE                  4
#define D3DQUERYTYPE_RESOURCEMANAGER         5
#define D3DQUERYTYPE_VERTEXSTATS             6
#define D3DQUERYTYPE_EVENT                   8
#define D3DQUERYTYPE_OCCLUSION               9
#define D3DQUERYTYPE_TIMESTAMP               10
#define D3DQUERYTYPE_TIMESTAMPDISJOINT       11
#define D3DQUERYTYPE_TIMESTAMPFREQ           12
#define D3DQUERYTYPE_PIPELINETIMINGS         13
#define D3DQUERYTYPE_INTERFACETIMINGS        14
#define D3DQUERYTYPE_VERTEXTIMINGS           15
#define D3DQUERYTYPE_PIXELTIMINGS            16
#define D3DQUERYTYPE_BANDWIDTHTIMINGS        17
#define D3DQUERYTYPE_CACHEUTILIZATION        18
#define D3DQUERYTYPE_MEMORYPRESSURE          19
// D3DBACKBUFFER_TYPE
#define D3DBACKBUFFER_TYPE_MONO              0
#define D3DBACKBUFFER_TYPE_LEFT              1
#define D3DBACKBUFFER_TYPE_RIGHT             2
// D3DZBUFFERTYPE
#define D3DZB_FALSE                          0
#define D3DZB_TRUE                           1
#define D3DZB_USEW                           2
// D3DMATERIALCOLORSOURCE
#define D3DMCS_MATERIAL                      0
#define D3DMCS_COLOR1                        1
#define D3DMCS_COLOR2                        2
// D3DDEGREETYPE
#define D3DDEGREE_LINEAR                     1
#define D3DDEGREE_QUADRATIC                  2
#define D3DDEGREE_CUBIC                      3
#define D3DDEGREE_QUINTIC                    5
// D3DPATCHEDGESTYLE
#define D3DPATCHEDGE_DISCRETE                0
#define D3DPATCHEDGE_CONTINUOUS              1
// D3DBASISTYPE
#define D3DBASIS_BEZIER                      0
#define D3DBASIS_BSPLINE                     1
#define D3DBASIS_INTERPOLATE                 2
// D3DCUBEMAP_FACES
#define D3DCUBEMAP_FACE_POSITIVE_X           0
#define D3DCUBEMAP_FACE_NEGATIVE_X           1
#define D3DCUBEMAP_FACE_POSITIVE_Y           2
#define D3DCUBEMAP_FACE_NEGATIVE_Y           3
#define D3DCUBEMAP_FACE_POSITIVE_Z           4
#define D3DCUBEMAP_FACE_NEGATIVE_Z           5
// D3DTEXTURETRANSFORMFLAGS
#define D3DTTFF_DISABLE                      0
#define D3DTTFF_COUNT1                       1
#define D3DTTFF_COUNT2                       2
#define D3DTTFF_COUNT3                       3
#define D3DTTFF_COUNT4                       4
#define D3DTTFF_PROJECTED                    0x100
// D3DSCANLINEORDERING
#define D3DSCANLINEORDERING_UNKNOWN          0
#define D3DSCANLINEORDERING_PROGRESSIVE      1
#define D3DSCANLINEORDERING_INTERLACED       2
#define D3DCLEAR_TARGET                      0x00000001u
#define D3DCLEAR_ZBUFFER                     0x00000002u
#define D3DCLEAR_STENCIL                     0x00000004u
#define D3DCS_LEFT                           0x00000001u
#define D3DCS_RIGHT                          0x00000002u
#define D3DCS_TOP                            0x00000004u
#define D3DCS_BOTTOM                         0x00000008u
#define D3DCS_FRONT                          0x00000010u
#define D3DCS_BACK                           0x00000020u
#define D3DCS_PLANE0                         0x00000040u
#define D3DCS_PLANE1                         0x00000080u
#define D3DCS_PLANE2                         0x00000100u
#define D3DCS_PLANE3                         0x00000200u
#define D3DCS_PLANE4                         0x00000400u
#define D3DCS_PLANE5                         0x00000800u
#define D3DCS_ALL                            0x00000fffu
#define D3DFVF_TEXTUREFORMAT1                0x00000003u
#define D3DFVF_TEXTUREFORMAT2                0x00000000u
#define D3DFVF_TEXTUREFORMAT3                0x00000001u
#define D3DFVF_TEXTUREFORMAT4                0x00000002u
#define D3DLOCK_READONLY                     0x00000010u
#define D3DLOCK_NOSYSLOCK                    0x00000800u
#define D3DLOCK_NOOVERWRITE                  0x00001000u
#define D3DLOCK_DISCARD                      0x00002000u
#define D3DLOCK_DONOTWAIT                    0x00004000u
#define D3DLOCK_NO_DIRTY_UPDATE              0x00008000u
#define D3DMAXUSERCLIPPLANES                 0x00000020u
#define D3DTSS_TCI_PASSTHRU                  0x00000000u
#define D3DTSS_TCI_CAMERASPACENORMAL         0x00010000u
#define D3DTSS_TCI_CAMERASPACEPOSITION       0x00020000u
#define D3DTSS_TCI_CAMERASPACEREFLECTIONVECTOR 0x00030000u
#define D3DTSS_TCI_SPHEREMAP                 0x00040000u
#define D3DUSAGE_RENDERTARGET                0x00000001u
#define D3DUSAGE_DEPTHSTENCIL                0x00000002u
#define D3DUSAGE_WRITEONLY                   0x00000008u
#define D3DUSAGE_SOFTWAREPROCESSING          0x00000010u
#define D3DUSAGE_DONOTCLIP                   0x00000020u
#define D3DUSAGE_POINTS                      0x00000040u
#define D3DUSAGE_RTPATCHES                   0x00000080u
#define D3DUSAGE_NPATCHES                    0x00000100u
#define D3DUSAGE_DYNAMIC                     0x00000200u
#define D3DUSAGE_AUTOGENMIPMAP               0x00000400u
#define D3DUSAGE_DMAP                        0x00004000u
#define D3DUSAGE_RESTRICTED_CONTENT          0x00000800u
#define D3DUSAGE_RESTRICT_SHARED_RESOURCE_DRIVER 0x00001000u
#define D3DUSAGE_RESTRICT_SHARED_RESOURCE    0x00002000u
#define D3DUSAGE_NONSECURE                   0x00800000u
#define D3DUSAGE_TEXTAPI                     0x10000000u
#define D3DUSAGE_QUERY_LEGACYBUMPMAP         0x00008000u
#define D3DUSAGE_QUERY_SRGBREAD              0x00010000u
#define D3DUSAGE_QUERY_FILTER                0x00020000u
#define D3DUSAGE_QUERY_SRGBWRITE             0x00040000u
#define D3DUSAGE_QUERY_POSTPIXELSHADER_BLENDING 0x00080000u
#define D3DUSAGE_QUERY_VERTEXTEXTURE         0x00100000u
#define D3DUSAGE_QUERY_WRAPANDMIP            0x00200000u
#define D3DWRAP_U                            0x00000001u
#define D3DWRAP_V                            0x00000002u
#define D3DWRAP_W                            0x00000004u
#define D3DFVF_RESERVED0                     0x00000001u
#define D3DFVF_POSITION_MASK                 0x0000400eu
#define D3DFVF_XYZ                           0x00000002u
#define D3DFVF_XYZRHW                        0x00000004u
#define D3DFVF_XYZB1                         0x00000006u
#define D3DFVF_XYZB2                         0x00000008u
#define D3DFVF_XYZB3                         0x0000000au
#define D3DFVF_XYZB4                         0x0000000cu
#define D3DFVF_XYZB5                         0x0000000eu
#define D3DFVF_XYZW                          0x00004002u
#define D3DFVF_NORMAL                        0x00000010u
#define D3DFVF_PSIZE                         0x00000020u
#define D3DFVF_DIFFUSE                       0x00000040u
#define D3DFVF_SPECULAR                      0x00000080u
#define D3DFVF_TEXCOUNT_MASK                 0x00000f00u
#define D3DFVF_TEXCOUNT_SHIFT                0x00000008u
#define D3DFVF_TEX0                          0x00000000u
#define D3DFVF_TEX1                          0x00000100u
#define D3DFVF_TEX2                          0x00000200u
#define D3DFVF_TEX3                          0x00000300u
#define D3DFVF_TEX4                          0x00000400u
#define D3DFVF_TEX5                          0x00000500u
#define D3DFVF_TEX6                          0x00000600u
#define D3DFVF_TEX7                          0x00000700u
#define D3DFVF_TEX8                          0x00000800u
#define D3DFVF_LASTBETA_UBYTE4               0x00001000u
#define D3DFVF_LASTBETA_D3DCOLOR             0x00008000u
#define D3DFVF_RESERVED2                     0x00006000u
#define D3DTA_SELECTMASK                     0x0000000fu
#define D3DTA_DIFFUSE                        0x00000000u
#define D3DTA_CURRENT                        0x00000001u
#define D3DTA_TEXTURE                        0x00000002u
#define D3DTA_TFACTOR                        0x00000003u
#define D3DTA_SPECULAR                       0x00000004u
#define D3DTA_TEMP                           0x00000005u
#define D3DTA_CONSTANT                       0x00000006u
#define D3DTA_COMPLEMENT                     0x00000010u
#define D3DTA_ALPHAREPLICATE                 0x00000020u
#define D3DCOLORWRITEENABLE_RED              0x00000001u
#define D3DCOLORWRITEENABLE_GREEN            0x00000002u
#define D3DCOLORWRITEENABLE_BLUE             0x00000004u
#define D3DCOLORWRITEENABLE_ALPHA            0x00000008u
#define D3DDMAPSAMPLER                       0x00000100u
#define D3DVERTEXTEXTURESAMPLER0             0x00000101u
#define D3DVERTEXTEXTURESAMPLER1             0x00000102u
#define D3DVERTEXTEXTURESAMPLER2             0x00000103u
#define D3DVERTEXTEXTURESAMPLER3             0x00000104u
#define D3DPRESENTFLAG_LOCKABLE_BACKBUFFER   0x00000001u
#define D3DPRESENTFLAG_DISCARD_DEPTHSTENCIL  0x00000002u
#define D3DPRESENTFLAG_DEVICECLIP            0x00000004u
#define D3DPRESENTFLAG_VIDEO                 0x00000010u
#define D3DPRESENTFLAG_NOAUTOROTATE          0x00000020u
#define D3DPRESENTFLAG_UNPRUNEDMODE          0x00000040u
#define D3DPRESENTFLAG_OVERLAY_LIMITEDRGB    0x00000080u
#define D3DPRESENTFLAG_OVERLAY_YCbCr_BT709   0x00000100u
#define D3DPRESENTFLAG_OVERLAY_YCbCr_xvYCC   0x00000200u
#define D3DPRESENTFLAG_RESTRICTED_CONTENT    0x00000400u
#define D3DPRESENTFLAG_RESTRICT_SHARED_RESOURCE_DRIVER 0x00000800u
#define D3DPRESENT_RATE_DEFAULT              0x00000000u
#define D3DISSUE_BEGIN                       0x00000002u
#define D3DISSUE_END                         0x00000001u
#define D3DGETDATA_FLUSH                     0x00000001u
#define D3DCREATE_FPU_PRESERVE               0x00000002u
#define D3DCREATE_MULTITHREADED              0x00000004u
#define D3DCREATE_PUREDEVICE                 0x00000010u
#define D3DCREATE_SOFTWARE_VERTEXPROCESSING  0x00000020u
#define D3DCREATE_HARDWARE_VERTEXPROCESSING  0x00000040u
#define D3DCREATE_MIXED_VERTEXPROCESSING     0x00000080u
#define D3DCREATE_DISABLE_DRIVER_MANAGEMENT  0x00000100u
#define D3DCREATE_ADAPTERGROUP_DEVICE        0x00000200u
#define D3DCREATE_DISABLE_DRIVER_MANAGEMENT_EX 0x00000400u
#define D3DCREATE_NOWINDOWCHANGES            0x00000800u
#define D3DCREATE_DISABLE_PSGP_THREADING     0x00002000u
#define D3DCREATE_ENABLE_PRESENTSTATS        0x00004000u
#define D3DCREATE_DISABLE_PRINTSCREEN        0x00008000u
#define D3DCREATE_SCREENSAVER                0x10000000u
#define D3DSPD_IUNKNOWN                      0x00000001u
#define D3DADAPTER_DEFAULT                   0x00000000u
#define D3DENUM_WHQL_LEVEL                   0x00000002u
#define D3DPRESENT_DONOTWAIT                 0x00000001u
#define D3DPRESENT_LINEAR_CONTENT            0x00000002u
#define D3DPRESENT_BACK_BUFFERS_MAX          0x00000003u
#define D3DPRESENT_BACK_BUFFERS_MAX_EX       0x0000001eu
#define D3DSGR_NO_CALIBRATION                0x00000000u
#define D3DSGR_CALIBRATE                     0x00000001u
#define D3DCURSOR_IMMEDIATE_UPDATE           0x00000001u
#define D3DERR_WRONGTEXTUREFORMAT            0x88760818u
#define D3DERR_UNSUPPORTEDCOLOROPERATION     0x88760819u
#define D3DERR_UNSUPPORTEDCOLORARG           0x8876081au
#define D3DERR_UNSUPPORTEDALPHAOPERATION     0x8876081bu
#define D3DERR_UNSUPPORTEDALPHAARG           0x8876081cu
#define D3DERR_TOOMANYOPERATIONS             0x8876081du
#define D3DERR_CONFLICTINGTEXTUREFILTER      0x8876081eu
#define D3DERR_UNSUPPORTEDFACTORVALUE        0x8876081fu
#define D3DERR_CONFLICTINGRENDERSTATE        0x88760821u
#define D3DERR_UNSUPPORTEDTEXTUREFILTER      0x88760822u
#define D3DERR_CONFLICTINGTEXTUREPALETTE     0x88760826u
#define D3DERR_DRIVERINTERNALERROR           0x88760827u
#define D3DERR_NOTFOUND                      0x88760866u
#define D3DERR_MOREDATA                      0x88760867u
#define D3DERR_DEVICELOST                    0x88760868u
#define D3DERR_DEVICENOTRESET                0x88760869u
#define D3DERR_NOTAVAILABLE                  0x8876086au
#define D3DERR_OUTOFVIDEOMEMORY              0x8876017cu
#define D3DERR_INVALIDDEVICE                 0x8876086bu
#define D3DERR_INVALIDCALL                   0x8876086cu
#define D3DERR_DRIVERINVALIDCALL             0x8876086du
#define D3DERR_WASSTILLDRAWING               0x8876021cu
#define D3DERR_DEVICEREMOVED                 0x88760870u
#define D3DERR_DEVICEHUNG                    0x88760874u
#define D3DERR_UNSUPPORTEDOVERLAY            0x8876087bu
#define D3DERR_UNSUPPORTEDOVERLAYFORMAT      0x8876087cu
#define D3DERR_CANNOTPROTECTCONTENT          0x8876087du
#define D3DERR_UNSUPPORTEDCRYPTO             0x8876087eu
#define D3DERR_PRESENT_STATISTICS_DISJOINT   0x88760884u
