#include "donner/engine/render3d/Shaders.h"
#include "donner/gpu/shader/wgsl/Compiler.h"

namespace donner::engine::render3d::shaders {
namespace {

using donner::gpu::shader::CompiledShaderView;
namespace wgsl = donner::gpu::shader::wgsl;

inline constexpr wgsl::SourceText kShadowSource{R"wgsl(
struct ShadowParams {
  lightViewProjFromModel: mat4x4<f32>,
  alphaCutout: u32,
  hasTexture: u32,
  pad0: u32,
  pad1: u32,
}

@group(0) @binding(0) var<uniform> params: ShadowParams;
@group(0) @binding(1) var albedoTex: texture_2d<f32>;
@group(0) @binding(2) var albedoSampler: sampler;

struct VsIn {
  @location(0) pos: vec4<f32>,
  @location(3) uv: vec2<f32>,
}

struct VsOut {
  @builtin(position) position: vec4<f32>,
  @location(0) uv: vec2<f32>,
  @location(1) depth: f32,
}

@vertex
fn vs_main(in: VsIn) -> VsOut {
  let clip = params.lightViewProjFromModel * vec4<f32>(in.pos.xyz, 1.0);
  let d = clip.z / max(clip.w, 1e-6);
  return VsOut(clip, in.uv, d);
}

fn packDepth24(d: f32) -> vec3<f32> {
  let v = clamp(d, 0.0, 1.0) * 16777215.0;
  let r = floor(v / 65536.0);
  let rem1 = v - r * 65536.0;
  let g = floor(rem1 / 256.0);
  let b = floor(rem1 - g * 256.0);
  return vec3<f32>(r / 255.0, g / 255.0, b / 255.0);
}

@fragment
fn fs_main(in: VsOut) -> @location(0) vec4<f32> {
  let sampled = textureSample(albedoTex, albedoSampler, in.uv);
  if ((params.alphaCutout != 0u) && (params.hasTexture != 0u)) {
    if (sampled.w < 0.5) {
      discard;
    }
  }
  return vec4<f32>(packDepth24(in.depth), 1.0);
}
)wgsl"};

constexpr auto kArtifact = wgsl::Compile<kShadowSource, wgsl::Projection::All>();
constexpr CompiledShaderView kView = kArtifact.view();

}  // namespace

const CompiledShaderView& ShadowShader() {
  return kView;
}

}  // namespace donner::engine::render3d::shaders
