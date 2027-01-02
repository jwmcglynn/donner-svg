#include "donner/engine/render3d/Shaders.h"
#include "donner/gpu/shader/wgsl/Compiler.h"

namespace donner::engine::render3d::shaders {
namespace {

using donner::gpu::shader::CompiledShaderView;
namespace wgsl = donner::gpu::shader::wgsl;

inline constexpr wgsl::SourceText kResolveSource{R"wgsl(
struct ResolveParams {
  samplesPerAxis: u32,
  ssWidth: u32,
  ssHeight: u32,
  pad0: u32,
}

@group(0) @binding(0) var<uniform> params: ResolveParams;
@group(0) @binding(1) var srcTex: texture_2d<f32>;

struct VsOut {
  @builtin(position) position: vec4<f32>,
}

@vertex
fn vs_main(@builtin(vertex_index) vid: u32) -> VsOut {
  let x = select(-1.0, 3.0, vid == 1u);
  let y = select(-1.0, 3.0, vid == 2u);
  return VsOut(vec4<f32>(x, y, 0.0, 1.0));
}

@fragment
fn fs_main(in: VsOut) -> @location(0) vec4<f32> {
  let s = max(i32(params.samplesPerAxis), 1i);
  let baseX = i32(floor(in.position.x)) * s;
  let baseY = i32(floor(in.position.y)) * s;
  let maxX = max(i32(params.ssWidth) - 1i, 0i);
  let maxY = max(i32(params.ssHeight) - 1i, 0i);

  var acc = vec3<f32>(0.0, 0.0, 0.0);
  for (var dy = 0i; dy < s; dy = dy + 1i) {
    for (var dx = 0i; dx < s; dx = dx + 1i) {
      let cx = clamp(baseX + dx, 0i, maxX);
      let cy = clamp(baseY + dy, 0i, maxY);
      acc = acc + textureLoad(srcTex, vec2<i32>(cx, cy), 0i).xyz;
    }
  }
  let invCount = 1.0 / f32(s * s);
  return vec4<f32>(acc * invCount, 1.0);
}
)wgsl"};

constexpr auto kArtifact = wgsl::Compile<kResolveSource, wgsl::Projection::All>();
constexpr CompiledShaderView kView = kArtifact.view();

}  // namespace

const CompiledShaderView& ResolveShader() {
  return kView;
}

}  // namespace donner::engine::render3d::shaders
