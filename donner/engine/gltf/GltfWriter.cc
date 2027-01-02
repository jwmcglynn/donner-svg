#include "donner/engine/gltf/GltfWriter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/json/JsonSerializer.h"
#include "donner/base/json/JsonValue.h"
#include "donner/engine/gltf/MeshBuilder.h"

namespace donner::engine {
namespace {

using donner::json::JsonValue;

constexpr std::uint32_t kGlbMagic = 0x46546C67u;
constexpr std::uint32_t kGlbVersion = 2u;
constexpr std::uint32_t kGlbChunkJson = 0x4E4F534Au;
constexpr std::uint32_t kGlbChunkBin = 0x004E4942u;

constexpr std::int64_t kComponentUnsignedShort = 5123;
constexpr std::int64_t kComponentUnsignedInt = 5125;
constexpr std::int64_t kComponentFloat = 5126;
constexpr std::int64_t kTargetArrayBuffer = 34962;
constexpr std::int64_t kTargetElementArrayBuffer = 34963;

void AppendLe32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 8u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 16u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 24u) & 0xFFu));
}

void AppendBe32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>((value >> 24u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 16u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 8u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
}

std::uint32_t ComputeCrc32(std::span<const std::uint8_t> data) {
  std::uint32_t crc = 0xFFFFFFFFu;
  for (const std::uint8_t byte : data) {
    crc ^= byte;
    for (int bit = 0; bit < 8; ++bit) {
      const std::uint32_t mask = static_cast<std::uint32_t>(-static_cast<std::int32_t>(crc & 1u));
      crc = (crc >> 1u) ^ (0xEDB88320u & mask);
    }
  }
  return ~crc;
}

std::uint32_t ComputeAdler32(std::span<const std::uint8_t> data) {
  std::uint32_t s1 = 1u;
  std::uint32_t s2 = 0u;
  for (const std::uint8_t byte : data) {
    s1 = (s1 + byte) % 65521u;
    s2 = (s2 + s1) % 65521u;
  }
  return (s2 << 16u) | s1;
}

void AppendPngChunk(std::vector<std::uint8_t>& out, std::string_view type,
                    std::span<const std::uint8_t> payload) {
  AppendBe32(out, static_cast<std::uint32_t>(payload.size()));
  const std::size_t crcStart = out.size();
  out.insert(out.end(), type.begin(), type.end());
  out.insert(out.end(), payload.begin(), payload.end());
  const std::uint32_t crc =
      ComputeCrc32(std::span<const std::uint8_t>(out.data() + crcStart, out.size() - crcStart));
  AppendBe32(out, crc);
}

std::vector<std::uint8_t> BuildStoredZlibStream(std::span<const std::uint8_t> raw) {
  std::vector<std::uint8_t> out;
  out.push_back(0x78u);
  out.push_back(0x01u);
  constexpr std::size_t kMaxBlock = 65535u;
  std::size_t offset = 0u;
  do {
    const std::size_t chunk = std::min(kMaxBlock, raw.size() - offset);
    const bool isFinal = (offset + chunk) == raw.size();
    out.push_back(static_cast<std::uint8_t>(isFinal ? 1u : 0u));
    const auto len = static_cast<std::uint16_t>(chunk);
    const auto nlen = static_cast<std::uint16_t>(~len);
    out.push_back(static_cast<std::uint8_t>(len & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((len >> 8u) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(nlen & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((nlen >> 8u) & 0xFFu));
    out.insert(out.end(), raw.begin() + static_cast<std::ptrdiff_t>(offset),
               raw.begin() + static_cast<std::ptrdiff_t>(offset + chunk));
    offset += chunk;
  } while (offset < raw.size());
  AppendBe32(out, ComputeAdler32(raw));
  return out;
}

bool IsFinite(float v) {
  return std::isfinite(v);
}

bool IsFiniteVec2(const Vec2f& v) {
  return IsFinite(v.x) && IsFinite(v.y);
}

bool IsFiniteVec3(const Vec3f& v) {
  return IsFinite(v.x) && IsFinite(v.y) && IsFinite(v.z);
}

bool IsFiniteVec4(const Vec4f& v) {
  return IsFinite(v.x) && IsFinite(v.y) && IsFinite(v.z) && IsFinite(v.w);
}

bool IsFiniteMat4(const Mat4f& m) {
  for (const float v : m.m) {
    if (!IsFinite(v)) {
      return false;
    }
  }
  return true;
}

JsonValue MakeFloatArray(std::span<const float> values) {
  JsonValue::Array arr;
  arr.reserve(values.size());
  for (const float v : values) {
    arr.emplace_back(static_cast<double>(v));
  }
  return JsonValue(std::move(arr));
}

JsonValue MakeIntArray(std::span<const std::int32_t> values) {
  JsonValue::Array arr;
  arr.reserve(values.size());
  for (const std::int32_t v : values) {
    arr.emplace_back(static_cast<std::int64_t>(v));
  }
  return JsonValue(std::move(arr));
}

std::string DetectImageMimeType(const GltfImage& image) {
  if (!image.mimeType.empty()) {
    return image.mimeType;
  }
  if (image.encodedBytes.size() >= 2u && image.encodedBytes[0] == 0xFFu &&
      image.encodedBytes[1] == 0xD8u) {
    return "image/jpeg";
  }
  return "image/png";
}

struct GlbBuildState {
  std::vector<std::uint8_t> bin;
  JsonValue::Array bufferViews;
  JsonValue::Array accessors;

  void alignBin4() {
    while ((bin.size() & 3u) != 0u) {
      bin.push_back(0u);
    }
  }

  std::int64_t appendBufferView(std::span<const std::uint8_t> bytes, std::int64_t target = 0) {
    alignBin4();
    const std::size_t offset = bin.size();
    bin.insert(bin.end(), bytes.begin(), bytes.end());
    JsonValue view = JsonValue::MakeObject();
    view.set("buffer", JsonValue(std::int64_t{0}));
    view.set("byteOffset", JsonValue(static_cast<std::uint64_t>(offset)));
    view.set("byteLength", JsonValue(static_cast<std::uint64_t>(bytes.size())));
    if (target != 0) {
      view.set("target", JsonValue(target));
    }
    const auto index = static_cast<std::int64_t>(bufferViews.size());
    bufferViews.push_back(std::move(view));
    return index;
  }

  std::int64_t appendAccessor(std::int64_t bufferView, std::int64_t componentType,
                              std::size_t count, std::string type,
                              std::optional<JsonValue> minVal = std::nullopt,
                              std::optional<JsonValue> maxVal = std::nullopt) {
    JsonValue acc = JsonValue::MakeObject();
    acc.set("bufferView", JsonValue(bufferView));
    acc.set("componentType", JsonValue(componentType));
    acc.set("count", JsonValue(static_cast<std::uint64_t>(count)));
    acc.set("type", JsonValue(std::move(type)));
    if (minVal.has_value()) {
      acc.set("min", std::move(*minVal));
    }
    if (maxVal.has_value()) {
      acc.set("max", std::move(*maxVal));
    }
    const auto index = static_cast<std::int64_t>(accessors.size());
    accessors.push_back(std::move(acc));
    return index;
  }

  template <typename T>
  std::int64_t appendTypedView(std::span<const T> elements, std::int64_t target = 0) {
    const auto bytes = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(elements.data()), elements.size() * sizeof(T));
    return appendBufferView(bytes, target);
  }
};

std::optional<GltfError> WritePrimitivePositions(const GltfPrimitive& prim, GlbBuildState& state,
                                                 JsonValue& attributes) {
  if (prim.positions.empty()) {
    return GltfError{GltfError::Code::InvalidMesh, "Primitive has no vertex positions"};
  }
  std::array<float, 3> minP = {std::numeric_limits<float>::infinity(),
                               std::numeric_limits<float>::infinity(),
                               std::numeric_limits<float>::infinity()};
  std::array<float, 3> maxP = {-std::numeric_limits<float>::infinity(),
                               -std::numeric_limits<float>::infinity(),
                               -std::numeric_limits<float>::infinity()};
  std::vector<float> packed;
  packed.reserve(prim.positions.size() * 3u);
  for (const Vec3f& p : prim.positions) {
    if (!IsFiniteVec3(p)) {
      return GltfError{GltfError::Code::NonFiniteValue, "Non-finite vertex position"};
    }
    minP[0] = std::min(minP[0], p.x);
    minP[1] = std::min(minP[1], p.y);
    minP[2] = std::min(minP[2], p.z);
    maxP[0] = std::max(maxP[0], p.x);
    maxP[1] = std::max(maxP[1], p.y);
    maxP[2] = std::max(maxP[2], p.z);
    packed.insert(packed.end(), {p.x, p.y, p.z});
  }
  const std::int64_t bv = state.appendTypedView<float>(packed, kTargetArrayBuffer);
  const std::int64_t acc = state.appendAccessor(bv, kComponentFloat, prim.positions.size(), "VEC3",
                                                MakeFloatArray(minP), MakeFloatArray(maxP));
  attributes.set("POSITION", JsonValue(acc));
  return std::nullopt;
}

std::optional<GltfError> WritePrimitiveOptionalAttributes(const GltfPrimitive& prim,
                                                          GlbBuildState& state,
                                                          JsonValue& attributes) {
  const std::size_t n = prim.positions.size();
  if (!prim.normals.empty()) {
    if (prim.normals.size() != n) {
      return GltfError{GltfError::Code::InvalidMesh, "Normal count mismatches position count"};
    }
    std::vector<float> packed;
    packed.reserve(n * 3u);
    for (const Vec3f& v : prim.normals) {
      if (!IsFiniteVec3(v)) {
        return GltfError{GltfError::Code::NonFiniteValue, "Non-finite vertex normal"};
      }
      packed.insert(packed.end(), {v.x, v.y, v.z});
    }
    const std::int64_t bv = state.appendTypedView<float>(packed, kTargetArrayBuffer);
    attributes.set("NORMAL", JsonValue(state.appendAccessor(bv, kComponentFloat, n, "VEC3")));
  }

  if (!prim.uvs.empty()) {
    if (prim.uvs.size() != n) {
      return GltfError{GltfError::Code::InvalidMesh, "UV count mismatches position count"};
    }
    std::vector<float> packed;
    packed.reserve(n * 2u);
    for (const Vec2f& v : prim.uvs) {
      if (!IsFiniteVec2(v)) {
        return GltfError{GltfError::Code::NonFiniteValue, "Non-finite vertex UV"};
      }
      packed.insert(packed.end(), {v.x, v.y});
    }
    const std::int64_t bv = state.appendTypedView<float>(packed, kTargetArrayBuffer);
    attributes.set("TEXCOORD_0", JsonValue(state.appendAccessor(bv, kComponentFloat, n, "VEC2")));
  }
  return std::nullopt;
}

std::optional<GltfError> WriteVec4Attribute(const std::vector<Vec4f>& values,
                                            std::size_t expectedCount, std::string_view attrName,
                                            const char* errorLabel, GlbBuildState& state,
                                            JsonValue& attributes) {
  if (values.empty()) {
    return std::nullopt;
  }
  if (values.size() != expectedCount) {
    return GltfError{GltfError::Code::InvalidMesh,
                     std::string(errorLabel) + " count mismatches position count"};
  }
  std::vector<float> packed;
  packed.reserve(expectedCount * 4u);
  for (const Vec4f& v : values) {
    if (!IsFiniteVec4(v)) {
      return GltfError{GltfError::Code::NonFiniteValue,
                       std::string("Non-finite vertex ") + errorLabel};
    }
    packed.insert(packed.end(), {v.x, v.y, v.z, v.w});
  }
  const std::int64_t bv = state.appendTypedView<float>(packed, kTargetArrayBuffer);
  attributes.set(std::string(attrName),
                 JsonValue(state.appendAccessor(bv, kComponentFloat, expectedCount, "VEC4")));
  return std::nullopt;
}

std::optional<GltfError> WritePrimitiveColorAndSkinAttributes(const GltfPrimitive& prim,
                                                              GlbBuildState& state,
                                                              JsonValue& attributes) {
  const std::size_t n = prim.positions.size();
  if (auto err = WriteVec4Attribute(prim.colors, n, "COLOR_0", "color", state, attributes)) {
    return err;
  }
  if (auto err = WriteVec4Attribute(prim.weights, n, "WEIGHTS_0", "weight", state, attributes)) {
    return err;
  }
  if (!prim.joints.empty()) {
    if (prim.joints.size() != n) {
      return GltfError{GltfError::Code::InvalidMesh, "Joint count mismatches position count"};
    }
    std::vector<std::uint16_t> packed;
    packed.reserve(n * 4u);
    for (const auto& j : prim.joints) {
      packed.insert(packed.end(), j.begin(), j.end());
    }
    const std::int64_t bv = state.appendTypedView<std::uint16_t>(packed, kTargetArrayBuffer);
    attributes.set("JOINTS_0",
                   JsonValue(state.appendAccessor(bv, kComponentUnsignedShort, n, "VEC4")));
  }
  return std::nullopt;
}

std::optional<GltfError> WritePrimitiveIndices(const GltfPrimitive& prim, GlbBuildState& state,
                                               JsonValue& primObj) {
  if (prim.indices.empty()) {
    return std::nullopt;
  }
  const std::size_t vertexCount = prim.positions.size();
  for (const std::uint32_t idx : prim.indices) {
    if (idx >= vertexCount) {
      return GltfError{GltfError::Code::InvalidMesh, "Primitive index out of range"};
    }
  }
  if (vertexCount <= 65535u) {
    std::vector<std::uint16_t> narrow;
    narrow.reserve(prim.indices.size());
    for (const std::uint32_t idx : prim.indices) {
      narrow.push_back(static_cast<std::uint16_t>(idx));
    }
    const std::int64_t bv = state.appendTypedView<std::uint16_t>(narrow, kTargetElementArrayBuffer);
    primObj.set("indices", JsonValue(state.appendAccessor(bv, kComponentUnsignedShort,
                                                          narrow.size(), "SCALAR")));
  } else {
    const std::int64_t bv =
        state.appendTypedView<std::uint32_t>(prim.indices, kTargetElementArrayBuffer);
    primObj.set("indices", JsonValue(state.appendAccessor(bv, kComponentUnsignedInt,
                                                          prim.indices.size(), "SCALAR")));
  }
  return std::nullopt;
}

std::optional<GltfError> SerializeMeshes(const GltfAsset& asset, GlbBuildState& state,
                                         JsonValue& root) {
  if (asset.meshes.empty()) {
    return std::nullopt;
  }
  JsonValue::Array meshesArr;
  for (const GltfMesh& mesh : asset.meshes) {
    JsonValue meshObj = JsonValue::MakeObject();
    if (!mesh.name.empty()) {
      meshObj.set("name", JsonValue(mesh.name));
    }
    JsonValue::Array primsArr;
    for (const GltfPrimitive& prim : mesh.primitives) {
      JsonValue primObj = JsonValue::MakeObject();
      JsonValue attrs = JsonValue::MakeObject();
      if (auto err = WritePrimitivePositions(prim, state, attrs)) {
        return err;
      }
      if (auto err = WritePrimitiveOptionalAttributes(prim, state, attrs)) {
        return err;
      }
      if (auto err = WritePrimitiveColorAndSkinAttributes(prim, state, attrs)) {
        return err;
      }
      primObj.set("attributes", std::move(attrs));
      if (auto err = WritePrimitiveIndices(prim, state, primObj)) {
        return err;
      }
      if (prim.materialIndex >= 0) {
        if (static_cast<std::size_t>(prim.materialIndex) >= asset.materials.size()) {
          return GltfError{GltfError::Code::InvalidMaterial,
                           "Primitive material index out of range"};
        }
        primObj.set("material", JsonValue(static_cast<std::int64_t>(prim.materialIndex)));
      }
      primsArr.push_back(std::move(primObj));
    }
    meshObj.set("primitives", JsonValue(std::move(primsArr)));
    meshesArr.push_back(std::move(meshObj));
  }
  root.set("meshes", JsonValue(std::move(meshesArr)));
  return std::nullopt;
}

std::optional<GltfError> SerializeImages(const GltfAsset& asset, GlbBuildState& state,
                                         JsonValue& root) {
  if (asset.images.empty()) {
    return std::nullopt;
  }
  JsonValue::Array imagesArr;
  for (const GltfImage& image : asset.images) {
    std::vector<std::uint8_t> encoded;
    std::string mimeType;
    if (!image.encodedBytes.empty()) {
      encoded = image.encodedBytes;
      mimeType = DetectImageMimeType(image);
    } else if (!image.rgba.empty()) {
      auto pngResult = GltfWriter::EncodeRgbaPng(image.width, image.height, image.rgba);
      if (const auto* err = std::get_if<GltfError>(&pngResult)) {
        return *err;
      }
      encoded = std::move(std::get<std::vector<std::uint8_t>>(pngResult));
      mimeType = "image/png";
    } else {
      return GltfError{GltfError::Code::InvalidImage, "Image has neither encoded bytes nor RGBA"};
    }
    const std::int64_t bv = state.appendBufferView(encoded);
    JsonValue imgObj = JsonValue::MakeObject();
    if (!image.name.empty()) {
      imgObj.set("name", JsonValue(image.name));
    }
    imgObj.set("bufferView", JsonValue(bv));
    imgObj.set("mimeType", JsonValue(std::move(mimeType)));
    imagesArr.push_back(std::move(imgObj));
  }
  root.set("images", JsonValue(std::move(imagesArr)));
  return std::nullopt;
}

void SerializeSamplersAndTextures(const GltfAsset& asset, JsonValue& root) {
  if (!asset.samplers.empty()) {
    JsonValue::Array arr;
    for (const GltfSampler& s : asset.samplers) {
      JsonValue obj = JsonValue::MakeObject();
      if (!s.name.empty()) {
        obj.set("name", JsonValue(s.name));
      }
      if (s.magFilter != 0) {
        obj.set("magFilter", JsonValue(static_cast<std::int64_t>(s.magFilter)));
      }
      if (s.minFilter != 0) {
        obj.set("minFilter", JsonValue(static_cast<std::int64_t>(s.minFilter)));
      }
      obj.set("wrapS", JsonValue(static_cast<std::int64_t>(s.wrapS)));
      obj.set("wrapT", JsonValue(static_cast<std::int64_t>(s.wrapT)));
      arr.push_back(std::move(obj));
    }
    root.set("samplers", JsonValue(std::move(arr)));
  }

  if (!asset.textures.empty()) {
    JsonValue::Array arr;
    for (const GltfTexture& t : asset.textures) {
      JsonValue obj = JsonValue::MakeObject();
      if (!t.name.empty()) {
        obj.set("name", JsonValue(t.name));
      }
      if (t.imageIndex >= 0) {
        obj.set("source", JsonValue(static_cast<std::int64_t>(t.imageIndex)));
      }
      if (t.samplerIndex >= 0) {
        obj.set("sampler", JsonValue(static_cast<std::int64_t>(t.samplerIndex)));
      }
      arr.push_back(std::move(obj));
    }
    root.set("textures", JsonValue(std::move(arr)));
  }
}

bool IsMaterialFinite(const GltfMaterial& mat) {
  return IsFiniteVec4(mat.baseColorFactor) && IsFiniteVec3(mat.emissiveFactor) &&
         IsFinite(mat.metallicFactor) && IsFinite(mat.roughnessFactor) && IsFinite(mat.alphaCutoff);
}

JsonValue BuildMaterialJson(const GltfMaterial& mat) {
  JsonValue obj = JsonValue::MakeObject();
  if (!mat.name.empty()) {
    obj.set("name", JsonValue(mat.name));
  }
  JsonValue pbr = JsonValue::MakeObject();
  const std::array<float, 4> baseColor = {mat.baseColorFactor.x, mat.baseColorFactor.y,
                                          mat.baseColorFactor.z, mat.baseColorFactor.w};
  pbr.set("baseColorFactor", MakeFloatArray(baseColor));
  pbr.set("metallicFactor", JsonValue(static_cast<double>(mat.metallicFactor)));
  pbr.set("roughnessFactor", JsonValue(static_cast<double>(mat.roughnessFactor)));
  if (mat.baseColorTexture >= 0) {
    JsonValue texInfo = JsonValue::MakeObject();
    texInfo.set("index", JsonValue(static_cast<std::int64_t>(mat.baseColorTexture)));
    if (mat.baseColorTexCoord != 0) {
      texInfo.set("texCoord", JsonValue(static_cast<std::int64_t>(mat.baseColorTexCoord)));
    }
    pbr.set("baseColorTexture", std::move(texInfo));
  }
  obj.set("pbrMetallicRoughness", std::move(pbr));
  if (mat.emissiveFactor.x != 0.0f || mat.emissiveFactor.y != 0.0f ||
      mat.emissiveFactor.z != 0.0f) {
    const std::array<float, 3> emissive = {mat.emissiveFactor.x, mat.emissiveFactor.y,
                                           mat.emissiveFactor.z};
    obj.set("emissiveFactor", MakeFloatArray(emissive));
  }
  if (mat.alphaMode == GltfAlphaMode::Mask) {
    obj.set("alphaMode", JsonValue(std::string("MASK")));
    obj.set("alphaCutoff", JsonValue(static_cast<double>(mat.alphaCutoff)));
  } else if (mat.alphaMode == GltfAlphaMode::Blend) {
    obj.set("alphaMode", JsonValue(std::string("BLEND")));
  }
  if (mat.doubleSided) {
    obj.set("doubleSided", JsonValue(true));
  }
  return obj;
}

std::optional<GltfError> SerializeMaterials(const GltfAsset& asset, JsonValue& root) {
  if (asset.materials.empty()) {
    return std::nullopt;
  }
  JsonValue::Array arr;
  for (const GltfMaterial& mat : asset.materials) {
    if (!IsMaterialFinite(mat)) {
      return GltfError{GltfError::Code::NonFiniteValue, "Non-finite material parameter"};
    }
    arr.push_back(BuildMaterialJson(mat));
  }
  root.set("materials", JsonValue(std::move(arr)));
  return std::nullopt;
}

std::optional<GltfError> SerializeNodeTransform(const GltfNode& node, JsonValue& obj) {
  if (node.hasMatrix) {
    if (!IsFiniteMat4(node.localMatrix)) {
      return GltfError{GltfError::Code::NonFiniteValue, "Non-finite node matrix"};
    }
    obj.set("matrix", MakeFloatArray(node.localMatrix.m));
    return std::nullopt;
  }
  const Vec4f rotVec = {node.rotation.x, node.rotation.y, node.rotation.z, node.rotation.w};
  if (!IsFiniteVec3(node.translation) || !IsFiniteVec3(node.scale) || !IsFiniteVec4(rotVec)) {
    return GltfError{GltfError::Code::NonFiniteValue, "Non-finite node TRS"};
  }
  const std::array<float, 3> t = {node.translation.x, node.translation.y, node.translation.z};
  const std::array<float, 4> r = {node.rotation.x, node.rotation.y, node.rotation.z,
                                  node.rotation.w};
  const std::array<float, 3> s = {node.scale.x, node.scale.y, node.scale.z};
  obj.set("translation", MakeFloatArray(t));
  obj.set("rotation", MakeFloatArray(r));
  obj.set("scale", MakeFloatArray(s));
  return std::nullopt;
}

std::optional<GltfError> SerializeNodes(const GltfAsset& asset, JsonValue& root) {
  if (asset.nodes.empty()) {
    return std::nullopt;
  }
  JsonValue::Array arr;
  for (const GltfNode& node : asset.nodes) {
    JsonValue obj = JsonValue::MakeObject();
    if (!node.name.empty()) {
      obj.set("name", JsonValue(node.name));
    }
    if (!node.children.empty()) {
      obj.set("children", MakeIntArray(node.children));
    }
    if (node.meshIndex >= 0) {
      obj.set("mesh", JsonValue(static_cast<std::int64_t>(node.meshIndex)));
    }
    if (node.skinIndex >= 0) {
      obj.set("skin", JsonValue(static_cast<std::int64_t>(node.skinIndex)));
    }
    if (auto err = SerializeNodeTransform(node, obj)) {
      return err;
    }
    arr.push_back(std::move(obj));
  }
  root.set("nodes", JsonValue(std::move(arr)));
  return std::nullopt;
}

void SerializeScenes(const GltfAsset& asset, JsonValue& root) {
  if (asset.scenes.empty()) {
    return;
  }
  JsonValue::Array arr;
  for (const GltfScene& scene : asset.scenes) {
    JsonValue obj = JsonValue::MakeObject();
    if (!scene.name.empty()) {
      obj.set("name", JsonValue(scene.name));
    }
    if (!scene.rootNodes.empty()) {
      obj.set("nodes", MakeIntArray(scene.rootNodes));
    }
    arr.push_back(std::move(obj));
  }
  root.set("scenes", JsonValue(std::move(arr)));
  if (asset.defaultScene >= 0) {
    root.set("scene", JsonValue(static_cast<std::int64_t>(asset.defaultScene)));
  }
}

std::optional<GltfError> SerializeNodesAndScenes(const GltfAsset& asset, JsonValue& root) {
  if (auto err = SerializeNodes(asset, root)) {
    return err;
  }
  SerializeScenes(asset, root);
  return std::nullopt;
}

std::optional<GltfError> SerializeSkins(const GltfAsset& asset, GlbBuildState& state,
                                        JsonValue& root) {
  if (asset.skins.empty()) {
    return std::nullopt;
  }
  JsonValue::Array arr;
  for (const GltfSkin& skin : asset.skins) {
    JsonValue obj = JsonValue::MakeObject();
    if (!skin.name.empty()) {
      obj.set("name", JsonValue(skin.name));
    }
    if (skin.skeletonRoot >= 0) {
      obj.set("skeleton", JsonValue(static_cast<std::int64_t>(skin.skeletonRoot)));
    }
    obj.set("joints", MakeIntArray(skin.joints));
    if (!skin.inverseBindMatrices.empty()) {
      if (skin.inverseBindMatrices.size() != skin.joints.size()) {
        return GltfError{GltfError::Code::InvalidSkin,
                         "Inverse bind matrix count mismatches joints"};
      }
      std::vector<float> packed;
      packed.reserve(skin.inverseBindMatrices.size() * 16u);
      for (const Mat4f& mat : skin.inverseBindMatrices) {
        if (!IsFiniteMat4(mat)) {
          return GltfError{GltfError::Code::NonFiniteValue, "Non-finite inverse bind matrix"};
        }
        packed.insert(packed.end(), mat.m.begin(), mat.m.end());
      }
      const std::int64_t bv = state.appendTypedView<float>(packed);
      const std::int64_t acc =
          state.appendAccessor(bv, kComponentFloat, skin.inverseBindMatrices.size(), "MAT4");
      obj.set("inverseBindMatrices", JsonValue(acc));
    }
    arr.push_back(std::move(obj));
  }
  root.set("skins", JsonValue(std::move(arr)));
  return std::nullopt;
}

std::string AnimationInterpolationToString(GltfAnimationInterpolation interp) {
  switch (interp) {
    case GltfAnimationInterpolation::Linear: return "LINEAR";
    case GltfAnimationInterpolation::Step: return "STEP";
    case GltfAnimationInterpolation::CubicSpline: return "CUBICSPLINE";
  }
  return "LINEAR";
}

std::string AnimationPathToString(GltfAnimationPath path) {
  switch (path) {
    case GltfAnimationPath::Translation: return "translation";
    case GltfAnimationPath::Rotation: return "rotation";
    case GltfAnimationPath::Scale: return "scale";
    case GltfAnimationPath::Weights: return "weights";
  }
  return "translation";
}

std::string AccessorTypeForComponents(std::uint32_t components) {
  switch (components) {
    case 1u: return "SCALAR";
    case 2u: return "VEC2";
    case 3u: return "VEC3";
    case 4u: return "VEC4";
    default: return "SCALAR";
  }
}

std::optional<GltfError> SerializeAnimationSampler(const GltfAnimationSampler& sampler,
                                                   GlbBuildState& state,
                                                   JsonValue::Array& samplersArr) {
  if (sampler.inputTimes.empty() || sampler.outputComponents == 0u ||
      (sampler.outputValues.size() % sampler.outputComponents) != 0u) {
    return GltfError{GltfError::Code::InvalidAnimation, "Invalid animation sampler sizes"};
  }
  float minT = std::numeric_limits<float>::infinity();
  float maxT = -std::numeric_limits<float>::infinity();
  for (const float t : sampler.inputTimes) {
    if (!IsFinite(t)) {
      return GltfError{GltfError::Code::NonFiniteValue, "Non-finite animation timestamp"};
    }
    minT = std::min(minT, t);
    maxT = std::max(maxT, t);
  }
  for (const float v : sampler.outputValues) {
    if (!IsFinite(v)) {
      return GltfError{GltfError::Code::NonFiniteValue, "Non-finite animation output value"};
    }
  }
  const std::int64_t inBv = state.appendTypedView<float>(sampler.inputTimes);
  const std::array<float, 1> minArr = {minT};
  const std::array<float, 1> maxArr = {maxT};
  const std::int64_t inAcc =
      state.appendAccessor(inBv, kComponentFloat, sampler.inputTimes.size(), "SCALAR",
                           MakeFloatArray(minArr), MakeFloatArray(maxArr));

  const std::int64_t outBv = state.appendTypedView<float>(sampler.outputValues);
  const std::size_t outCount = sampler.outputValues.size() / sampler.outputComponents;
  const std::int64_t outAcc = state.appendAccessor(
      outBv, kComponentFloat, outCount, AccessorTypeForComponents(sampler.outputComponents));

  JsonValue sObj = JsonValue::MakeObject();
  sObj.set("input", JsonValue(inAcc));
  sObj.set("output", JsonValue(outAcc));
  sObj.set("interpolation", JsonValue(AnimationInterpolationToString(sampler.interpolation)));
  samplersArr.push_back(std::move(sObj));
  return std::nullopt;
}

std::optional<GltfError> SerializeAnimations(const GltfAsset& asset, GlbBuildState& state,
                                             JsonValue& root) {
  if (asset.animations.empty()) {
    return std::nullopt;
  }
  JsonValue::Array animsArr;
  for (const GltfAnimation& anim : asset.animations) {
    JsonValue animObj = JsonValue::MakeObject();
    if (!anim.name.empty()) {
      animObj.set("name", JsonValue(anim.name));
    }
    JsonValue::Array samplersArr;
    for (const GltfAnimationSampler& sampler : anim.samplers) {
      if (auto err = SerializeAnimationSampler(sampler, state, samplersArr)) {
        return err;
      }
    }
    JsonValue::Array channelsArr;
    for (const GltfAnimationChannel& ch : anim.channels) {
      JsonValue target = JsonValue::MakeObject();
      if (ch.targetNode >= 0) {
        target.set("node", JsonValue(static_cast<std::int64_t>(ch.targetNode)));
      }
      target.set("path", JsonValue(AnimationPathToString(ch.path)));
      JsonValue cObj = JsonValue::MakeObject();
      cObj.set("sampler", JsonValue(static_cast<std::int64_t>(ch.samplerIndex)));
      cObj.set("target", std::move(target));
      channelsArr.push_back(std::move(cObj));
    }
    animObj.set("samplers", JsonValue(std::move(samplersArr)));
    animObj.set("channels", JsonValue(std::move(channelsArr)));
    animsArr.push_back(std::move(animObj));
  }
  root.set("animations", JsonValue(std::move(animsArr)));
  return std::nullopt;
}

std::vector<std::uint8_t> AssembleGlbContainer(std::string jsonText,
                                               std::vector<std::uint8_t> bin) {
  while ((jsonText.size() & 3u) != 0u) {
    jsonText.push_back(' ');
  }
  while ((bin.size() & 3u) != 0u) {
    bin.push_back(0u);
  }
  const std::size_t totalLength =
      12u + 8u + jsonText.size() + (bin.empty() ? 0u : (8u + bin.size()));

  std::vector<std::uint8_t> glb;
  glb.reserve(totalLength);
  AppendLe32(glb, kGlbMagic);
  AppendLe32(glb, kGlbVersion);
  AppendLe32(glb, static_cast<std::uint32_t>(totalLength));

  AppendLe32(glb, static_cast<std::uint32_t>(jsonText.size()));
  AppendLe32(glb, kGlbChunkJson);
  glb.insert(glb.end(), jsonText.begin(), jsonText.end());

  if (!bin.empty()) {
    AppendLe32(glb, static_cast<std::uint32_t>(bin.size()));
    AppendLe32(glb, kGlbChunkBin);
    glb.insert(glb.end(), bin.begin(), bin.end());
  }
  return glb;
}

}  // namespace

GlbWriteResult GltfWriter::EncodeRgbaPng(std::uint32_t width, std::uint32_t height,
                                         const std::vector<std::uint8_t>& rgba) {
  if (width == 0u || height == 0u || width > 16384u || height > 16384u) {
    return GltfError{GltfError::Code::InvalidImage, "PNG dimensions out of range"};
  }
  const std::size_t expected =
      static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u;
  if (rgba.size() != expected) {
    return GltfError{GltfError::Code::InvalidImage, "PNG RGBA buffer size mismatch"};
  }

  std::vector<std::uint8_t> scanlines;
  const std::size_t rowBytes = static_cast<std::size_t>(width) * 4u;
  scanlines.reserve(static_cast<std::size_t>(height) * (rowBytes + 1u));
  for (std::uint32_t y = 0u; y < height; ++y) {
    scanlines.push_back(0u);
    const std::size_t rowOffset = static_cast<std::size_t>(y) * rowBytes;
    scanlines.insert(scanlines.end(), rgba.begin() + static_cast<std::ptrdiff_t>(rowOffset),
                     rgba.begin() + static_cast<std::ptrdiff_t>(rowOffset + rowBytes));
  }

  std::vector<std::uint8_t> ihdr;
  AppendBe32(ihdr, width);
  AppendBe32(ihdr, height);
  ihdr.insert(ihdr.end(), {8u, 6u, 0u, 0u, 0u});

  const std::vector<std::uint8_t> idat = BuildStoredZlibStream(scanlines);

  std::vector<std::uint8_t> png = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};
  AppendPngChunk(png, "IHDR", ihdr);
  AppendPngChunk(png, "IDAT", idat);
  AppendPngChunk(png, "IEND", {});
  return png;
}

GlbWriteResult GltfWriter::WriteGlb(const GltfAsset& asset) {
  GlbBuildState state;
  JsonValue root = JsonValue::MakeObject();

  JsonValue assetObj = JsonValue::MakeObject();
  assetObj.set("version", JsonValue(std::string("2.0")));
  assetObj.set("generator", JsonValue(std::string("donner-engine-gltf")));
  root.set("asset", std::move(assetObj));

  if (auto err = SerializeMeshes(asset, state, root)) {
    return *err;
  }
  if (auto err = SerializeImages(asset, state, root)) {
    return *err;
  }
  SerializeSamplersAndTextures(asset, root);
  if (auto err = SerializeMaterials(asset, root)) {
    return *err;
  }
  if (auto err = SerializeNodesAndScenes(asset, root)) {
    return *err;
  }
  if (auto err = SerializeSkins(asset, state, root)) {
    return *err;
  }
  if (auto err = SerializeAnimations(asset, state, root)) {
    return *err;
  }

  if (!state.bin.empty()) {
    JsonValue bufferObj = JsonValue::MakeObject();
    bufferObj.set("byteLength", JsonValue(static_cast<std::uint64_t>(state.bin.size())));
    JsonValue::Array buffers;
    buffers.push_back(std::move(bufferObj));
    root.set("buffers", JsonValue(std::move(buffers)));
  }
  if (!state.bufferViews.empty()) {
    root.set("bufferViews", JsonValue(std::move(state.bufferViews)));
  }
  if (!state.accessors.empty()) {
    root.set("accessors", JsonValue(std::move(state.accessors)));
  }

  const std::string jsonText = donner::json::SerializeJson(root);
  return AssembleGlbContainer(jsonText, std::move(state.bin));
}

GlbWriteResult GltfWriter::WriteMeshGlb(const GltfMesh& mesh, const GltfMaterial* material) {
  return WriteGlb(MeshBuilder::WrapAsAsset(mesh, material));
}

GlbWriteResult GltfWriter::WritePrimitiveGlb(const GltfPrimitive& primitive, std::string name,
                                             const GltfMaterial* material) {
  return WriteMeshGlb(MeshBuilder::WrapAsMesh(primitive, std::move(name)), material);
}

std::optional<GltfError> GltfWriter::WriteGlbFile(const std::filesystem::path& path,
                                                  const GltfAsset& asset) {
  auto result = WriteGlb(asset);
  if (const auto* err = std::get_if<GltfError>(&result)) {
    return *err;
  }
  const auto& bytes = std::get<std::vector<std::uint8_t>>(result);
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file.is_open()) {
    return GltfError{GltfError::Code::FileWriteFailed, "Failed to open GLB file for writing"};
  }
  file.write(reinterpret_cast<const char*>(bytes.data()),
             static_cast<std::streamsize>(bytes.size()));
  if (!file.good()) {
    return GltfError{GltfError::Code::FileWriteFailed, "Failed while writing GLB file"};
  }
  return std::nullopt;
}

}  // namespace donner::engine
