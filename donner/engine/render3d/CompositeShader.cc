#include "donner/engine/render3d/Shaders.h"
#include "donner/gpu/shader/wgsl/Compiler.h"

namespace donner::engine::render3d::shaders {
namespace {

using donner::gpu::shader::CompiledShaderView;
namespace wgsl = donner::gpu::shader::wgsl;

inline constexpr wgsl::SourceText kCompositeSource{R"wgsl(
struct CompositeParams {
  camRightAndTanX: vec4<f32>,
  camUpAndTanY: vec4<f32>,
  camForwardAndOrtho: vec4<f32>,
  skyHorizonAndBands: vec4<f32>,
  skyZenithAndTopElev: vec4<f32>,
  outlineColorAndWidth: vec4<f32>,
  outlineThresholds: vec4<f32>,
  targetSize: vec4<u32>,
}

@group(0) @binding(0) var<uniform> params: CompositeParams;
@group(0) @binding(1) var colorTex: texture_2d<f32>;
@group(0) @binding(2) var normalIdTex: texture_2d<f32>;
@group(0) @binding(3) var depthFlagTex: texture_2d<f32>;

struct VsOut {
  @builtin(position) position: vec4<f32>,
}

@vertex
fn vs_main(@builtin(vertex_index) vid: u32) -> VsOut {
  let x = select(-1.0, 3.0, vid == 1u);
  let y = select(-1.0, 3.0, vid == 2u);
  return VsOut(vec4<f32>(x, y, 0.0, 1.0));
}

fn unpackDepth24(rgb: vec3<f32>) -> f32 {
  let r = floor(rgb.x * 255.0 + 0.5);
  let g = floor(rgb.y * 255.0 + 0.5);
  let b = floor(rgb.z * 255.0 + 0.5);
  return (r * 65536.0 + g * 256.0 + b) / 16777215.0;
}

fn clampCoord(c: vec2<i32>, maxC: vec2<i32>) -> vec2<i32> {
  return clamp(c, vec2<i32>(0i, 0i), maxC);
}

fn skyColorAt(ndcX: f32, ndcY: f32) -> vec3<f32> {
  var elev = 0.0;
  if (params.camForwardAndOrtho.w > 0.5) {
    elev = clamp(ndcY * 0.5 + 0.5, 0.0, 1.0) * params.skyZenithAndTopElev.w;
  } else {
    let ray = normalize(
      params.camForwardAndOrtho.xyz +
      params.camRightAndTanX.xyz * (ndcX * params.camRightAndTanX.w) +
      params.camUpAndTanY.xyz * (ndcY * params.camUpAndTanY.w)
    );
    elev = max(ray.y, 0.0);
  }
  let topElev = max(params.skyZenithAndTopElev.w, 1e-4);
  let t = clamp(elev / topElev, 0.0, 1.0);
  let bands = max(params.skyHorizonAndBands.w, 1.0);
  var banded = 0.0;
  if (bands > 1.0) {
    banded = min(floor(t * bands), bands - 1.0) / (bands - 1.0);
  }
  let h = params.skyHorizonAndBands.xyz;
  let z = params.skyZenithAndTopElev.xyz;
  return h + (z - h) * banded;
}

fn checkNeighbor(
  coord: vec2<i32>,
  maxC: vec2<i32>,
  centerNormId: vec4<f32>,
  centerDepthFlag: vec4<f32>
) -> bool {
  let centerIsGeo = centerDepthFlag.w > 0.25;
  let centerOutline = centerDepthFlag.w > 0.75;
  let centerGroup = i32(floor(centerNormId.w * 255.0 + 0.5));
  let centerDepth = select(2.0, unpackDepth24(centerDepthFlag.xyz), centerIsGeo);

  let nc = clampCoord(coord, maxC);
  let nNormId = textureLoad(normalIdTex, nc, 0i);
  let nDepthFlag = textureLoad(depthFlagTex, nc, 0i);
  let nIsGeo = nDepthFlag.w > 0.25;
  let nOutline = nDepthFlag.w > 0.75;
  let nGroup = i32(floor(nNormId.w * 255.0 + 0.5));
  let nDepth = select(2.0, unpackDepth24(nDepthFlag.xyz), nIsGeo);

  if ((!centerIsGeo) && (!nIsGeo)) {
    return false;
  }

  // Silhouette between distinct outline groups or between geometry and sky:
  // draw when the nearer side requests outlines so foreground edges stay crisp and even.
  if ((centerIsGeo != nIsGeo) || (centerGroup != nGroup)) {
    if (centerDepth <= nDepth) {
      return centerOutline;
    }
    return nOutline;
  }

  // Same outline group: draw creases where normals turn sharply or depth jumps sharply.
  if (centerOutline && nOutline) {
    let centerNormal = normalize(centerNormId.xyz * 2.0 - vec3<f32>(1.0));
    let nNormal = normalize(nNormId.xyz * 2.0 - vec3<f32>(1.0));
    if (dot(centerNormal, nNormal) < params.outlineThresholds.x) {
      return true;
    }
    let relDepth = abs(centerDepth - nDepth) / max(min(centerDepth, nDepth), 0.01);
    if (relDepth > params.outlineThresholds.y) {
      return true;
    }
  }
  return false;
}

@fragment
fn fs_main(in: VsOut) -> @location(0) vec4<f32> {
  let w = i32(params.targetSize.x);
  let h = i32(params.targetSize.y);
  let maxC = vec2<i32>(max(w - 1i, 0i), max(h - 1i, 0i));
  let c = clampCoord(vec2<i32>(i32(floor(in.position.x)), i32(floor(in.position.y))), maxC);

  let centerColor = textureLoad(colorTex, c, 0i).xyz;
  let centerNormId = textureLoad(normalIdTex, c, 0i);
  let centerDepthFlag = textureLoad(depthFlagTex, c, 0i);

  let isGeo = centerDepthFlag.w > 0.25;
  let ndcX = (in.position.x / max(f32(w), 1.0)) * 2.0 - 1.0;
  let ndcY = 1.0 - (in.position.y / max(f32(h), 1.0)) * 2.0;

  var outColor = select(skyColorAt(ndcX, ndcY), centerColor, isGeo);

  let outlineEnabled = params.outlineThresholds.z > 0.5;
  let radius = params.outlineColorAndWidth.w;
  if (outlineEnabled && (radius > 0.25)) {
    var edge = false;
    // 12 evenly spaced directions on the outline radius, plus an inner ring when radius > 1.5
    // so thick lines remain solid without hollow centers.
    let stepAngle = 0.52359878;
    for (var i = 0i; i < 12i; i = i + 1i) {
      let a = f32(i) * stepAngle;
      let ox = i32(floor(cos(a) * radius + 0.5));
      let oy = i32(floor(sin(a) * radius + 0.5));
      if (checkNeighbor(c + vec2<i32>(ox, oy), maxC, centerNormId, centerDepthFlag)) {
        edge = true;
        break;
      }
    }
    if ((!edge) && (radius > 1.5)) {
      let innerR = radius * 0.5;
      let innerStep = 0.78539816;
      for (var i = 0i; i < 8i; i = i + 1i) {
        let a = f32(i) * innerStep;
        let ox = i32(floor(cos(a) * innerR + 0.5));
        let oy = i32(floor(sin(a) * innerR + 0.5));
        if (checkNeighbor(c + vec2<i32>(ox, oy), maxC, centerNormId, centerDepthFlag)) {
          edge = true;
          break;
        }
      }
    }
    if (edge) {
      outColor = params.outlineColorAndWidth.xyz;
    }
  }

  return vec4<f32>(outColor, 1.0);
}
)wgsl"};

constexpr auto kArtifact = wgsl::Compile<kCompositeSource, wgsl::Projection::All>();
constexpr CompiledShaderView kView = kArtifact.view();

}  // namespace

const CompiledShaderView& CompositeShader() {
  return kView;
}

}  // namespace donner::engine::render3d::shaders
