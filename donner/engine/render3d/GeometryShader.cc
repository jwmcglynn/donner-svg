#include "donner/engine/render3d/Shaders.h"
#include "donner/gpu/shader/wgsl/Compiler.h"

namespace donner::engine::render3d::shaders {
namespace {

using donner::gpu::shader::CompiledShaderView;
namespace wgsl = donner::gpu::shader::wgsl;

inline constexpr wgsl::SourceText kGeometrySource{R"wgsl(
struct FrameUniforms {
  viewProjFromWorld: mat4x4<f32>,
  viewFromWorld: mat4x4<f32>,
  lightViewProjFromWorld: mat4x4<f32>,
  cameraPosAndNear: vec4<f32>,
  lightDirAndSteps: vec4<f32>,
  lightColorAndShadowBias: vec4<f32>,
  shadowColorAndThreshold: vec4<f32>,
  midParams: vec4<f32>,
  rimColorAndThreshold: vec4<f32>,
  rimStrengthAndFogParams: vec4<f32>,
  fogColorAndMax: vec4<f32>,
  depthParams: vec4<f32>,
}

struct DrawUniforms {
  worldFromModel: mat4x4<f32>,
  normalFromModel: mat4x4<f32>,
  tint: vec4<f32>,
  flags: vec4<u32>,
}

@group(0) @binding(0) var<uniform> frame: FrameUniforms;
@group(0) @binding(1) var<uniform> draw: DrawUniforms;
@group(0) @binding(2) var albedoTex: texture_2d<f32>;
@group(0) @binding(3) var albedoSampler: sampler;
@group(0) @binding(4) var shadowTex: texture_2d<f32>;

struct VsIn {
  @location(0) pos: vec4<f32>,
  @location(1) normal: vec4<f32>,
  @location(2) color: vec4<f32>,
  @location(3) uv: vec2<f32>,
}

struct VsOut {
  @builtin(position) position: vec4<f32>,
  @location(0) worldPos: vec3<f32>,
  @location(1) worldNormal: vec3<f32>,
  @location(2) viewNormal: vec3<f32>,
  @location(3) color: vec4<f32>,
  @location(4) uv: vec2<f32>,
  @location(5) viewDepth: f32,
}

@vertex
fn vs_main(in: VsIn) -> VsOut {
  let wp4 = draw.worldFromModel * vec4<f32>(in.pos.xyz, 1.0);
  let wp = wp4.xyz;
  let wn = normalize((draw.normalFromModel * vec4<f32>(in.normal.xyz, 0.0)).xyz);
  let vn = normalize((frame.viewFromWorld * vec4<f32>(wn, 0.0)).xyz);
  let vp = frame.viewFromWorld * vec4<f32>(wp, 1.0);
  let clip = frame.viewProjFromWorld * vec4<f32>(wp, 1.0);
  return VsOut(clip, wp, wn, vn, in.color, in.uv, -vp.z);
}

fn packDepth24(d: f32) -> vec3<f32> {
  let v = clamp(d, 0.0, 1.0) * 16777215.0;
  let r = floor(v / 65536.0);
  let rem1 = v - r * 65536.0;
  let g = floor(rem1 / 256.0);
  let b = floor(rem1 - g * 256.0);
  return vec3<f32>(r / 255.0, g / 255.0, b / 255.0);
}

fn unpackDepth24(rgb: vec3<f32>) -> f32 {
  let r = floor(rgb.x * 255.0 + 0.5);
  let g = floor(rgb.y * 255.0 + 0.5);
  let b = floor(rgb.z * 255.0 + 0.5);
  return (r * 65536.0 + g * 256.0 + b) / 16777215.0;
}

fn shadeSurface(worldPos: vec3<f32>, worldNormal: vec3<f32>, baseColor: vec3<f32>, flags: u32) -> vec3<f32> {
  var color = baseColor;
  let lit = (flags & 4u) != 0u;
  if (lit) {
    let n = normalize(worldNormal);
    let toLight = frame.lightDirAndSteps.xyz;
    let ndotl = dot(n, toLight);

    var inShadow = false;
    let receiveShadow = (flags & 8u) != 0u;
    if (receiveShadow && (frame.midParams.z > 0.5)) {
      let biasedPos = worldPos + n * frame.depthParams.y;
      let lp = frame.lightViewProjFromWorld * vec4<f32>(biasedPos, 1.0);
      let invW = 1.0 / max(lp.w, 1e-6);
      let lndc = lp.xyz * invW;
      let suv = vec2<f32>(lndc.x * 0.5 + 0.5, 0.5 - lndc.y * 0.5);
      if ((suv.x >= 0.0) && (suv.x <= 1.0) && (suv.y >= 0.0) && (suv.y <= 1.0) &&
          (lndc.z >= 0.0) && (lndc.z <= 1.0)) {
        let size = frame.midParams.w;
        let sx = i32(clamp(floor(suv.x * size), 0.0, size - 1.0));
        let sy = i32(clamp(floor(suv.y * size), 0.0, size - 1.0));
        let mapDepth = unpackDepth24(textureLoad(shadowTex, vec2<i32>(sx, sy), 0i).xyz);
        if ((lndc.z - frame.lightColorAndShadowBias.w) > mapDepth) {
          inShadow = true;
        }
      }
    }

    let shadowColor = frame.shadowColorAndThreshold.xyz;
    let lightColor = frame.lightColorAndShadowBias.xyz;
    let shadowThreshold = frame.shadowColorAndThreshold.w;
    var shade = lightColor;
    if (inShadow || (ndotl < shadowThreshold)) {
      shade = shadowColor;
    } else if ((frame.lightDirAndSteps.w >= 2.5) && (ndotl < frame.midParams.x)) {
      let w = frame.midParams.y;
      shade = shadowColor + (lightColor - shadowColor) * w;
    }
    color = baseColor * shade;

    let rimStrength = frame.rimStrengthAndFogParams.x;
    if ((rimStrength > 0.0) && (!inShadow) && (ndotl > shadowThreshold)) {
      let viewDir = normalize(frame.cameraPosAndNear.xyz - worldPos);
      let rim = 1.0 - max(dot(n, viewDir), 0.0);
      if (rim >= frame.rimColorAndThreshold.w) {
        let rimColor = frame.rimColorAndThreshold.xyz;
        color = color + (rimColor - color) * rimStrength;
      }
    }
  }

  let fogBands = frame.rimStrengthAndFogParams.w;
  if (fogBands >= 1.0) {
    let fogStart = frame.rimStrengthAndFogParams.y;
    let fogEnd = frame.rimStrengthAndFogParams.z;
    let dist = length(worldPos - frame.cameraPosAndNear.xyz);
    let t = clamp((dist - fogStart) / max(fogEnd - fogStart, 1e-4), 0.0, 1.0);
    var banded = 0.0;
    if (t > 0.0) {
      banded = min(floor(t * fogBands) + 1.0, fogBands) / fogBands;
    }
    let fogAmt = banded * frame.fogColorAndMax.w;
    let fogColor = frame.fogColorAndMax.xyz;
    color = color + (fogColor - color) * fogAmt;
  }

  return clamp(color, vec3<f32>(0.0), vec3<f32>(1.0));
}

struct GBufferOut {
  @location(0) color: vec4<f32>,
  @location(1) normalId: vec4<f32>,
  @location(2) depthFlag: vec4<f32>,
}

@fragment
fn fs_gbuffer(in: VsOut) -> GBufferOut {
  let flags = draw.flags.x;
  let sampled = textureSample(albedoTex, albedoSampler, in.uv);
  var albedo = in.color.xyz * draw.tint.xyz;
  if ((flags & 1u) != 0u) {
    if (((flags & 2u) != 0u) && (sampled.w < 0.5)) {
      discard;
    }
    let texRgb = select(vec3<f32>(0.0), sampled.xyz / max(sampled.w, 1e-4), sampled.w > 1e-4);
    albedo = albedo * texRgb;
  }

  let litColor = shadeSurface(in.worldPos, in.worldNormal, albedo, flags);
  let vn = normalize(in.viewNormal) * 0.5 + vec3<f32>(0.5);
  let groupNorm = f32(draw.flags.y) / 255.0;
  let nearZ = frame.cameraPosAndNear.w;
  let farZ = frame.depthParams.x;
  let linDepth = clamp((in.viewDepth - nearZ) / max(farZ - nearZ, 1e-4), 0.0, 1.0);
  let outlineFlag = select(0.5, 1.0, (flags & 16u) != 0u);
  return GBufferOut(
    vec4<f32>(litColor, 1.0),
    vec4<f32>(vn, groupNorm),
    vec4<f32>(packDepth24(linDepth), outlineFlag)
  );
}

@fragment
fn fs_overlay(in: VsOut) -> @location(0) vec4<f32> {
  let flags = draw.flags.x;
  let sampled = textureSample(albedoTex, albedoSampler, in.uv);
  var albedo = in.color.xyz * draw.tint.xyz;
  var alpha = in.color.w * draw.tint.w;
  if ((flags & 1u) != 0u) {
    alpha = alpha * sampled.w;
    let texRgb = select(vec3<f32>(0.0), sampled.xyz / max(sampled.w, 1e-4), sampled.w > 1e-4);
    albedo = albedo * texRgb;
  }
  if (alpha < 0.01) {
    discard;
  }
  let litColor = shadeSurface(in.worldPos, in.worldNormal, albedo, flags);
  return vec4<f32>(litColor * alpha, alpha);
}
)wgsl"};

constexpr auto kArtifact = wgsl::Compile<kGeometrySource, wgsl::Projection::All>();
constexpr CompiledShaderView kView = kArtifact.view();

}  // namespace

const CompiledShaderView& GeometryShader() {
  return kView;
}

}  // namespace donner::engine::render3d::shaders
