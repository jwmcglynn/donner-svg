#pragma once
/// @file
/// Uniform layouts and precompiled GPU shader artifacts of \ref donner::engine::render3d.

#include <cstdint>

#include "donner/gpu/shader/CompiledShader.h"

namespace donner::engine::render3d::shaders {

/// Packed GPU vertex layout matching the 64-byte vertex buffer stride.
struct alignas(16) GpuVertex {
  float pos[4];     //!< Model-space position (xyz, 1.0).
  float normal[4];  //!< Model-space unit normal (xyz, 0.0).
  float color[4];   //!< Straight-alpha RGBA vertex color.
  float uv[2];      //!< Texture coordinates.
  float pad[2];     //!< Tail padding to 64 bytes.
};
static_assert(sizeof(GpuVertex) == 64);

/// Uniform block for the shadow depth pass.
struct alignas(16) ShadowParams {
  float lightViewProjFromModel[16];  //!< Model to light clip-space matrix.
  uint32_t alphaCutout;              //!< Nonzero to discard texels with alpha < 0.5.
  uint32_t hasTexture;               //!< Nonzero when binding 1 carries a real texture.
  uint32_t pad0;                     //!< Reserved; zero.
  uint32_t pad1;                     //!< Reserved; zero.
};
static_assert(sizeof(ShadowParams) == 80);

/// Per-frame uniform block shared by the geometry and overlay passes.
struct alignas(16) FrameUniforms {
  float viewProjFromWorld[16];       //!< World to clip-space matrix.
  float viewFromWorld[16];           //!< World to view-space matrix.
  float lightViewProjFromWorld[16];  //!< World to light clip-space matrix.
  float cameraPosAndNear[4];         //!< xyz = camera position, w = nearZ.
  float lightDirAndSteps[4];         //!< xyz = unit vector toward light, w = toon steps (2 or 3).
  float lightColorAndShadowBias[4];  //!< xyz = lit tint, w = shadow depth bias.
  float shadowColorAndThreshold[4];  //!< xyz = shadow tint, w = shadow NdotL threshold.
  float midParams[4];  //!< x = mid threshold, y = mid weight, z = shadow enabled, w = shadow size.
  float rimColorAndThreshold[4];  //!< xyz = rim color, w = rim threshold.
  float
      rimStrengthAndFogParams[4];  //!< x = rim strength, y = fog start, z = fog end, w = fog bands.
  float fogColorAndMax[4];         //!< xyz = fog color, w = fog max amount.
  float depthParams[4];            //!< x = farZ, y = normal shadow offset, z = 0, w = 0.
};
static_assert(sizeof(FrameUniforms) == 336);

/// Per-draw uniform block for one mesh instance, card, or decal.
struct alignas(16) DrawUniforms {
  float worldFromModel[16];   //!< Model to world matrix.
  float normalFromModel[16];  //!< Upper-3x3 inverse-transpose in 4x4 layout.
  float tint[4];              //!< Instance RGBA tint.
  uint32_t flags[4];          //!< x = bitmask, y = outline group (0..255), z = 0, w = 0.
};
static_assert(sizeof(DrawUniforms) == 160);

/// Bitmask constants for `DrawUniforms::flags[0]`.
inline constexpr uint32_t kDrawFlagHasTexture = 1u << 0;
inline constexpr uint32_t kDrawFlagAlphaCutout = 1u << 1;
inline constexpr uint32_t kDrawFlagLit = 1u << 2;
inline constexpr uint32_t kDrawFlagReceiveShadow = 1u << 3;
inline constexpr uint32_t kDrawFlagOutline = 1u << 4;

/// Uniform block for the sky + screen-space outline composite pass.
struct alignas(16) CompositeParams {
  float camRightAndTanX[4];       //!< xyz = camera right, w = tan(fovX/2) or 0 for ortho.
  float camUpAndTanY[4];          //!< xyz = camera up, w = tan(fovY/2) or 0 for ortho.
  float camForwardAndOrtho[4];    //!< xyz = camera forward, w = 1 if orthographic else 0.
  float skyHorizonAndBands[4];    //!< xyz = horizon RGB, w = sky bands.
  float skyZenithAndTopElev[4];   //!< xyz = zenith RGB, w = top elevation sine.
  float outlineColorAndWidth[4];  //!< xyz = outline RGB, w = outline radius in sample pixels.
  float outlineThresholds[4];  //!< x = cos(creaseAngle), y = depthJump, z = outline enabled, w = 0.
  uint32_t targetSize[4];      //!< x = ssWidth, y = ssHeight, z = 0, w = 0.
};
static_assert(sizeof(CompositeParams) == 128);

/// Uniform block for the supersampling resolve pass.
struct alignas(16) ResolveParams {
  uint32_t samplesPerAxis;  //!< Supersampling grid edge (1..4).
  uint32_t ssWidth;         //!< Supersampled width in texels.
  uint32_t ssHeight;        //!< Supersampled height in texels.
  uint32_t pad0;            //!< Reserved; zero.
};
static_assert(sizeof(ResolveParams) == 16);

/// Precompiled shadow pass shader (WGSL, MSL and SPIR-V projections).
const gpu::shader::CompiledShaderView& ShadowShader();
/// Precompiled toon geometry + overlay shader (WGSL, MSL and SPIR-V projections).
const gpu::shader::CompiledShaderView& GeometryShader();
/// Precompiled sky + silhouette/crease outline shader (WGSL, MSL and SPIR-V projections).
const gpu::shader::CompiledShaderView& CompositeShader();
/// Precompiled multisample resolve shader (WGSL, MSL and SPIR-V projections).
const gpu::shader::CompiledShaderView& ResolveShader();

}  // namespace donner::engine::render3d::shaders
