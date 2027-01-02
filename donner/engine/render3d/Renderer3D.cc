#include "donner/engine/render3d/Renderer3D.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "donner/engine/render3d/Shaders.h"
#include "donner/gpu/CommandEncoder.h"
#include "donner/gpu/GpuLimits.h"
#include "donner/gpu/shader/CompiledShader.h"

namespace donner::engine::render3d {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr uint64_t kUniformStride = gpu::kBindingOffsetAlignment;  // 256 bytes.

bool IsFiniteVec4(const Vector4f& v) {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(v.w);
}

uint32_t AlignUp(uint32_t value, uint32_t alignment) {
  return ((value + alignment - 1u) / alignment) * alignment;
}

template <typename T>
std::span<const uint8_t> AsBytes(const T& value) {
  return {reinterpret_cast<const uint8_t*>(&value), sizeof(T)};
}

template <typename T>
std::span<const uint8_t> AsBytes(const std::vector<T>& values) {
  return {reinterpret_cast<const uint8_t*>(values.data()), values.size() * sizeof(T)};
}

Render3DError FromGpuError(const gpu::GpuError& err, std::string_view context) {
  Render3DErrorCode code = Render3DErrorCode::InvalidArgument;
  if (err.type == gpu::GpuErrorType::LimitExceeded) {
    code = Render3DErrorCode::LimitExceeded;
  }
  return Render3DError{code, std::string(context) + ": " + err.message};
}

RcString NativeEntryName(const gpu::shader::CompiledShaderView& shader, gpu::ShaderSourceKind kind,
                         std::string_view wgslName) {
  for (const gpu::shader::ShaderEntryPoint& entry : shader.entryPoints) {
    if (entry.name.view() == wgslName) {
      return RcString(entry.nativeName(kind));
    }
  }
  return RcString(wgslName);
}

/// Computes the inverse-transpose of the upper 3x3 of \p m, embedded in a 4x4 matrix.
Matrix4f ComputeNormalMatrix(const Matrix4f& m) {
  Matrix4f upper = m;
  upper.at(0, 3) = 0.0f;
  upper.at(1, 3) = 0.0f;
  upper.at(2, 3) = 0.0f;
  upper.at(3, 0) = 0.0f;
  upper.at(3, 1) = 0.0f;
  upper.at(3, 2) = 0.0f;
  upper.at(3, 3) = 1.0f;
  return upper.inverse().transposed();
}

Matrix4f ComputeCardWorldFromModel(const SvgCard& card, const Camera& camera) {
  float yaw = card.yawRadians;
  if (card.faceCamera) {
    const float dx = camera.position.x - card.basePosition.x;
    const float dz = camera.position.z - card.basePosition.z;
    if (dx * dx + dz * dz > 1e-8f) {
      yaw = std::atan2(dx, dz);
    }
  }
  return Matrix4f::Translate(card.basePosition) * Matrix4f::RotateY(yaw) *
         Matrix4f::Scale({card.width, card.height, 1.0f});
}

Matrix4f ComputeDecalWorldFromModel(const SvgDecal& decal) {
  const Vector3f pos = decal.position + Vector3f{0.0f, decal.elevationOffset, 0.0f};
  return Matrix4f::Translate(pos) * Matrix4f::RotateY(decal.rotationRadians) *
         Matrix4f::Scale({decal.size.x, 1.0f, decal.size.y});
}

/// Projects the 4 corners of a unit quad transformed by \p worldFromModel into pixel space to
/// determine the resolution at which Donner should rasterize an SVG texture.
std::pair<uint32_t, uint32_t> EstimateProjectedPixelSize(const Matrix4f& viewProjFromWorld,
                                                         const Matrix4f& worldFromModel,
                                                         const std::array<Vector3f, 4>& corners,
                                                         uint32_t targetWidth,
                                                         uint32_t targetHeight, uint32_t maxDim) {
  std::array<Vector2f, 4> screenPts;
  bool anyVisible = false;
  for (size_t i = 0; i < 4; ++i) {
    const Vector3f wp = worldFromModel.transformPoint(corners[i]);
    const Vector4f clip = viewProjFromWorld * Vector4f{wp.x, wp.y, wp.z, 1.0f};
    const float w = std::max(std::abs(clip.w), 0.1f);
    if (clip.w > 0.0f) {
      anyVisible = true;
    }
    screenPts[i] = {(clip.x / w * 0.5f + 0.5f) * static_cast<float>(targetWidth),
                    (0.5f - clip.y / w * 0.5f) * static_cast<float>(targetHeight)};
  }
  if (!anyVisible) {
    return {64u, 64u};
  }
  auto dist = [](const Vector2f& a, const Vector2f& b) {
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    return std::sqrt(dx * dx + dy * dy);
  };
  const float edgeW = std::max(dist(screenPts[0], screenPts[1]), dist(screenPts[3], screenPts[2]));
  const float edgeH = std::max(dist(screenPts[0], screenPts[3]), dist(screenPts[1], screenPts[2]));
  const uint32_t clampedMax = std::min(maxDim, 1024u);
  const uint32_t wPx =
      std::clamp(AlignUp(static_cast<uint32_t>(std::ceil(edgeW)), 16u), 32u, clampedMax);
  const uint32_t hPx =
      std::clamp(AlignUp(static_cast<uint32_t>(std::ceil(edgeH)), 16u), 32u, clampedMax);
  return {wPx, hPx};
}

Expected<void, Render3DError> ValidateFrameAndScene(const Scene3D& scene,
                                                    const FrameSettings& frame,
                                                    const Render3DLimits& limits) {
  if (frame.width == 0 || frame.height == 0) {
    return MakeError(Render3DErrorCode::InvalidArgument, "frame dimensions must be nonzero");
  }
  if (frame.width > limits.maxImageDimension || frame.height > limits.maxImageDimension) {
    return MakeError(Render3DErrorCode::LimitExceeded, "frame dimensions exceed maxImageDimension");
  }
  if (frame.samplesPerAxis == 0 || frame.samplesPerAxis > limits.maxSamplesPerAxis) {
    return MakeError(Render3DErrorCode::LimitExceeded,
                     "samplesPerAxis must be in [1, maxSamplesPerAxis]");
  }
  const uint64_t ssWidth = static_cast<uint64_t>(frame.width) * frame.samplesPerAxis;
  const uint64_t ssHeight = static_cast<uint64_t>(frame.height) * frame.samplesPerAxis;
  if (ssWidth > gpu::kMaxTextureDimension || ssHeight > gpu::kMaxTextureDimension) {
    return MakeError(Render3DErrorCode::LimitExceeded,
                     "supersampled target exceeds GPU texture dimension limit");
  }
  if (ssWidth * ssHeight > limits.maxSamplesPerFrame) {
    return MakeError(Render3DErrorCode::LimitExceeded,
                     "supersampled sample count exceeds maxSamplesPerFrame");
  }
  if (scene.instances.size() > limits.maxInstances) {
    return MakeError(Render3DErrorCode::LimitExceeded, "instance count exceeds maxInstances");
  }
  if (scene.cards.size() > limits.maxCards) {
    return MakeError(Render3DErrorCode::LimitExceeded, "card count exceeds maxCards");
  }
  if (scene.decals.size() > limits.maxDecals) {
    return MakeError(Render3DErrorCode::LimitExceeded, "decal count exceeds maxDecals");
  }

  // Camera.
  const Camera& cam = scene.camera;
  if (!cam.position.isFinite() || !cam.target.isFinite() || !cam.up.isFinite()) {
    return MakeError(Render3DErrorCode::InvalidArgument, "camera vectors must be finite");
  }
  if ((cam.target - cam.position).length() < 1e-5f) {
    return MakeError(Render3DErrorCode::InvalidArgument,
                     "camera position and target must not coincide");
  }
  if (!std::isfinite(cam.nearZ) || !std::isfinite(cam.farZ) || cam.nearZ <= 0.0f ||
      cam.farZ <= cam.nearZ) {
    return MakeError(Render3DErrorCode::InvalidArgument, "camera nearZ/farZ are invalid");
  }
  if (cam.projection == Projection::Perspective) {
    if (!std::isfinite(cam.fovYDegrees) || cam.fovYDegrees <= 1.0f || cam.fovYDegrees >= 170.0f) {
      return MakeError(Render3DErrorCode::InvalidArgument,
                       "camera fovYDegrees must be in (1, 170)");
    }
  } else {
    if (!std::isfinite(cam.orthoHeight) || cam.orthoHeight <= 0.0f) {
      return MakeError(Render3DErrorCode::InvalidArgument, "camera orthoHeight must be positive");
    }
  }

  // Light.
  const ToonLight& light = scene.light;
  if (!light.direction.isFinite() || light.direction.length() < 1e-5f ||
      !light.lightColor.isFinite() || !light.shadowColor.isFinite()) {
    return MakeError(Render3DErrorCode::InvalidArgument, "light parameters are invalid");
  }
  if (light.steps != 2 && light.steps != 3) {
    return MakeError(Render3DErrorCode::InvalidArgument, "light steps must be 2 or 3");
  }
  if (light.castShadows) {
    if (light.shadowMapSize == 0 || light.shadowMapSize > limits.maxShadowMapSize ||
        light.shadowMapSize > gpu::kMaxTextureDimension) {
      return MakeError(Render3DErrorCode::LimitExceeded,
                       "shadowMapSize must be in [1, maxShadowMapSize]");
    }
  }

  // Outline.
  if (!std::isfinite(scene.outline.widthPx) || scene.outline.widthPx < 0.0f ||
      scene.outline.widthPx > limits.maxOutlineWidthPx || !scene.outline.color.isFinite() ||
      !std::isfinite(scene.outline.creaseAngleDegrees) || !std::isfinite(scene.outline.depthJump) ||
      scene.outline.depthJump < 0.0f) {
    return MakeError(Render3DErrorCode::InvalidArgument, "outline settings are invalid");
  }

  // Fog and Sky.
  if (!scene.fog.color.isFinite() || !std::isfinite(scene.fog.start) ||
      !std::isfinite(scene.fog.end) || !std::isfinite(scene.fog.maxAmount) ||
      scene.fog.maxAmount < 0.0f || scene.fog.maxAmount > 1.0f ||
      (scene.fog.enabled && scene.fog.bands == 0)) {
    return MakeError(Render3DErrorCode::InvalidArgument, "fog settings are invalid");
  }
  if (!scene.sky.horizonColor.isFinite() || !scene.sky.zenithColor.isFinite() ||
      scene.sky.bands == 0 || !std::isfinite(scene.sky.topElevation) ||
      scene.sky.topElevation <= 0.0f) {
    return MakeError(Render3DErrorCode::InvalidArgument, "sky settings are invalid");
  }

  // Instances.
  for (const MeshInstance& inst : scene.instances) {
    if (!inst.mesh) {
      return MakeError(Render3DErrorCode::InvalidArgument, "mesh instance has null mesh");
    }
    if (!inst.worldFromModel.isFinite() || !IsFiniteVec4(inst.tint)) {
      return MakeError(Render3DErrorCode::InvalidArgument,
                       "mesh instance transform or tint is not finite");
    }
  }
  for (const SvgCard& card : scene.cards) {
    if (!card.basePosition.isFinite() || !std::isfinite(card.width) ||
        !std::isfinite(card.height) || card.width <= 0.0f || card.height <= 0.0f ||
        !std::isfinite(card.yawRadians) || !IsFiniteVec4(card.tint)) {
      return MakeError(Render3DErrorCode::InvalidArgument, "SVG card has invalid parameters");
    }
    if (card.explicitWidthPx > limits.maxTextureDimension ||
        card.explicitHeightPx > limits.maxTextureDimension) {
      return MakeError(Render3DErrorCode::LimitExceeded,
                       "SVG card explicit resolution exceeds maxTextureDimension");
    }
  }
  for (const SvgDecal& decal : scene.decals) {
    if (!decal.position.isFinite() || !std::isfinite(decal.size.x) ||
        !std::isfinite(decal.size.y) || decal.size.x <= 0.0f || decal.size.y <= 0.0f ||
        !std::isfinite(decal.rotationRadians) || !std::isfinite(decal.elevationOffset) ||
        !IsFiniteVec4(decal.tint)) {
      return MakeError(Render3DErrorCode::InvalidArgument, "SVG decal has invalid parameters");
    }
    if (decal.explicitWidthPx > limits.maxTextureDimension ||
        decal.explicitHeightPx > limits.maxTextureDimension) {
      return MakeError(Render3DErrorCode::LimitExceeded,
                       "SVG decal explicit resolution exceeds maxTextureDimension");
    }
  }

  return {};
}

}  // namespace

struct Renderer3D::Impl {
  struct GpuMesh {
    std::weak_ptr<const Mesh> owner;
    gpu::Buffer vertexBuffer;
    gpu::Buffer indexBuffer;
    uint32_t indexCount = 0;
  };

  struct GpuTexture {
    std::weak_ptr<const Texture> owner;
    gpu::Texture texture;
    gpu::TextureView view;
  };

  gpu::Device* device = nullptr;
  Render3DLimits limits;
  SvgTextureCache svgCache;
  FrameStats lastStats;

  bool initialized = false;

  // Samplers and 1x1 white dummy texture.
  gpu::Sampler linearClampSampler;
  gpu::Sampler linearRepeatSampler;
  gpu::Texture whiteTexture;
  gpu::TextureView whiteTextureView;

  // Built-in unit quads for SVG cards (upright in XY, y in [0, 1]) and decals (flat in XZ).
  gpu::Buffer cardVertexBuffer;
  gpu::Buffer cardIndexBuffer;
  gpu::Buffer decalVertexBuffer;
  gpu::Buffer decalIndexBuffer;

  // Pipelines and layouts.
  gpu::BindGroupLayout shadowBindLayout;
  gpu::PipelineLayout shadowPipeLayout;
  gpu::RenderPipeline shadowPipeCullBack;
  gpu::RenderPipeline shadowPipeDoubleSided;

  gpu::BindGroupLayout geomBindLayout;
  gpu::PipelineLayout geomPipeLayout;
  gpu::RenderPipeline geomPipeCullBack;
  gpu::RenderPipeline geomPipeDoubleSided;
  gpu::RenderPipeline overlayPipe;

  gpu::BindGroupLayout compositeBindLayout;
  gpu::PipelineLayout compositePipeLayout;
  gpu::RenderPipeline compositePipe;

  gpu::BindGroupLayout resolveBindLayout;
  gpu::PipelineLayout resolvePipeLayout;
  gpu::RenderPipeline resolvePipe;

  // Offscreen render targets (resized on demand).
  uint32_t shadowSize = 0;
  gpu::Texture shadowColorTex;
  gpu::TextureView shadowColorView;
  gpu::Texture shadowDepthTex;
  gpu::TextureView shadowDepthView;

  uint32_t ssWidth = 0;
  uint32_t ssHeight = 0;
  gpu::Texture gColorTex;
  gpu::TextureView gColorView;
  gpu::Texture gNormalIdTex;
  gpu::TextureView gNormalIdView;
  gpu::Texture gDepthFlagTex;
  gpu::TextureView gDepthFlagView;
  gpu::Texture ssDepthTex;
  gpu::TextureView ssDepthView;
  gpu::Texture compositeTex;
  gpu::TextureView compositeView;

  uint32_t outWidth = 0;
  uint32_t outHeight = 0;
  gpu::Texture outputTex;
  gpu::TextureView outputView;
  gpu::Buffer readbackBuffer;
  uint32_t readbackRowBytes = 0;

  // Per-frame uniform buffers (grown on demand).
  gpu::Buffer frameUniformBuffer;
  gpu::Buffer compositeUniformBuffer;
  gpu::Buffer resolveUniformBuffer;
  gpu::Buffer shadowDrawUniformBuffer;
  uint64_t shadowDrawUniformCapacity = 0;
  gpu::Buffer mainDrawUniformBuffer;
  uint64_t mainDrawUniformCapacity = 0;

  // Cached uploaded meshes and textures.
  std::unordered_map<const Mesh*, GpuMesh> meshCache;
  std::unordered_map<const Texture*, GpuTexture> textureCache;

  Impl(gpu::Device& dev, const Render3DLimits& lim) : device(&dev), limits(lim), svgCache(lim) {}

  Expected<void, Render3DError> ensureInitialized() {
    if (initialized) {
      return {};
    }

    auto makeSampler = [&](const char* label,
                           gpu::AddressMode wrap) -> Expected<gpu::Sampler, Render3DError> {
      auto res = device->createSampler(gpu::SamplerDescriptor{label, gpu::FilterMode::Linear,
                                                              gpu::FilterMode::Linear, wrap, wrap});
      if (res.hasError()) {
        return Unexpected(FromGpuError(res.error(), "createSampler"));
      }
      return std::move(res).result();
    };
    auto sClamp = makeSampler("render3d-linear-clamp", gpu::AddressMode::ClampToEdge);
    if (!sClamp.has_value()) {
      return Unexpected(sClamp.error());
    }
    linearClampSampler = std::move(*sClamp);
    auto sRepeat = makeSampler("render3d-linear-repeat", gpu::AddressMode::Repeat);
    if (!sRepeat.has_value()) {
      return Unexpected(sRepeat.error());
    }
    linearRepeatSampler = std::move(*sRepeat);

    // 1x1 opaque white texture.
    {
      auto texRes = device->createTexture(gpu::TextureDescriptor{
          "render3d-white", gpu::Extent2d{1, 1}, gpu::TextureFormat::RGBA8Unorm,
          gpu::TextureUsage::Sampled | gpu::TextureUsage::CopyDst});
      if (texRes.hasError()) {
        return Unexpected(FromGpuError(texRes.error(), "create white texture"));
      }
      whiteTexture = std::move(texRes).result();
      auto viewRes =
          device->createTextureView(whiteTexture, gpu::TextureViewDescriptor{"white-view"});
      if (viewRes.hasError()) {
        return Unexpected(FromGpuError(viewRes.error(), "create white view"));
      }
      whiteTextureView = std::move(viewRes).result();
      std::array<uint8_t, 256> whiteRow{};
      whiteRow[0] = 255;
      whiteRow[1] = 255;
      whiteRow[2] = 255;
      whiteRow[3] = 255;
      if (gpu::Status st = device->writeTexture(
              whiteTexture, whiteRow, gpu::TexelCopyBufferLayout{0, 256, 1}, gpu::Extent2d{1, 1});
          st.hasError()) {
        return Unexpected(FromGpuError(st.error(), "upload white texture"));
      }
    }

    // Unit card quad (bottom-center at origin, standing up along +Y, facing +Z).
    {
      const std::vector<shaders::GpuVertex> cardVerts = {
          {{-0.5f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f, 0.0f}, {1, 1, 1, 1}, {0.0f, 1.0f}, {}},
          {{0.5f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f, 0.0f}, {1, 1, 1, 1}, {1.0f, 1.0f}, {}},
          {{0.5f, 1.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f, 0.0f}, {1, 1, 1, 1}, {1.0f, 0.0f}, {}},
          {{-0.5f, 1.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f, 0.0f}, {1, 1, 1, 1}, {0.0f, 0.0f}, {}},
      };
      const std::vector<uint32_t> quadIndices = {0, 1, 2, 0, 2, 3};
      auto vb = createAndWriteBuffer(
          "card-vb", gpu::BufferUsage::Vertex | gpu::BufferUsage::CopyDst, AsBytes(cardVerts));
      if (!vb.has_value()) {
        return Unexpected(vb.error());
      }
      cardVertexBuffer = std::move(*vb);
      auto ib = createAndWriteBuffer("card-ib", gpu::BufferUsage::Index | gpu::BufferUsage::CopyDst,
                                     AsBytes(quadIndices));
      if (!ib.has_value()) {
        return Unexpected(ib.error());
      }
      cardIndexBuffer = std::move(*ib);

      const std::vector<shaders::GpuVertex> decalVerts = {
          {{-0.5f, 0.0f, 0.5f, 1.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {1, 1, 1, 1}, {0.0f, 1.0f}, {}},
          {{0.5f, 0.0f, 0.5f, 1.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {1, 1, 1, 1}, {1.0f, 1.0f}, {}},
          {{0.5f, 0.0f, -0.5f, 1.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {1, 1, 1, 1}, {1.0f, 0.0f}, {}},
          {{-0.5f, 0.0f, -0.5f, 1.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {1, 1, 1, 1}, {0.0f, 0.0f}, {}},
      };
      auto dvb = createAndWriteBuffer(
          "decal-vb", gpu::BufferUsage::Vertex | gpu::BufferUsage::CopyDst, AsBytes(decalVerts));
      if (!dvb.has_value()) {
        return Unexpected(dvb.error());
      }
      decalVertexBuffer = std::move(*dvb);
      auto dib = createAndWriteBuffer(
          "decal-ib", gpu::BufferUsage::Index | gpu::BufferUsage::CopyDst, AsBytes(quadIndices));
      if (!dib.has_value()) {
        return Unexpected(dib.error());
      }
      decalIndexBuffer = std::move(*dib);
    }

    // Small fixed uniform buffers.
    {
      auto fb = device->createBuffer(
          gpu::BufferDescriptor{"frame-uniforms", kUniformStride * 2,
                                gpu::BufferUsage::Uniform | gpu::BufferUsage::CopyDst});
      if (fb.hasError()) {
        return Unexpected(FromGpuError(fb.error(), "create frame uniform buffer"));
      }
      frameUniformBuffer = std::move(fb).result();

      auto cb = device->createBuffer(
          gpu::BufferDescriptor{"composite-uniforms", kUniformStride,
                                gpu::BufferUsage::Uniform | gpu::BufferUsage::CopyDst});
      if (cb.hasError()) {
        return Unexpected(FromGpuError(cb.error(), "create composite uniform buffer"));
      }
      compositeUniformBuffer = std::move(cb).result();

      auto rb = device->createBuffer(
          gpu::BufferDescriptor{"resolve-uniforms", kUniformStride,
                                gpu::BufferUsage::Uniform | gpu::BufferUsage::CopyDst});
      if (rb.hasError()) {
        return Unexpected(FromGpuError(rb.error(), "create resolve uniform buffer"));
      }
      resolveUniformBuffer = std::move(rb).result();
    }

    // Vertex layouts.
    gpu::VertexBufferLayout shadowVbl;
    shadowVbl.strideBytes = sizeof(shaders::GpuVertex);
    shadowVbl.stepMode = gpu::VertexStepMode::Vertex;
    shadowVbl.attributes = {
        gpu::VertexAttribute{gpu::VertexFormat::Float32x4, offsetof(shaders::GpuVertex, pos), 0},
        gpu::VertexAttribute{gpu::VertexFormat::Float32x2, offsetof(shaders::GpuVertex, uv), 3},
    };

    gpu::VertexBufferLayout fullVbl;
    fullVbl.strideBytes = sizeof(shaders::GpuVertex);
    fullVbl.stepMode = gpu::VertexStepMode::Vertex;
    fullVbl.attributes = {
        gpu::VertexAttribute{gpu::VertexFormat::Float32x4, offsetof(shaders::GpuVertex, pos), 0},
        gpu::VertexAttribute{gpu::VertexFormat::Float32x4, offsetof(shaders::GpuVertex, normal), 1},
        gpu::VertexAttribute{gpu::VertexFormat::Float32x4, offsetof(shaders::GpuVertex, color), 2},
        gpu::VertexAttribute{gpu::VertexFormat::Float32x2, offsetof(shaders::GpuVertex, uv), 3},
    };

    const gpu::ShaderSourceKind shaderKind = device->shaderSourceKind();

    // 1. Shadow pipelines.
    {
      const auto& view = shaders::ShadowShader();
      auto modRes =
          device->createShaderModule(gpu::shader::MakeShaderDescriptor(view, shaderKind, "shadow"));
      if (modRes.hasError()) {
        return Unexpected(FromGpuError(modRes.error(), "shadow shader"));
      }
      const gpu::ShaderModule mod = std::move(modRes).result();

      auto bglRes = device->createBindGroupLayout(
          gpu::BindGroupLayoutDescriptor{"shadow-bgl", gpu::shader::MakeBindingLayout(view)});
      if (bglRes.hasError()) {
        return Unexpected(FromGpuError(bglRes.error(), "shadow bgl"));
      }
      shadowBindLayout = std::move(bglRes).result();

      auto plRes = device->createPipelineLayout(
          gpu::PipelineLayoutDescriptor{"shadow-pl", {shadowBindLayout}});
      if (plRes.hasError()) {
        return Unexpected(FromGpuError(plRes.error(), "shadow pl"));
      }
      shadowPipeLayout = std::move(plRes).result();

      auto makeShadowPipe =
          [&](const char* label,
              gpu::CullMode cull) -> Expected<gpu::RenderPipeline, Render3DError> {
        gpu::RenderPipelineDescriptor desc;
        desc.label = label;
        desc.layout = shadowPipeLayout;
        desc.vertex =
            gpu::VertexState{mod, NativeEntryName(view, shaderKind, "vs_main"), {shadowVbl}};
        desc.fragment = gpu::FragmentState{mod,
                                           NativeEntryName(view, shaderKind, "fs_main"),
                                           {gpu::ColorTargetState{gpu::TextureFormat::RGBA8Unorm}}};
        desc.cullMode = cull;
        desc.depthStencil = gpu::DepthStencilState{gpu::TextureFormat::Depth32Float, true,
                                                   gpu::CompareFunction::Less};
        auto res = device->createRenderPipeline(desc);
        if (res.hasError()) {
          return Unexpected(FromGpuError(res.error(), label));
        }
        return std::move(res).result();
      };
      auto pBack = makeShadowPipe("shadow-pipe-back", gpu::CullMode::Back);
      if (!pBack.has_value()) {
        return Unexpected(pBack.error());
      }
      shadowPipeCullBack = std::move(*pBack);
      auto pNone = makeShadowPipe("shadow-pipe-none", gpu::CullMode::None);
      if (!pNone.has_value()) {
        return Unexpected(pNone.error());
      }
      shadowPipeDoubleSided = std::move(*pNone);
    }

    // 2. Geometry & overlay pipelines.
    {
      const auto& view = shaders::GeometryShader();
      auto modRes = device->createShaderModule(
          gpu::shader::MakeShaderDescriptor(view, shaderKind, "geometry"));
      if (modRes.hasError()) {
        return Unexpected(FromGpuError(modRes.error(), "geometry shader"));
      }
      const gpu::ShaderModule mod = std::move(modRes).result();

      auto bglRes = device->createBindGroupLayout(
          gpu::BindGroupLayoutDescriptor{"geom-bgl", gpu::shader::MakeBindingLayout(view)});
      if (bglRes.hasError()) {
        return Unexpected(FromGpuError(bglRes.error(), "geom bgl"));
      }
      geomBindLayout = std::move(bglRes).result();

      auto plRes =
          device->createPipelineLayout(gpu::PipelineLayoutDescriptor{"geom-pl", {geomBindLayout}});
      if (plRes.hasError()) {
        return Unexpected(FromGpuError(plRes.error(), "geom pl"));
      }
      geomPipeLayout = std::move(plRes).result();

      auto makeGeomPipe = [&](const char* label,
                              gpu::CullMode cull) -> Expected<gpu::RenderPipeline, Render3DError> {
        gpu::RenderPipelineDescriptor desc;
        desc.label = label;
        desc.layout = geomPipeLayout;
        desc.vertex =
            gpu::VertexState{mod, NativeEntryName(view, shaderKind, "vs_main"), {fullVbl}};
        desc.fragment = gpu::FragmentState{mod,
                                           NativeEntryName(view, shaderKind, "fs_gbuffer"),
                                           {gpu::ColorTargetState{gpu::TextureFormat::RGBA8Unorm},
                                            gpu::ColorTargetState{gpu::TextureFormat::RGBA8Unorm},
                                            gpu::ColorTargetState{gpu::TextureFormat::RGBA8Unorm}}};
        desc.cullMode = cull;
        desc.depthStencil = gpu::DepthStencilState{gpu::TextureFormat::Depth32Float, true,
                                                   gpu::CompareFunction::Less};
        auto res = device->createRenderPipeline(desc);
        if (res.hasError()) {
          return Unexpected(FromGpuError(res.error(), label));
        }
        return std::move(res).result();
      };
      auto gBack = makeGeomPipe("geom-pipe-back", gpu::CullMode::Back);
      if (!gBack.has_value()) {
        return Unexpected(gBack.error());
      }
      geomPipeCullBack = std::move(*gBack);
      auto gNone = makeGeomPipe("geom-pipe-none", gpu::CullMode::None);
      if (!gNone.has_value()) {
        return Unexpected(gNone.error());
      }
      geomPipeDoubleSided = std::move(*gNone);

      gpu::ColorTargetState overlayTarget;
      overlayTarget.format = gpu::TextureFormat::RGBA8Unorm;
      overlayTarget.blend = gpu::BlendState{
          gpu::BlendComponent{gpu::BlendFactor::One, gpu::BlendFactor::OneMinusSrcAlpha,
                              gpu::BlendOperation::Add},
          gpu::BlendComponent{gpu::BlendFactor::One, gpu::BlendFactor::OneMinusSrcAlpha,
                              gpu::BlendOperation::Add}};
      gpu::RenderPipelineDescriptor ovDesc;
      ovDesc.label = "overlay-pipe";
      ovDesc.layout = geomPipeLayout;
      ovDesc.vertex =
          gpu::VertexState{mod, NativeEntryName(view, shaderKind, "vs_main"), {fullVbl}};
      ovDesc.fragment =
          gpu::FragmentState{mod, NativeEntryName(view, shaderKind, "fs_overlay"), {overlayTarget}};
      ovDesc.cullMode = gpu::CullMode::None;
      ovDesc.depthStencil = gpu::DepthStencilState{gpu::TextureFormat::Depth32Float, false,
                                                   gpu::CompareFunction::LessEqual};
      auto ovRes = device->createRenderPipeline(ovDesc);
      if (ovRes.hasError()) {
        return Unexpected(FromGpuError(ovRes.error(), "overlay-pipe"));
      }
      overlayPipe = std::move(ovRes).result();
    }

    // 3. Sky + outline composite pipeline.
    {
      const auto& view = shaders::CompositeShader();
      auto modRes = device->createShaderModule(
          gpu::shader::MakeShaderDescriptor(view, shaderKind, "composite"));
      if (modRes.hasError()) {
        return Unexpected(FromGpuError(modRes.error(), "composite shader"));
      }
      const gpu::ShaderModule mod = std::move(modRes).result();

      auto bglRes = device->createBindGroupLayout(
          gpu::BindGroupLayoutDescriptor{"composite-bgl", gpu::shader::MakeBindingLayout(view)});
      if (bglRes.hasError()) {
        return Unexpected(FromGpuError(bglRes.error(), "composite bgl"));
      }
      compositeBindLayout = std::move(bglRes).result();

      auto plRes = device->createPipelineLayout(
          gpu::PipelineLayoutDescriptor{"composite-pl", {compositeBindLayout}});
      if (plRes.hasError()) {
        return Unexpected(FromGpuError(plRes.error(), "composite pl"));
      }
      compositePipeLayout = std::move(plRes).result();

      gpu::RenderPipelineDescriptor desc;
      desc.label = "composite-pipe";
      desc.layout = compositePipeLayout;
      desc.vertex = gpu::VertexState{mod, NativeEntryName(view, shaderKind, "vs_main"), {}};
      desc.fragment = gpu::FragmentState{mod,
                                         NativeEntryName(view, shaderKind, "fs_main"),
                                         {gpu::ColorTargetState{gpu::TextureFormat::RGBA8Unorm}}};
      desc.cullMode = gpu::CullMode::None;
      auto res = device->createRenderPipeline(desc);
      if (res.hasError()) {
        return Unexpected(FromGpuError(res.error(), "composite-pipe"));
      }
      compositePipe = std::move(res).result();
    }

    // 4. Supersampling resolve pipeline.
    {
      const auto& view = shaders::ResolveShader();
      auto modRes = device->createShaderModule(
          gpu::shader::MakeShaderDescriptor(view, shaderKind, "resolve"));
      if (modRes.hasError()) {
        return Unexpected(FromGpuError(modRes.error(), "resolve shader"));
      }
      const gpu::ShaderModule mod = std::move(modRes).result();

      auto bglRes = device->createBindGroupLayout(
          gpu::BindGroupLayoutDescriptor{"resolve-bgl", gpu::shader::MakeBindingLayout(view)});
      if (bglRes.hasError()) {
        return Unexpected(FromGpuError(bglRes.error(), "resolve bgl"));
      }
      resolveBindLayout = std::move(bglRes).result();

      auto plRes = device->createPipelineLayout(
          gpu::PipelineLayoutDescriptor{"resolve-pl", {resolveBindLayout}});
      if (plRes.hasError()) {
        return Unexpected(FromGpuError(plRes.error(), "resolve pl"));
      }
      resolvePipeLayout = std::move(plRes).result();

      gpu::RenderPipelineDescriptor desc;
      desc.label = "resolve-pipe";
      desc.layout = resolvePipeLayout;
      desc.vertex = gpu::VertexState{mod, NativeEntryName(view, shaderKind, "vs_main"), {}};
      desc.fragment = gpu::FragmentState{mod,
                                         NativeEntryName(view, shaderKind, "fs_main"),
                                         {gpu::ColorTargetState{gpu::TextureFormat::RGBA8Unorm}}};
      desc.cullMode = gpu::CullMode::None;
      auto res = device->createRenderPipeline(desc);
      if (res.hasError()) {
        return Unexpected(FromGpuError(res.error(), "resolve-pipe"));
      }
      resolvePipe = std::move(res).result();
    }

    initialized = true;
    return {};
  }

  Expected<gpu::Buffer, Render3DError> createAndWriteBuffer(const char* label,
                                                            gpu::BufferUsage usage,
                                                            std::span<const uint8_t> bytes) {
    auto res = device->createBuffer(gpu::BufferDescriptor{label, bytes.size(), usage});
    if (res.hasError()) {
      return Unexpected(FromGpuError(res.error(), label));
    }
    gpu::Buffer buf = std::move(res).result();
    if (gpu::Status st = device->writeBuffer(buf, 0, bytes); st.hasError()) {
      return Unexpected(FromGpuError(st.error(), label));
    }
    return buf;
  }

  Expected<void, Render3DError> ensureRenderTargets(uint32_t reqShadowSize, uint32_t reqSsW,
                                                    uint32_t reqSsH, uint32_t reqOutW,
                                                    uint32_t reqOutH) {
    auto makeColorTarget = [&](const char* label, uint32_t w, uint32_t h, gpu::TextureUsage usage,
                               gpu::Texture& tex,
                               gpu::TextureView& view) -> Expected<void, Render3DError> {
      auto t = device->createTexture(gpu::TextureDescriptor{label, gpu::Extent2d{w, h},
                                                            gpu::TextureFormat::RGBA8Unorm, usage});
      if (t.hasError()) {
        return Unexpected(FromGpuError(t.error(), label));
      }
      tex = std::move(t).result();
      auto v = device->createTextureView(tex, gpu::TextureViewDescriptor{label});
      if (v.hasError()) {
        return Unexpected(FromGpuError(v.error(), label));
      }
      view = std::move(v).result();
      return {};
    };
    auto makeDepthTarget = [&](const char* label, uint32_t w, uint32_t h, gpu::Texture& tex,
                               gpu::TextureView& view) -> Expected<void, Render3DError> {
      auto t = device->createTexture(gpu::TextureDescriptor{label, gpu::Extent2d{w, h},
                                                            gpu::TextureFormat::Depth32Float,
                                                            gpu::TextureUsage::RenderAttachment});
      if (t.hasError()) {
        return Unexpected(FromGpuError(t.error(), label));
      }
      tex = std::move(t).result();
      auto v = device->createTextureView(tex, gpu::TextureViewDescriptor{label});
      if (v.hasError()) {
        return Unexpected(FromGpuError(v.error(), label));
      }
      view = std::move(v).result();
      return {};
    };

    const uint32_t actualShadow = std::max(reqShadowSize, 16u);
    if (shadowSize != actualShadow) {
      if (auto r = makeColorTarget("shadow-color", actualShadow, actualShadow,
                                   gpu::TextureUsage::RenderAttachment | gpu::TextureUsage::Sampled,
                                   shadowColorTex, shadowColorView);
          !r.has_value()) {
        return r;
      }
      if (auto r = makeDepthTarget("shadow-depth", actualShadow, actualShadow, shadowDepthTex,
                                   shadowDepthView);
          !r.has_value()) {
        return r;
      }
      shadowSize = actualShadow;
    }

    if (ssWidth != reqSsW || ssHeight != reqSsH) {
      const gpu::TextureUsage rtSampled =
          gpu::TextureUsage::RenderAttachment | gpu::TextureUsage::Sampled;
      if (auto r = makeColorTarget("g-color", reqSsW, reqSsH, rtSampled, gColorTex, gColorView);
          !r.has_value()) {
        return r;
      }
      if (auto r = makeColorTarget("g-normal-id", reqSsW, reqSsH, rtSampled, gNormalIdTex,
                                   gNormalIdView);
          !r.has_value()) {
        return r;
      }
      if (auto r = makeColorTarget("g-depth-flag", reqSsW, reqSsH, rtSampled, gDepthFlagTex,
                                   gDepthFlagView);
          !r.has_value()) {
        return r;
      }
      if (auto r = makeDepthTarget("ss-depth", reqSsW, reqSsH, ssDepthTex, ssDepthView);
          !r.has_value()) {
        return r;
      }
      if (auto r = makeColorTarget("composite-color", reqSsW, reqSsH, rtSampled, compositeTex,
                                   compositeView);
          !r.has_value()) {
        return r;
      }
      ssWidth = reqSsW;
      ssHeight = reqSsH;
    }

    if (outWidth != reqOutW || outHeight != reqOutH) {
      if (auto r = makeColorTarget("output-color", reqOutW, reqOutH,
                                   gpu::TextureUsage::RenderAttachment | gpu::TextureUsage::CopySrc,
                                   outputTex, outputView);
          !r.has_value()) {
        return r;
      }
      readbackRowBytes = AlignUp(reqOutW * 4u, gpu::kTexelRowPitchAlignment);
      const uint64_t rbBytes = static_cast<uint64_t>(readbackRowBytes) * reqOutH;
      auto rb = device->createBuffer(gpu::BufferDescriptor{
          "output-readback", rbBytes, gpu::BufferUsage::CopyDst | gpu::BufferUsage::MapRead});
      if (rb.hasError()) {
        return Unexpected(FromGpuError(rb.error(), "create readback buffer"));
      }
      readbackBuffer = std::move(rb).result();
      outWidth = reqOutW;
      outHeight = reqOutH;
    }

    return {};
  }

  Expected<void, Render3DError> ensureUniformBufferCapacity(gpu::Buffer& buf, uint64_t& capacity,
                                                            uint64_t neededBytes,
                                                            const char* label) {
    const uint64_t clamped = std::max<uint64_t>(neededBytes, kUniformStride);
    if (capacity >= clamped && buf.isValid()) {
      return {};
    }
    const uint64_t newCap = std::max(clamped, capacity * 2);
    auto res = device->createBuffer(gpu::BufferDescriptor{
        label, newCap, gpu::BufferUsage::Uniform | gpu::BufferUsage::CopyDst});
    if (res.hasError()) {
      return Unexpected(FromGpuError(res.error(), label));
    }
    buf = std::move(res).result();
    capacity = newCap;
    return {};
  }

  Expected<const GpuMesh*, Render3DError> getOrUploadMesh(const std::shared_ptr<const Mesh>& mesh) {
    const Mesh* key = mesh.get();
    if (auto it = meshCache.find(key); it != meshCache.end()) {
      if (it->second.owner.lock() == mesh) {
        return &it->second;
      }
      meshCache.erase(it);
    }

    std::vector<shaders::GpuVertex> packed;
    packed.reserve(mesh->vertices().size());
    for (const MeshVertex& v : mesh->vertices()) {
      packed.push_back(shaders::GpuVertex{
          {v.position.x, v.position.y, v.position.z, 1.0f},
          {v.normal.x, v.normal.y, v.normal.z, 0.0f},
          {v.color.x, v.color.y, v.color.z, v.color.w},
          {v.uv.x, v.uv.y},
          {0.0f, 0.0f},
      });
    }
    auto vb = createAndWriteBuffer("mesh-vb", gpu::BufferUsage::Vertex | gpu::BufferUsage::CopyDst,
                                   AsBytes(packed));
    if (!vb.has_value()) {
      return Unexpected(vb.error());
    }
    auto ib = createAndWriteBuffer("mesh-ib", gpu::BufferUsage::Index | gpu::BufferUsage::CopyDst,
                                   AsBytes(mesh->indices()));
    if (!ib.has_value()) {
      return Unexpected(ib.error());
    }

    GpuMesh entry{mesh, std::move(*vb), std::move(*ib),
                  static_cast<uint32_t>(mesh->indices().size())};
    auto [it, _] = meshCache.insert_or_assign(key, std::move(entry));
    return &it->second;
  }

  Expected<const gpu::TextureView*, Render3DError> getOrUploadTexture(
      const std::shared_ptr<const Texture>& texture) {
    if (!texture) {
      return &whiteTextureView;
    }
    const Texture* key = texture.get();
    if (auto it = textureCache.find(key); it != textureCache.end()) {
      if (it->second.owner.lock() == texture) {
        return &it->second.view;
      }
      textureCache.erase(it);
    }

    const uint32_t w = texture->width();
    const uint32_t h = texture->height();
    auto texRes = device->createTexture(
        gpu::TextureDescriptor{"scene-tex", gpu::Extent2d{w, h}, gpu::TextureFormat::RGBA8Unorm,
                               gpu::TextureUsage::Sampled | gpu::TextureUsage::CopyDst});
    if (texRes.hasError()) {
      return Unexpected(FromGpuError(texRes.error(), "create scene texture"));
    }
    gpu::Texture gpuTex = std::move(texRes).result();

    const uint32_t rowBytes = AlignUp(w * 4u, gpu::kTexelRowPitchAlignment);
    std::vector<uint8_t> staged(static_cast<size_t>(rowBytes) * h, 0);
    const std::vector<uint8_t>& src = texture->texels();
    for (uint32_t y = 0; y < h; ++y) {
      std::memcpy(staged.data() + static_cast<size_t>(y) * rowBytes,
                  src.data() + static_cast<size_t>(y) * w * 4u, static_cast<size_t>(w) * 4u);
    }
    if (gpu::Status st = device->writeTexture(
            gpuTex, staged, gpu::TexelCopyBufferLayout{0, rowBytes, h}, gpu::Extent2d{w, h});
        st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "write scene texture"));
    }
    auto viewRes = device->createTextureView(gpuTex, gpu::TextureViewDescriptor{"scene-tex-view"});
    if (viewRes.hasError()) {
      return Unexpected(FromGpuError(viewRes.error(), "create scene tex view"));
    }

    GpuTexture entry{texture, std::move(gpuTex), std::move(viewRes).result()};
    auto [it, _] = textureCache.insert_or_assign(key, std::move(entry));
    return &it->second.view;
  }

  void pruneExpiredCaches() {
    for (auto it = meshCache.begin(); it != meshCache.end();) {
      if (it->second.owner.expired()) {
        it = meshCache.erase(it);
      } else {
        ++it;
      }
    }
    for (auto it = textureCache.begin(); it != textureCache.end();) {
      if (it->second.owner.expired()) {
        it = textureCache.erase(it);
      } else {
        ++it;
      }
    }
  }
};

Renderer3D::Renderer3D(gpu::Device& device, const Render3DLimits& limits)
    : impl_(std::make_unique<Impl>(device, limits)) {}

Renderer3D::~Renderer3D() = default;
Renderer3D::Renderer3D(Renderer3D&&) noexcept = default;
Renderer3D& Renderer3D::operator=(Renderer3D&&) noexcept = default;

const FrameStats& Renderer3D::lastFrameStats() const {
  return impl_->lastStats;
}

SvgTextureCache& Renderer3D::svgCache() {
  return impl_->svgCache;
}

const SvgTextureCache& Renderer3D::svgCache() const {
  return impl_->svgCache;
}

const Render3DLimits& Renderer3D::limits() const {
  return impl_->limits;
}

Expected<RgbaImage, Render3DError> Renderer3D::render(const Scene3D& scene,
                                                      const FrameSettings& frame) {
  if (auto valid = ValidateFrameAndScene(scene, frame, impl_->limits); !valid.has_value()) {
    return Unexpected(valid.error());
  }
  if (auto init = impl_->ensureInitialized(); !init.has_value()) {
    return Unexpected(init.error());
  }

  impl_->pruneExpiredCaches();

  const uint32_t ssW = frame.width * frame.samplesPerAxis;
  const uint32_t ssH = frame.height * frame.samplesPerAxis;
  const uint32_t reqShadow = scene.light.castShadows ? scene.light.shadowMapSize : 16u;
  if (auto rt = impl_->ensureRenderTargets(reqShadow, ssW, ssH, frame.width, frame.height);
      !rt.has_value()) {
    return Unexpected(rt.error());
  }

  // Camera matrices.
  const Camera& cam = scene.camera;
  const float aspect = static_cast<float>(frame.width) / static_cast<float>(frame.height);
  const Matrix4f viewFromWorld = Matrix4f::LookAt(cam.position, cam.target, cam.up);
  Matrix4f projFromView;
  float tanHalfY = 0.0f;
  float tanHalfX = 0.0f;
  if (cam.projection == Projection::Perspective) {
    const float fovYRad = cam.fovYDegrees * (kPi / 180.0f);
    projFromView = Matrix4f::Perspective(fovYRad, aspect, cam.nearZ, cam.farZ);
    tanHalfY = std::tan(fovYRad * 0.5f);
    tanHalfX = tanHalfY * aspect;
  } else {
    const float halfH = cam.orthoHeight * 0.5f;
    const float halfW = halfH * aspect;
    projFromView = Matrix4f::Orthographic(-halfW, halfW, -halfH, halfH, cam.nearZ, cam.farZ);
  }
  const Matrix4f viewProjFromWorld = projFromView * viewFromWorld;

  // Camera world-space basis for banded sky rays.
  const Vector3f camForward = (cam.target - cam.position).normalized();
  Vector3f camRight = camForward.cross(cam.up).normalized();
  if (camRight == Vector3f{}) {
    camRight = camForward.cross(Vector3f{0, 0, 1}).normalized();
  }
  const Vector3f camUp = camRight.cross(camForward).normalized();

  // Resolve SVG cards and decals via the cache (redrawing only when SVG or needed size changes).
  struct ResolvedCard {
    const SvgCard* card = nullptr;
    Matrix4f worldFromModel;
    std::shared_ptr<const Texture> texture;
    const gpu::TextureView* texView = nullptr;
    float viewDepth = 0.0f;
  };
  std::vector<ResolvedCard> resolvedCards;
  resolvedCards.reserve(scene.cards.size());
  const std::array<Vector3f, 4> kCardCorners = {
      Vector3f{-0.5f, 0.0f, 0.0f}, Vector3f{0.5f, 0.0f, 0.0f}, Vector3f{0.5f, 1.0f, 0.0f},
      Vector3f{-0.5f, 1.0f, 0.0f}};
  for (const SvgCard& card : scene.cards) {
    const Matrix4f wfm = ComputeCardWorldFromModel(card, cam);
    uint32_t wPx = card.explicitWidthPx;
    uint32_t hPx = card.explicitHeightPx;
    if (wPx == 0 || hPx == 0) {
      auto [estW, estH] = EstimateProjectedPixelSize(viewProjFromWorld, wfm, kCardCorners, ssW, ssH,
                                                     impl_->limits.maxTextureDimension);
      if (wPx == 0) {
        wPx = estW;
      }
      if (hPx == 0) {
        hPx = estH;
      }
    }
    auto texRes = impl_->svgCache.getOrRender(card.svg, wPx, hPx);
    if (!texRes.has_value()) {
      return Unexpected(texRes.error());
    }
    auto viewRes = impl_->getOrUploadTexture(texRes.value());
    if (!viewRes.has_value()) {
      return Unexpected(viewRes.error());
    }
    const Vector3f centerWorld = card.basePosition + Vector3f{0.0f, card.height * 0.5f, 0.0f};
    const float viewDepth = -(viewFromWorld.transformPoint(centerWorld)).z;
    resolvedCards.push_back(ResolvedCard{&card, wfm, texRes.value(), viewRes.value(), viewDepth});
  }
  // Sort cards back-to-front for clean translucent edge compositing.
  std::stable_sort(
      resolvedCards.begin(), resolvedCards.end(),
      [](const ResolvedCard& a, const ResolvedCard& b) { return a.viewDepth > b.viewDepth; });

  struct ResolvedDecal {
    const SvgDecal* decal = nullptr;
    Matrix4f worldFromModel;
    std::shared_ptr<const Texture> texture;
    const gpu::TextureView* texView = nullptr;
  };
  std::vector<ResolvedDecal> resolvedDecals;
  resolvedDecals.reserve(scene.decals.size());
  const std::array<Vector3f, 4> kDecalCorners = {
      Vector3f{-0.5f, 0.0f, 0.5f}, Vector3f{0.5f, 0.0f, 0.5f}, Vector3f{0.5f, 0.0f, -0.5f},
      Vector3f{-0.5f, 0.0f, -0.5f}};
  for (const SvgDecal& decal : scene.decals) {
    const Matrix4f wfm = ComputeDecalWorldFromModel(decal);
    uint32_t wPx = decal.explicitWidthPx;
    uint32_t hPx = decal.explicitHeightPx;
    if (wPx == 0 || hPx == 0) {
      auto [estW, estH] = EstimateProjectedPixelSize(viewProjFromWorld, wfm, kDecalCorners, ssW,
                                                     ssH, impl_->limits.maxTextureDimension);
      if (wPx == 0) {
        wPx = estW;
      }
      if (hPx == 0) {
        hPx = estH;
      }
    }
    auto texRes = impl_->svgCache.getOrRender(decal.svg, wPx, hPx);
    if (!texRes.has_value()) {
      return Unexpected(texRes.error());
    }
    auto viewRes = impl_->getOrUploadTexture(texRes.value());
    if (!viewRes.has_value()) {
      return Unexpected(viewRes.error());
    }
    resolvedDecals.push_back(ResolvedDecal{&decal, wfm, texRes.value(), viewRes.value()});
  }

  // Light-space shadow matrix covering all shadow-casting bounds.
  const Vector3f lightTravel = scene.light.direction.normalized();
  const Vector3f toLight = -lightTravel;
  Matrix4f lightViewProjFromWorld = Matrix4f::Identity();
  if (scene.light.castShadows) {
    Aabb shadowBounds;
    bool hasBounds = false;
    auto expandBounds = [&](const Aabb& b) {
      if (!hasBounds) {
        shadowBounds = b;
        hasBounds = true;
      } else {
        shadowBounds.min = {std::min(shadowBounds.min.x, b.min.x),
                            std::min(shadowBounds.min.y, b.min.y),
                            std::min(shadowBounds.min.z, b.min.z)};
        shadowBounds.max = {std::max(shadowBounds.max.x, b.max.x),
                            std::max(shadowBounds.max.y, b.max.y),
                            std::max(shadowBounds.max.z, b.max.z)};
      }
    };
    for (const MeshInstance& inst : scene.instances) {
      if (inst.castShadow || inst.receiveShadow) {
        expandBounds(inst.mesh->bounds().transformed(inst.worldFromModel));
      }
    }
    for (const ResolvedCard& rc : resolvedCards) {
      if (rc.card->castShadow) {
        expandBounds(
            Aabb{{-0.5f, 0.0f, -0.05f}, {0.5f, 1.0f, 0.05f}}.transformed(rc.worldFromModel));
      }
    }
    if (!hasBounds) {
      shadowBounds = Aabb{{-10, -2, -10}, {10, 10, 10}};
    }
    const Vector3f center = (shadowBounds.min + shadowBounds.max) * 0.5f;
    const float radius = std::max((shadowBounds.max - shadowBounds.min).length() * 0.5f, 1.0f);
    const Vector3f lightUp =
        std::abs(lightTravel.y) > 0.95f ? Vector3f{0, 0, 1} : Vector3f{0, 1, 0};
    const Matrix4f lightView =
        Matrix4f::LookAt(center + toLight * (radius * 2.0f + 2.0f), center, lightUp);
    Vector3f lMin{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
                  std::numeric_limits<float>::max()};
    Vector3f lMax{-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(),
                  -std::numeric_limits<float>::max()};
    for (int i = 0; i < 8; ++i) {
      const Vector3f corner{(i & 1) ? shadowBounds.max.x : shadowBounds.min.x,
                            (i & 2) ? shadowBounds.max.y : shadowBounds.min.y,
                            (i & 4) ? shadowBounds.max.z : shadowBounds.min.z};
      const Vector3f lp = lightView.transformPoint(corner);
      lMin = {std::min(lMin.x, lp.x), std::min(lMin.y, lp.y), std::min(lMin.z, lp.z)};
      lMax = {std::max(lMax.x, lp.x), std::max(lMax.y, lp.y), std::max(lMax.z, lp.z)};
    }
    const float padXY = std::max((lMax.x - lMin.x) * 0.06f, 0.5f);
    const float nearZ = std::max(0.1f, -lMax.z - 2.0f);
    const float farZ = std::max(nearZ + 1.0f, -lMin.z + 2.0f);
    const Matrix4f lightProj = Matrix4f::Orthographic(lMin.x - padXY, lMax.x + padXY,
                                                      lMin.y - padXY, lMax.y + padXY, nearZ, farZ);
    lightViewProjFromWorld = lightProj * lightView;
  }

  // Upload meshes and textures for all instances.
  struct ResolvedInstance {
    const MeshInstance* inst = nullptr;
    const Impl::GpuMesh* gpuMesh = nullptr;
    const gpu::TextureView* texView = nullptr;
    uint32_t outlineGroupId = 0;
  };
  std::vector<ResolvedInstance> resolvedInstances;
  resolvedInstances.reserve(scene.instances.size());
  std::unordered_map<uint32_t, uint32_t> explicitGroupMap;
  uint32_t nextGroupId = 1;
  auto allocGroupId = [&](uint32_t userGroup) -> uint32_t {
    if (userGroup != 0) {
      if (auto it = explicitGroupMap.find(userGroup); it != explicitGroupMap.end()) {
        return it->second;
      }
      const uint32_t id = ((nextGroupId - 1u) % 254u) + 1u;
      ++nextGroupId;
      explicitGroupMap.emplace(userGroup, id);
      return id;
    }
    const uint32_t id = ((nextGroupId - 1u) % 254u) + 1u;
    ++nextGroupId;
    return id;
  };

  for (const MeshInstance& inst : scene.instances) {
    auto gm = impl_->getOrUploadMesh(inst.mesh);
    if (!gm.has_value()) {
      return Unexpected(gm.error());
    }
    auto tv = impl_->getOrUploadTexture(inst.texture);
    if (!tv.has_value()) {
      return Unexpected(tv.error());
    }
    const uint32_t gid = allocGroupId(inst.outlineGroup);
    resolvedInstances.push_back(ResolvedInstance{&inst, gm.value(), tv.value(), gid});
  }

  // Build shadow and main draw uniform buffers.
  const size_t shadowDrawCount = resolvedInstances.size() + resolvedCards.size();
  const size_t mainDrawCount =
      resolvedInstances.size() + resolvedDecals.size() + resolvedCards.size();
  if (auto r = impl_->ensureUniformBufferCapacity(
          impl_->shadowDrawUniformBuffer, impl_->shadowDrawUniformCapacity,
          std::max<size_t>(1, shadowDrawCount) * kUniformStride, "shadow-draw-uniforms");
      !r.has_value()) {
    return Unexpected(r.error());
  }
  if (auto r = impl_->ensureUniformBufferCapacity(
          impl_->mainDrawUniformBuffer, impl_->mainDrawUniformCapacity,
          std::max<size_t>(1, mainDrawCount) * kUniformStride, "main-draw-uniforms");
      !r.has_value()) {
    return Unexpected(r.error());
  }

  // Write FrameUniforms.
  {
    shaders::FrameUniforms fu{};
    std::memcpy(fu.viewProjFromWorld, viewProjFromWorld.m.data(), sizeof(fu.viewProjFromWorld));
    std::memcpy(fu.viewFromWorld, viewFromWorld.m.data(), sizeof(fu.viewFromWorld));
    std::memcpy(fu.lightViewProjFromWorld, lightViewProjFromWorld.m.data(),
                sizeof(fu.lightViewProjFromWorld));
    fu.cameraPosAndNear[0] = cam.position.x;
    fu.cameraPosAndNear[1] = cam.position.y;
    fu.cameraPosAndNear[2] = cam.position.z;
    fu.cameraPosAndNear[3] = cam.nearZ;
    fu.lightDirAndSteps[0] = toLight.x;
    fu.lightDirAndSteps[1] = toLight.y;
    fu.lightDirAndSteps[2] = toLight.z;
    fu.lightDirAndSteps[3] = static_cast<float>(scene.light.steps);
    fu.lightColorAndShadowBias[0] = scene.light.lightColor.x;
    fu.lightColorAndShadowBias[1] = scene.light.lightColor.y;
    fu.lightColorAndShadowBias[2] = scene.light.lightColor.z;
    fu.lightColorAndShadowBias[3] = 0.0025f;
    fu.shadowColorAndThreshold[0] = scene.light.shadowColor.x;
    fu.shadowColorAndThreshold[1] = scene.light.shadowColor.y;
    fu.shadowColorAndThreshold[2] = scene.light.shadowColor.z;
    fu.shadowColorAndThreshold[3] = scene.light.shadowThreshold;
    fu.midParams[0] = scene.light.midThreshold;
    fu.midParams[1] = scene.light.midWeight;
    fu.midParams[2] = scene.light.castShadows ? 1.0f : 0.0f;
    fu.midParams[3] = static_cast<float>(impl_->shadowSize);
    fu.rimColorAndThreshold[0] = scene.rim.color.x;
    fu.rimColorAndThreshold[1] = scene.rim.color.y;
    fu.rimColorAndThreshold[2] = scene.rim.color.z;
    fu.rimColorAndThreshold[3] = scene.rim.threshold;
    fu.rimStrengthAndFogParams[0] = scene.rim.enabled ? scene.rim.strength : 0.0f;
    fu.rimStrengthAndFogParams[1] = scene.fog.start;
    fu.rimStrengthAndFogParams[2] = scene.fog.end;
    fu.rimStrengthAndFogParams[3] = scene.fog.enabled ? static_cast<float>(scene.fog.bands) : 0.0f;
    fu.fogColorAndMax[0] = scene.fog.color.x;
    fu.fogColorAndMax[1] = scene.fog.color.y;
    fu.fogColorAndMax[2] = scene.fog.color.z;
    fu.fogColorAndMax[3] = scene.fog.maxAmount;
    fu.depthParams[0] = cam.farZ;
    fu.depthParams[1] = 0.04f;
    if (gpu::Status st = impl_->device->writeBuffer(impl_->frameUniformBuffer, 0, AsBytes(fu));
        st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "write frame uniforms"));
    }
  }

  // Write CompositeParams.
  {
    shaders::CompositeParams cp{};
    cp.camRightAndTanX[0] = camRight.x;
    cp.camRightAndTanX[1] = camRight.y;
    cp.camRightAndTanX[2] = camRight.z;
    cp.camRightAndTanX[3] = tanHalfX;
    cp.camUpAndTanY[0] = camUp.x;
    cp.camUpAndTanY[1] = camUp.y;
    cp.camUpAndTanY[2] = camUp.z;
    cp.camUpAndTanY[3] = tanHalfY;
    cp.camForwardAndOrtho[0] = camForward.x;
    cp.camForwardAndOrtho[1] = camForward.y;
    cp.camForwardAndOrtho[2] = camForward.z;
    cp.camForwardAndOrtho[3] = cam.projection == Projection::Orthographic ? 1.0f : 0.0f;
    cp.skyHorizonAndBands[0] = scene.sky.horizonColor.x;
    cp.skyHorizonAndBands[1] = scene.sky.horizonColor.y;
    cp.skyHorizonAndBands[2] = scene.sky.horizonColor.z;
    cp.skyHorizonAndBands[3] = static_cast<float>(scene.sky.bands);
    cp.skyZenithAndTopElev[0] = scene.sky.zenithColor.x;
    cp.skyZenithAndTopElev[1] = scene.sky.zenithColor.y;
    cp.skyZenithAndTopElev[2] = scene.sky.zenithColor.z;
    cp.skyZenithAndTopElev[3] = scene.sky.topElevation;
    cp.outlineColorAndWidth[0] = scene.outline.color.x;
    cp.outlineColorAndWidth[1] = scene.outline.color.y;
    cp.outlineColorAndWidth[2] = scene.outline.color.z;
    // Radius is half the full line width in supersampled pixels.
    cp.outlineColorAndWidth[3] =
        scene.outline.widthPx * 0.5f * static_cast<float>(frame.samplesPerAxis);
    cp.outlineThresholds[0] = std::cos(scene.outline.creaseAngleDegrees * (kPi / 180.0f));
    cp.outlineThresholds[1] = scene.outline.depthJump;
    cp.outlineThresholds[2] = scene.outline.enabled ? 1.0f : 0.0f;
    cp.targetSize[0] = ssW;
    cp.targetSize[1] = ssH;
    if (gpu::Status st = impl_->device->writeBuffer(impl_->compositeUniformBuffer, 0, AsBytes(cp));
        st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "write composite uniforms"));
    }
  }

  // Write ResolveParams.
  {
    shaders::ResolveParams rp{frame.samplesPerAxis, ssW, ssH, 0};
    if (gpu::Status st = impl_->device->writeBuffer(impl_->resolveUniformBuffer, 0, AsBytes(rp));
        st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "write resolve uniforms"));
    }
  }

  // Pack per-draw shadow uniforms.
  std::vector<uint8_t> shadowStaging(std::max<size_t>(1, shadowDrawCount) * kUniformStride, 0);
  size_t shadowSlot = 0;
  std::vector<size_t> instanceShadowSlots(resolvedInstances.size(), 0);
  for (size_t i = 0; i < resolvedInstances.size(); ++i) {
    const MeshInstance& inst = *resolvedInstances[i].inst;
    instanceShadowSlots[i] = shadowSlot;
    shaders::ShadowParams sp{};
    const Matrix4f lvpModel = lightViewProjFromWorld * inst.worldFromModel;
    std::memcpy(sp.lightViewProjFromModel, lvpModel.m.data(), sizeof(sp.lightViewProjFromModel));
    sp.alphaCutout = inst.alphaCutout ? 1u : 0u;
    sp.hasTexture = inst.texture ? 1u : 0u;
    std::memcpy(shadowStaging.data() + shadowSlot * kUniformStride, &sp, sizeof(sp));
    ++shadowSlot;
  }
  std::vector<size_t> cardShadowSlots(resolvedCards.size(), 0);
  for (size_t i = 0; i < resolvedCards.size(); ++i) {
    cardShadowSlots[i] = shadowSlot;
    shaders::ShadowParams sp{};
    const Matrix4f lvpModel = lightViewProjFromWorld * resolvedCards[i].worldFromModel;
    std::memcpy(sp.lightViewProjFromModel, lvpModel.m.data(), sizeof(sp.lightViewProjFromModel));
    sp.alphaCutout = 1u;
    sp.hasTexture = 1u;
    std::memcpy(shadowStaging.data() + shadowSlot * kUniformStride, &sp, sizeof(sp));
    ++shadowSlot;
  }
  if (gpu::Status st = impl_->device->writeBuffer(impl_->shadowDrawUniformBuffer, 0, shadowStaging);
      st.hasError()) {
    return Unexpected(FromGpuError(st.error(), "write shadow draw uniforms"));
  }

  // Pack per-draw main/decal/card uniforms.
  std::vector<uint8_t> mainStaging(std::max<size_t>(1, mainDrawCount) * kUniformStride, 0);
  size_t mainSlot = 0;
  auto writeDrawUniform = [&](const Matrix4f& wfm, const Vector4f& tint, uint32_t flagBits,
                              uint32_t outlineGroup) -> size_t {
    const size_t slot = mainSlot++;
    shaders::DrawUniforms du{};
    std::memcpy(du.worldFromModel, wfm.m.data(), sizeof(du.worldFromModel));
    const Matrix4f nfm = ComputeNormalMatrix(wfm);
    std::memcpy(du.normalFromModel, nfm.m.data(), sizeof(du.normalFromModel));
    du.tint[0] = tint.x;
    du.tint[1] = tint.y;
    du.tint[2] = tint.z;
    du.tint[3] = tint.w;
    du.flags[0] = flagBits;
    du.flags[1] = outlineGroup;
    std::memcpy(mainStaging.data() + slot * kUniformStride, &du, sizeof(du));
    return slot;
  };

  std::vector<size_t> instanceMainSlots(resolvedInstances.size(), 0);
  for (size_t i = 0; i < resolvedInstances.size(); ++i) {
    const MeshInstance& inst = *resolvedInstances[i].inst;
    uint32_t flags = 0;
    if (inst.texture) {
      flags |= shaders::kDrawFlagHasTexture;
    }
    if (inst.alphaCutout) {
      flags |= shaders::kDrawFlagAlphaCutout;
    }
    if (inst.lit) {
      flags |= shaders::kDrawFlagLit;
    }
    if (inst.receiveShadow) {
      flags |= shaders::kDrawFlagReceiveShadow;
    }
    if (inst.outline) {
      flags |= shaders::kDrawFlagOutline;
    }
    instanceMainSlots[i] = writeDrawUniform(inst.worldFromModel, inst.tint, flags,
                                            resolvedInstances[i].outlineGroupId);
  }
  std::vector<size_t> decalMainSlots(resolvedDecals.size(), 0);
  for (size_t i = 0; i < resolvedDecals.size(); ++i) {
    const SvgDecal& decal = *resolvedDecals[i].decal;
    uint32_t flags = shaders::kDrawFlagHasTexture;
    if (decal.lit) {
      flags |= shaders::kDrawFlagLit;
    }
    if (decal.receiveShadow) {
      flags |= shaders::kDrawFlagReceiveShadow;
    }
    decalMainSlots[i] = writeDrawUniform(resolvedDecals[i].worldFromModel, decal.tint, flags, 0);
  }
  std::vector<size_t> cardMainSlots(resolvedCards.size(), 0);
  for (size_t i = 0; i < resolvedCards.size(); ++i) {
    const SvgCard& card = *resolvedCards[i].card;
    uint32_t flags = shaders::kDrawFlagHasTexture;
    if (card.lit) {
      flags |= shaders::kDrawFlagLit;
    }
    if (card.receiveShadow) {
      flags |= shaders::kDrawFlagReceiveShadow;
    }
    cardMainSlots[i] = writeDrawUniform(resolvedCards[i].worldFromModel, card.tint, flags, 0);
  }
  if (gpu::Status st = impl_->device->writeBuffer(impl_->mainDrawUniformBuffer, 0, mainStaging);
      st.hasError()) {
    return Unexpected(FromGpuError(st.error(), "write main draw uniforms"));
  }

  // Keep transient bind groups alive through command submission.
  std::vector<gpu::BindGroup> frameBindGroups;
  frameBindGroups.reserve(shadowDrawCount + mainDrawCount + 2);

  auto encoderRes = impl_->device->createCommandEncoder();
  if (encoderRes.hasError()) {
    return Unexpected(FromGpuError(encoderRes.error(), "createCommandEncoder"));
  }
  std::unique_ptr<gpu::CommandEncoder> encoder = std::move(encoderRes).result();

  FrameStats stats;
  stats.shadowMapSize = scene.light.castShadows ? impl_->shadowSize : 0;

  // Pass 1: Flat shadow map.
  if (scene.light.castShadows) {
    gpu::RenderPassDescriptor passDesc;
    passDesc.label = "shadow-pass";
    passDesc.colorAttachments = {gpu::RenderPassColorAttachment{
        impl_->shadowColorView, gpu::LoadOp::Clear, gpu::StoreOp::Store, {1.0, 1.0, 1.0, 1.0}}};
    passDesc.depthStencilAttachment = gpu::RenderPassDepthStencilAttachment{
        impl_->shadowDepthView, gpu::LoadOp::Clear, gpu::StoreOp::Store, 1.0f};
    auto passRes = encoder->beginRenderPass(passDesc);
    if (passRes.hasError()) {
      return Unexpected(FromGpuError(passRes.error(), "begin shadow pass"));
    }
    gpu::RenderPassEncoder* pass = passRes.result();

    for (size_t i = 0; i < resolvedInstances.size(); ++i) {
      const ResolvedInstance& ri = resolvedInstances[i];
      if (!ri.inst->castShadow) {
        continue;
      }
      const gpu::Sampler& sampler = ri.inst->textureWrap == TextureWrap::Repeat
                                        ? impl_->linearRepeatSampler
                                        : impl_->linearClampSampler;
      auto bgRes = impl_->device->createBindGroup(gpu::BindGroupDescriptor{
          "shadow-bg",
          impl_->shadowBindLayout,
          {gpu::BindGroupEntry{0, gpu::BufferBinding{impl_->shadowDrawUniformBuffer,
                                                     instanceShadowSlots[i] * kUniformStride,
                                                     sizeof(shaders::ShadowParams)}},
           gpu::BindGroupEntry{1, gpu::TextureViewBinding{*ri.texView}},
           gpu::BindGroupEntry{2, gpu::SamplerBinding{sampler}}}});
      if (bgRes.hasError()) {
        return Unexpected(FromGpuError(bgRes.error(), "shadow bg"));
      }
      frameBindGroups.push_back(std::move(bgRes).result());

      if (gpu::Status st = pass->setPipeline(ri.inst->doubleSided ? impl_->shadowPipeDoubleSided
                                                                  : impl_->shadowPipeCullBack);
          st.hasError()) {
        return Unexpected(FromGpuError(st.error(), "shadow setPipeline"));
      }
      if (gpu::Status st = pass->setBindGroup(0, frameBindGroups.back()); st.hasError()) {
        return Unexpected(FromGpuError(st.error(), "shadow setBindGroup"));
      }
      if (gpu::Status st = pass->setVertexBuffer(0, ri.gpuMesh->vertexBuffer); st.hasError()) {
        return Unexpected(FromGpuError(st.error(), "shadow setVertexBuffer"));
      }
      if (gpu::Status st = pass->setIndexBuffer(ri.gpuMesh->indexBuffer, gpu::IndexFormat::Uint32);
          st.hasError()) {
        return Unexpected(FromGpuError(st.error(), "shadow setIndexBuffer"));
      }
      if (gpu::Status st = pass->drawIndexed(ri.gpuMesh->indexCount); st.hasError()) {
        return Unexpected(FromGpuError(st.error(), "shadow drawIndexed"));
      }
      stats.trianglesSubmitted += ri.gpuMesh->indexCount / 3;
    }

    // SVG cards also cast silhouette shadows onto the ground.
    for (size_t i = 0; i < resolvedCards.size(); ++i) {
      const ResolvedCard& rc = resolvedCards[i];
      if (!rc.card->castShadow) {
        continue;
      }
      auto bgRes = impl_->device->createBindGroup(gpu::BindGroupDescriptor{
          "card-shadow-bg",
          impl_->shadowBindLayout,
          {gpu::BindGroupEntry{0, gpu::BufferBinding{impl_->shadowDrawUniformBuffer,
                                                     cardShadowSlots[i] * kUniformStride,
                                                     sizeof(shaders::ShadowParams)}},
           gpu::BindGroupEntry{1, gpu::TextureViewBinding{*rc.texView}},
           gpu::BindGroupEntry{2, gpu::SamplerBinding{impl_->linearClampSampler}}}});
      if (bgRes.hasError()) {
        return Unexpected(FromGpuError(bgRes.error(), "card shadow bg"));
      }
      frameBindGroups.push_back(std::move(bgRes).result());

      if (gpu::Status st = pass->setPipeline(impl_->shadowPipeDoubleSided); st.hasError()) {
        return Unexpected(FromGpuError(st.error(), "card shadow setPipeline"));
      }
      if (gpu::Status st = pass->setBindGroup(0, frameBindGroups.back()); st.hasError()) {
        return Unexpected(FromGpuError(st.error(), "card shadow setBindGroup"));
      }
      if (gpu::Status st = pass->setVertexBuffer(0, impl_->cardVertexBuffer); st.hasError()) {
        return Unexpected(FromGpuError(st.error(), "card shadow setVertexBuffer"));
      }
      if (gpu::Status st = pass->setIndexBuffer(impl_->cardIndexBuffer, gpu::IndexFormat::Uint32);
          st.hasError()) {
        return Unexpected(FromGpuError(st.error(), "card shadow setIndexBuffer"));
      }
      if (gpu::Status st = pass->drawIndexed(6); st.hasError()) {
        return Unexpected(FromGpuError(st.error(), "card shadow drawIndexed"));
      }
      stats.trianglesSubmitted += 2;
    }

    if (gpu::Status st = pass->end(); st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "end shadow pass"));
    }
  }

  // Pass 2a: Opaque toon geometry into color + normal/id + depth/flag MRT + hardware depth.
  {
    gpu::RenderPassDescriptor passDesc;
    passDesc.label = "gbuffer-pass";
    passDesc.colorAttachments = {
        gpu::RenderPassColorAttachment{
            impl_->gColorView, gpu::LoadOp::Clear, gpu::StoreOp::Store, {0.0, 0.0, 0.0, 1.0}},
        gpu::RenderPassColorAttachment{
            impl_->gNormalIdView, gpu::LoadOp::Clear, gpu::StoreOp::Store, {0.5, 0.5, 1.0, 0.0}},
        gpu::RenderPassColorAttachment{
            impl_->gDepthFlagView, gpu::LoadOp::Clear, gpu::StoreOp::Store, {1.0, 1.0, 1.0, 0.0}},
    };
    passDesc.depthStencilAttachment = gpu::RenderPassDepthStencilAttachment{
        impl_->ssDepthView, gpu::LoadOp::Clear, gpu::StoreOp::Store, 1.0f};
    auto passRes = encoder->beginRenderPass(passDesc);
    if (passRes.hasError()) {
      return Unexpected(FromGpuError(passRes.error(), "begin gbuffer pass"));
    }
    gpu::RenderPassEncoder* pass = passRes.result();

    const gpu::TextureView& shadowSampleView =
        scene.light.castShadows ? impl_->shadowColorView : impl_->whiteTextureView;

    for (size_t i = 0; i < resolvedInstances.size(); ++i) {
      const ResolvedInstance& ri = resolvedInstances[i];
      const gpu::Sampler& sampler = ri.inst->textureWrap == TextureWrap::Repeat
                                        ? impl_->linearRepeatSampler
                                        : impl_->linearClampSampler;
      auto bgRes = impl_->device->createBindGroup(gpu::BindGroupDescriptor{
          "geom-bg",
          impl_->geomBindLayout,
          {gpu::BindGroupEntry{
               0, gpu::BufferBinding{impl_->frameUniformBuffer, 0, sizeof(shaders::FrameUniforms)}},
           gpu::BindGroupEntry{1, gpu::BufferBinding{impl_->mainDrawUniformBuffer,
                                                     instanceMainSlots[i] * kUniformStride,
                                                     sizeof(shaders::DrawUniforms)}},
           gpu::BindGroupEntry{2, gpu::TextureViewBinding{*ri.texView}},
           gpu::BindGroupEntry{3, gpu::SamplerBinding{sampler}},
           gpu::BindGroupEntry{4, gpu::TextureViewBinding{shadowSampleView}}}});
      if (bgRes.hasError()) {
        return Unexpected(FromGpuError(bgRes.error(), "geom bg"));
      }
      frameBindGroups.push_back(std::move(bgRes).result());

      if (gpu::Status st = pass->setPipeline(ri.inst->doubleSided ? impl_->geomPipeDoubleSided
                                                                  : impl_->geomPipeCullBack);
          st.hasError()) {
        return Unexpected(FromGpuError(st.error(), "geom setPipeline"));
      }
      if (gpu::Status st = pass->setBindGroup(0, frameBindGroups.back()); st.hasError()) {
        return Unexpected(FromGpuError(st.error(), "geom setBindGroup"));
      }
      if (gpu::Status st = pass->setVertexBuffer(0, ri.gpuMesh->vertexBuffer); st.hasError()) {
        return Unexpected(FromGpuError(st.error(), "geom setVertexBuffer"));
      }
      if (gpu::Status st = pass->setIndexBuffer(ri.gpuMesh->indexBuffer, gpu::IndexFormat::Uint32);
          st.hasError()) {
        return Unexpected(FromGpuError(st.error(), "geom setIndexBuffer"));
      }
      if (gpu::Status st = pass->drawIndexed(ri.gpuMesh->indexCount); st.hasError()) {
        return Unexpected(FromGpuError(st.error(), "geom drawIndexed"));
      }
      stats.trianglesSubmitted += ri.gpuMesh->indexCount / 3;
      ++stats.instancesDrawn;
    }

    if (gpu::Status st = pass->end(); st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "end gbuffer pass"));
    }
  }

  // Pass 2b: SVG decals on tiles (blended onto gColor before outlines, depth-tested against 3D
  // geometry so rocks/trees occlude decals and still draw outlines over them).
  if (!resolvedDecals.empty()) {
    gpu::RenderPassDescriptor passDesc;
    passDesc.label = "decal-pass";
    passDesc.colorAttachments = {gpu::RenderPassColorAttachment{
        impl_->gColorView, gpu::LoadOp::Load, gpu::StoreOp::Store, {0.0, 0.0, 0.0, 1.0}}};
    passDesc.depthStencilAttachment = gpu::RenderPassDepthStencilAttachment{
        impl_->ssDepthView, gpu::LoadOp::Load, gpu::StoreOp::Store, 1.0f};
    auto passRes = encoder->beginRenderPass(passDesc);
    if (passRes.hasError()) {
      return Unexpected(FromGpuError(passRes.error(), "begin decal pass"));
    }
    gpu::RenderPassEncoder* pass = passRes.result();

    const gpu::TextureView& shadowSampleView =
        scene.light.castShadows ? impl_->shadowColorView : impl_->whiteTextureView;

    if (gpu::Status st = pass->setPipeline(impl_->overlayPipe); st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "decal setPipeline"));
    }
    if (gpu::Status st = pass->setVertexBuffer(0, impl_->decalVertexBuffer); st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "decal setVertexBuffer"));
    }
    if (gpu::Status st = pass->setIndexBuffer(impl_->decalIndexBuffer, gpu::IndexFormat::Uint32);
        st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "decal setIndexBuffer"));
    }

    for (size_t i = 0; i < resolvedDecals.size(); ++i) {
      const ResolvedDecal& rd = resolvedDecals[i];
      auto bgRes = impl_->device->createBindGroup(gpu::BindGroupDescriptor{
          "decal-bg",
          impl_->geomBindLayout,
          {gpu::BindGroupEntry{
               0, gpu::BufferBinding{impl_->frameUniformBuffer, 0, sizeof(shaders::FrameUniforms)}},
           gpu::BindGroupEntry{1, gpu::BufferBinding{impl_->mainDrawUniformBuffer,
                                                     decalMainSlots[i] * kUniformStride,
                                                     sizeof(shaders::DrawUniforms)}},
           gpu::BindGroupEntry{2, gpu::TextureViewBinding{*rd.texView}},
           gpu::BindGroupEntry{3, gpu::SamplerBinding{impl_->linearClampSampler}},
           gpu::BindGroupEntry{4, gpu::TextureViewBinding{shadowSampleView}}}});
      if (bgRes.hasError()) {
        return Unexpected(FromGpuError(bgRes.error(), "decal bg"));
      }
      frameBindGroups.push_back(std::move(bgRes).result());

      if (gpu::Status st = pass->setBindGroup(0, frameBindGroups.back()); st.hasError()) {
        return Unexpected(FromGpuError(st.error(), "decal setBindGroup"));
      }
      if (gpu::Status st = pass->drawIndexed(6); st.hasError()) {
        return Unexpected(FromGpuError(st.error(), "decal drawIndexed"));
      }
      stats.trianglesSubmitted += 2;
      ++stats.decalsDrawn;
    }

    if (gpu::Status st = pass->end(); st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "end decal pass"));
    }
  }

  // Pass 3: Banded sky + screen-space silhouette and crease outlines at supersampled resolution.
  {
    auto bgRes = impl_->device->createBindGroup(gpu::BindGroupDescriptor{
        "composite-bg",
        impl_->compositeBindLayout,
        {gpu::BindGroupEntry{0, gpu::BufferBinding{impl_->compositeUniformBuffer, 0,
                                                   sizeof(shaders::CompositeParams)}},
         gpu::BindGroupEntry{1, gpu::TextureViewBinding{impl_->gColorView}},
         gpu::BindGroupEntry{2, gpu::TextureViewBinding{impl_->gNormalIdView}},
         gpu::BindGroupEntry{3, gpu::TextureViewBinding{impl_->gDepthFlagView}}}});
    if (bgRes.hasError()) {
      return Unexpected(FromGpuError(bgRes.error(), "composite bg"));
    }
    frameBindGroups.push_back(std::move(bgRes).result());

    gpu::RenderPassDescriptor passDesc;
    passDesc.label = "composite-pass";
    passDesc.colorAttachments = {gpu::RenderPassColorAttachment{
        impl_->compositeView, gpu::LoadOp::Clear, gpu::StoreOp::Store, {0.0, 0.0, 0.0, 1.0}}};
    auto passRes = encoder->beginRenderPass(passDesc);
    if (passRes.hasError()) {
      return Unexpected(FromGpuError(passRes.error(), "begin composite pass"));
    }
    gpu::RenderPassEncoder* pass = passRes.result();
    if (gpu::Status st = pass->setPipeline(impl_->compositePipe); st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "composite setPipeline"));
    }
    if (gpu::Status st = pass->setBindGroup(0, frameBindGroups.back()); st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "composite setBindGroup"));
    }
    if (gpu::Status st = pass->draw(3); st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "composite draw"));
    }
    if (gpu::Status st = pass->end(); st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "end composite pass"));
    }
    stats.trianglesSubmitted += 1;
  }

  // Pass 4: SVG cards standing in the play plane with hardware depth testing against 3D geometry.
  if (!resolvedCards.empty()) {
    gpu::RenderPassDescriptor passDesc;
    passDesc.label = "card-pass";
    passDesc.colorAttachments = {gpu::RenderPassColorAttachment{
        impl_->compositeView, gpu::LoadOp::Load, gpu::StoreOp::Store, {0.0, 0.0, 0.0, 1.0}}};
    passDesc.depthStencilAttachment = gpu::RenderPassDepthStencilAttachment{
        impl_->ssDepthView, gpu::LoadOp::Load, gpu::StoreOp::Store, 1.0f};
    auto passRes = encoder->beginRenderPass(passDesc);
    if (passRes.hasError()) {
      return Unexpected(FromGpuError(passRes.error(), "begin card pass"));
    }
    gpu::RenderPassEncoder* pass = passRes.result();

    const gpu::TextureView& shadowSampleView =
        scene.light.castShadows ? impl_->shadowColorView : impl_->whiteTextureView;

    if (gpu::Status st = pass->setPipeline(impl_->overlayPipe); st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "card setPipeline"));
    }
    if (gpu::Status st = pass->setVertexBuffer(0, impl_->cardVertexBuffer); st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "card setVertexBuffer"));
    }
    if (gpu::Status st = pass->setIndexBuffer(impl_->cardIndexBuffer, gpu::IndexFormat::Uint32);
        st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "card setIndexBuffer"));
    }

    for (size_t i = 0; i < resolvedCards.size(); ++i) {
      const ResolvedCard& rc = resolvedCards[i];
      auto bgRes = impl_->device->createBindGroup(gpu::BindGroupDescriptor{
          "card-bg",
          impl_->geomBindLayout,
          {gpu::BindGroupEntry{
               0, gpu::BufferBinding{impl_->frameUniformBuffer, 0, sizeof(shaders::FrameUniforms)}},
           gpu::BindGroupEntry{1, gpu::BufferBinding{impl_->mainDrawUniformBuffer,
                                                     cardMainSlots[i] * kUniformStride,
                                                     sizeof(shaders::DrawUniforms)}},
           gpu::BindGroupEntry{2, gpu::TextureViewBinding{*rc.texView}},
           gpu::BindGroupEntry{3, gpu::SamplerBinding{impl_->linearClampSampler}},
           gpu::BindGroupEntry{4, gpu::TextureViewBinding{shadowSampleView}}}});
      if (bgRes.hasError()) {
        return Unexpected(FromGpuError(bgRes.error(), "card bg"));
      }
      frameBindGroups.push_back(std::move(bgRes).result());

      if (gpu::Status st = pass->setBindGroup(0, frameBindGroups.back()); st.hasError()) {
        return Unexpected(FromGpuError(st.error(), "card setBindGroup"));
      }
      if (gpu::Status st = pass->drawIndexed(6); st.hasError()) {
        return Unexpected(FromGpuError(st.error(), "card drawIndexed"));
      }
      stats.trianglesSubmitted += 2;
      ++stats.cardsDrawn;
    }

    if (gpu::Status st = pass->end(); st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "end card pass"));
    }
  }

  // Pass 5: Multisample resolve to final output resolution.
  {
    auto bgRes = impl_->device->createBindGroup(gpu::BindGroupDescriptor{
        "resolve-bg",
        impl_->resolveBindLayout,
        {gpu::BindGroupEntry{
             0, gpu::BufferBinding{impl_->resolveUniformBuffer, 0, sizeof(shaders::ResolveParams)}},
         gpu::BindGroupEntry{1, gpu::TextureViewBinding{impl_->compositeView}}}});
    if (bgRes.hasError()) {
      return Unexpected(FromGpuError(bgRes.error(), "resolve bg"));
    }
    frameBindGroups.push_back(std::move(bgRes).result());

    gpu::RenderPassDescriptor passDesc;
    passDesc.label = "resolve-pass";
    passDesc.colorAttachments = {gpu::RenderPassColorAttachment{
        impl_->outputView, gpu::LoadOp::Clear, gpu::StoreOp::Store, {0.0, 0.0, 0.0, 1.0}}};
    auto passRes = encoder->beginRenderPass(passDesc);
    if (passRes.hasError()) {
      return Unexpected(FromGpuError(passRes.error(), "begin resolve pass"));
    }
    gpu::RenderPassEncoder* pass = passRes.result();
    if (gpu::Status st = pass->setPipeline(impl_->resolvePipe); st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "resolve setPipeline"));
    }
    if (gpu::Status st = pass->setBindGroup(0, frameBindGroups.back()); st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "resolve setBindGroup"));
    }
    if (gpu::Status st = pass->draw(3); st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "resolve draw"));
    }
    if (gpu::Status st = pass->end(); st.hasError()) {
      return Unexpected(FromGpuError(st.error(), "end resolve pass"));
    }
    stats.trianglesSubmitted += 1;
  }

  // Copy output texture into readback buffer.
  if (gpu::Status st = encoder->copyTextureToBuffer(
          gpu::TexelCopyTextureInfo{impl_->outputTex}, impl_->readbackBuffer,
          gpu::TexelCopyBufferLayout{0, impl_->readbackRowBytes, frame.height},
          gpu::Extent2d{frame.width, frame.height});
      st.hasError()) {
    return Unexpected(FromGpuError(st.error(), "copyTextureToBuffer"));
  }

  auto cmdRes = encoder->finish();
  if (cmdRes.hasError()) {
    return Unexpected(FromGpuError(cmdRes.error(), "encoder finish"));
  }
  auto subRes = impl_->device->submit(std::move(cmdRes).result());
  if (subRes.hasError()) {
    return Unexpected(FromGpuError(subRes.error(), "device submit"));
  }

  // Read back pixels portably through mapBufferAsync + waitForMapping.
  const uint64_t totalBytes = static_cast<uint64_t>(impl_->readbackRowBytes) * frame.height;
  auto mapRes =
      impl_->device->mapBufferAsync(impl_->readbackBuffer, gpu::MapMode::Read, 0, totalBytes);
  if (mapRes.hasError()) {
    return Unexpected(FromGpuError(mapRes.error(), "mapBufferAsync"));
  }
  gpu::BufferMapping mapping = std::move(mapRes).result();

  auto waitRes = impl_->device->waitForMapping(mapping, gpu::MapWaitParams{0.002, 30.0}, {});
  if (waitRes.hasError()) {
    (void)impl_->device->unmapBuffer(std::move(mapping));
    return Unexpected(FromGpuError(waitRes.error(), "waitForMapping"));
  }
  if (waitRes.result().outcome != gpu::MapWaitOutcome::Ready) {
    (void)impl_->device->unmapBuffer(std::move(mapping));
    return MakeError(Render3DErrorCode::IoError, "GPU readback did not complete");
  }

  auto rangeRes = impl_->device->mappedBytes(mapping);
  if (rangeRes.hasError()) {
    (void)impl_->device->unmapBuffer(std::move(mapping));
    return Unexpected(FromGpuError(rangeRes.error(), "mappedRange"));
  }
  const std::span<const uint8_t> mapped = rangeRes.result();

  RgbaImage out;
  out.width = frame.width;
  out.height = frame.height;
  out.pixels.resize(static_cast<size_t>(frame.width) * frame.height * 4u);
  for (uint32_t y = 0; y < frame.height; ++y) {
    std::memcpy(out.pixels.data() + static_cast<size_t>(y) * frame.width * 4u,
                mapped.data() + static_cast<size_t>(y) * impl_->readbackRowBytes,
                static_cast<size_t>(frame.width) * 4u);
  }
  if (gpu::Status st = impl_->device->unmapBuffer(std::move(mapping)); st.hasError()) {
    return Unexpected(FromGpuError(st.error(), "unmapBuffer"));
  }

  impl_->lastStats = stats;
  return out;
}

}  // namespace donner::engine::render3d
