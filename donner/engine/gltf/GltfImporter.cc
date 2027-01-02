#include "donner/engine/gltf/GltfImporter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/json/JsonParser.h"
#include "donner/base/json/JsonValue.h"
#include "donner/engine/gltf/GltfAccessor.h"
#include "donner/engine/gltf/GltfImageDecode.h"
#include "donner/engine/gltf/GltfUri.h"
#include "donner/engine/gltf/MeshBuilder.h"

namespace donner::engine {
namespace {

using donner::json::JsonValue;

constexpr std::uint32_t kGlbMagic = 0x46546C67u;
constexpr std::uint32_t kGlbVersion = 2u;
constexpr std::uint32_t kGlbChunkJson = 0x4E4F534Au;
constexpr std::uint32_t kGlbChunkBin = 0x004E4942u;

constexpr std::uint32_t kModeTriangles = 4u;
constexpr std::uint32_t kModeTriangleStrip = 5u;
constexpr std::uint32_t kModeTriangleFan = 6u;

std::uint32_t ReadLe32(std::span<const std::uint8_t> bytes, std::size_t offset) {
  return static_cast<std::uint32_t>(bytes[offset]) |
         (static_cast<std::uint32_t>(bytes[offset + 1u]) << 8u) |
         (static_cast<std::uint32_t>(bytes[offset + 2u]) << 16u) |
         (static_cast<std::uint32_t>(bytes[offset + 3u]) << 24u);
}

std::string ReadOptionalName(const JsonValue& obj) {
  const JsonValue* val = obj.find("name");
  if (val != nullptr && val->isString()) {
    return *val->asString();
  }
  return {};
}

std::optional<std::size_t> ReadIndexField(const JsonValue& obj, std::string_view key,
                                          std::size_t upperBound) {
  const JsonValue* val = obj.find(key);
  if (val == nullptr) {
    return std::nullopt;
  }
  const auto idxOpt = val->toUInt64();
  if (!idxOpt.has_value() || *idxOpt >= upperBound) {
    return std::nullopt;
  }
  return static_cast<std::size_t>(*idxOpt);
}

std::optional<float> ReadFiniteFloatField(const JsonValue& obj, std::string_view key,
                                          bool& present) {
  const JsonValue* val = obj.find(key);
  if (val == nullptr) {
    present = false;
    return std::nullopt;
  }
  present = true;
  const auto d = val->toDouble();
  if (!d.has_value() || !std::isfinite(*d)) {
    return std::nullopt;
  }
  const float f = static_cast<float>(*d);
  return std::isfinite(f) ? std::optional<float>(f) : std::nullopt;
}

template <std::size_t N>
bool ReadFiniteFloatArray(const JsonValue& val, std::array<float, N>& out) {
  const JsonValue::Array* arr = val.asArray();
  if (arr == nullptr || arr->size() != N) {
    return false;
  }
  for (std::size_t i = 0u; i < N; ++i) {
    const auto d = (*arr)[i].toDouble();
    if (!d.has_value() || !std::isfinite(*d)) {
      return false;
    }
    const float f = static_cast<float>(*d);
    if (!std::isfinite(f)) {
      return false;
    }
    out[i] = f;
  }
  return true;
}

std::optional<GltfError> ProcessGlbChunk(std::uint32_t chunkType,
                                         std::span<const std::uint8_t> payload,
                                         const GltfLimits& limits, bool& seenJson, bool& seenBin,
                                         std::string_view& outJson,
                                         std::optional<std::span<const std::uint8_t>>& outBin) {
  if (!seenJson) {
    if (chunkType != kGlbChunkJson) {
      return GltfError{GltfError::Code::InvalidGlbHeader, "First GLB chunk must be JSON"};
    }
    if (payload.size() > limits.maxJsonBytes) {
      return GltfError{GltfError::Code::LimitExceeded, "GLB JSON chunk exceeds maxJsonBytes"};
    }
    outJson = std::string_view(reinterpret_cast<const char*>(payload.data()), payload.size());
    seenJson = true;
    return std::nullopt;
  }
  if (chunkType == kGlbChunkJson) {
    return GltfError{GltfError::Code::InvalidGlbHeader, "Duplicate GLB JSON chunk"};
  }
  if (chunkType == kGlbChunkBin) {
    if (seenBin) {
      return GltfError{GltfError::Code::InvalidGlbHeader, "Duplicate GLB BIN chunk"};
    }
    outBin = payload;
    seenBin = true;
  }
  return std::nullopt;
}

std::optional<GltfError> UnpackGlbContainer(std::span<const std::uint8_t> bytes,
                                            const GltfLimits& limits, std::string_view& outJson,
                                            std::optional<std::span<const std::uint8_t>>& outBin) {
  if (bytes.size() < 12u || (bytes.size() & 3u) != 0u) {
    return GltfError{GltfError::Code::InvalidGlbHeader, "Truncated or unaligned GLB header"};
  }
  if (ReadLe32(bytes, 4u) != kGlbVersion) {
    return GltfError{GltfError::Code::UnsupportedVersion, "Only GLB version 2 is supported", 4u};
  }
  if (ReadLe32(bytes, 8u) != bytes.size()) {
    return GltfError{GltfError::Code::InvalidGlbHeader, "GLB length does not match input size", 8u};
  }

  std::size_t cursor = 12u;
  bool seenJson = false;
  bool seenBin = false;
  while (cursor < bytes.size()) {
    if (bytes.size() - cursor < 8u) {
      return GltfError{GltfError::Code::InvalidGlbHeader, "Truncated GLB chunk header", cursor};
    }
    const std::uint32_t chunkLen = ReadLe32(bytes, cursor);
    const std::uint32_t chunkType = ReadLe32(bytes, cursor + 4u);
    cursor += 8u;
    if ((chunkLen & 3u) != 0u || chunkLen > bytes.size() - cursor) {
      return GltfError{GltfError::Code::InvalidGlbHeader, "Invalid GLB chunk length", cursor - 8u};
    }
    const auto payload = bytes.subspan(cursor, chunkLen);
    cursor += chunkLen;
    if (auto err =
            ProcessGlbChunk(chunkType, payload, limits, seenJson, seenBin, outJson, outBin)) {
      return err;
    }
  }
  return seenJson ? std::nullopt
                  : std::optional<GltfError>(
                        GltfError{GltfError::Code::InvalidGlbHeader, "GLB missing JSON chunk"});
}

std::optional<GltfError> ValidateAssetVersion(const JsonValue& assetObj) {
  const JsonValue* verVal = assetObj.find("version");
  const std::string* verStr = (verVal != nullptr) ? verVal->asString() : nullptr;
  if (verStr == nullptr || verStr->size() < 3u || (*verStr)[0] != '2' || (*verStr)[1] != '.') {
    return GltfError{GltfError::Code::UnsupportedVersion, "glTF asset.version must be 2.x"};
  }
  if (const JsonValue* minVerVal = assetObj.find("minVersion")) {
    const std::string* minStr = minVerVal->asString();
    if (minStr == nullptr || *minStr != "2.0") {
      return GltfError{GltfError::Code::UnsupportedVersion, "Unsupported glTF asset.minVersion"};
    }
  }
  return std::nullopt;
}

std::optional<GltfError> ValidateRootMetadata(const JsonValue& root) {
  if (!root.isObject()) {
    return GltfError{GltfError::Code::InvalidSchema, "glTF root must be a JSON object"};
  }
  const JsonValue* assetVal = root.find("asset");
  if (assetVal == nullptr || !assetVal->isObject()) {
    return GltfError{GltfError::Code::InvalidSchema, "glTF missing required asset object"};
  }
  if (auto err = ValidateAssetVersion(*assetVal)) {
    return err;
  }
  if (const JsonValue* reqExt = root.find("extensionsRequired")) {
    const JsonValue::Array* arr = reqExt->asArray();
    if (arr == nullptr) {
      return GltfError{GltfError::Code::InvalidSchema, "extensionsRequired must be an array"};
    }
    if (!arr->empty()) {
      return GltfError{GltfError::Code::UnsupportedExtension,
                       "Unsupported required glTF extension"};
    }
  }
  return std::nullopt;
}

std::optional<GltfError> ParseOneImage(const JsonValue& imgObj,
                                       const details::GltfBinaryState& binary,
                                       const GltfLoadOptions& options,
                                       std::size_t& totalDecodedBytes, GltfImage& outImage) {
  if (!imgObj.isObject()) {
    return GltfError{GltfError::Code::InvalidImage, "Image entry must be an object"};
  }
  outImage.name = ReadOptionalName(imgObj);
  std::string declaredMime;
  if (const JsonValue* mimeVal = imgObj.find("mimeType")) {
    const std::string* s = mimeVal->asString();
    if (s == nullptr) {
      return GltfError{GltfError::Code::InvalidImage, "Image mimeType must be a string"};
    }
    declaredMime = *s;
  }

  const JsonValue* bvVal = imgObj.find("bufferView");
  const JsonValue* uriVal = imgObj.find("uri");
  if ((bvVal != nullptr) == (uriVal != nullptr)) {
    return GltfError{GltfError::Code::InvalidImage,
                     "Image must specify exactly one of bufferView or uri"};
  }
  if (bvVal != nullptr) {
    const auto bvIdx = ReadIndexField(imgObj, "bufferView", binary.bufferViews.size());
    if (!bvIdx.has_value()) {
      return GltfError{GltfError::Code::InvalidImage, "Image bufferView index out of range"};
    }
    const auto span = details::GetBufferViewSpan(binary, *bvIdx);
    return details::DecodeGltfImageBytes(*span, declaredMime, options, totalDecodedBytes, outImage);
  }
  const std::string* uriStr = uriVal->asString();
  if (uriStr == nullptr) {
    return GltfError{GltfError::Code::InvalidImage, "Image uri must be a string"};
  }
  auto loaded = details::LoadGltfUriBytes(*uriStr, options, options.limits.maxBufferBytes);
  if (const auto* err = std::get_if<GltfError>(&loaded)) {
    return *err;
  }
  return details::DecodeGltfImageBytes(std::get<std::vector<std::uint8_t>>(loaded), declaredMime,
                                       options, totalDecodedBytes, outImage);
}

std::optional<GltfError> ParseImages(const JsonValue& root, const details::GltfBinaryState& binary,
                                     const GltfLoadOptions& options, GltfAsset& asset) {
  const JsonValue* imagesVal = root.find("images");
  if (imagesVal == nullptr) {
    return std::nullopt;
  }
  const JsonValue::Array* arr = imagesVal->asArray();
  if (arr == nullptr) {
    return GltfError{GltfError::Code::InvalidImage, "images must be an array"};
  }
  if (arr->size() > options.limits.maxImages) {
    return GltfError{GltfError::Code::LimitExceeded, "Image count exceeds maxImages"};
  }
  asset.images.reserve(arr->size());
  std::size_t totalDecodedBytes = 0u;
  for (const JsonValue& item : *arr) {
    GltfImage image;
    if (auto err = ParseOneImage(item, binary, options, totalDecodedBytes, image)) {
      return err;
    }
    asset.images.push_back(std::move(image));
  }
  return std::nullopt;
}

std::int32_t ReadOptionalInt32(const JsonValue& obj, std::string_view key, std::int32_t fallback) {
  const JsonValue* val = obj.find(key);
  if (val == nullptr) {
    return fallback;
  }
  const auto n = val->toInt64();
  return n.has_value() ? static_cast<std::int32_t>(*n) : fallback;
}

std::optional<GltfError> ParseSamplers(const JsonValue& root, const GltfLimits& limits,
                                       GltfAsset& asset) {
  const JsonValue* samplersVal = root.find("samplers");
  if (samplersVal == nullptr) {
    return std::nullopt;
  }
  const JsonValue::Array* arr = samplersVal->asArray();
  if (arr == nullptr) {
    return GltfError{GltfError::Code::InvalidSchema, "samplers must be an array"};
  }
  if (arr->size() > limits.maxSamplers) {
    return GltfError{GltfError::Code::LimitExceeded, "Sampler count exceeds maxSamplers"};
  }
  asset.samplers.reserve(arr->size());
  for (const JsonValue& item : *arr) {
    if (!item.isObject()) {
      return GltfError{GltfError::Code::InvalidSchema, "Sampler entry must be an object"};
    }
    GltfSampler s;
    s.name = ReadOptionalName(item);
    s.magFilter = ReadOptionalInt32(item, "magFilter", 0);
    s.minFilter = ReadOptionalInt32(item, "minFilter", 0);
    s.wrapS = ReadOptionalInt32(item, "wrapS", 10497);
    s.wrapT = ReadOptionalInt32(item, "wrapT", 10497);
    asset.samplers.push_back(std::move(s));
  }
  return std::nullopt;
}

std::optional<GltfError> ParseTextures(const JsonValue& root, const GltfLimits& limits,
                                       GltfAsset& asset) {
  const JsonValue* texVal = root.find("textures");
  if (texVal == nullptr) {
    return std::nullopt;
  }
  const JsonValue::Array* arr = texVal->asArray();
  if (arr == nullptr) {
    return GltfError{GltfError::Code::InvalidMaterial, "textures must be an array"};
  }
  if (arr->size() > limits.maxTextures) {
    return GltfError{GltfError::Code::LimitExceeded, "Texture count exceeds maxTextures"};
  }
  asset.textures.reserve(arr->size());
  for (const JsonValue& item : *arr) {
    if (!item.isObject()) {
      return GltfError{GltfError::Code::InvalidMaterial, "Texture entry must be an object"};
    }
    GltfTexture tex;
    tex.name = ReadOptionalName(item);
    if (item.contains("source")) {
      const auto src = ReadIndexField(item, "source", asset.images.size());
      if (!src.has_value()) {
        return GltfError{GltfError::Code::InvalidMaterial, "Texture source index out of range"};
      }
      tex.imageIndex = static_cast<std::int32_t>(*src);
    }
    if (item.contains("sampler")) {
      const auto smp = ReadIndexField(item, "sampler", asset.samplers.size());
      if (!smp.has_value()) {
        return GltfError{GltfError::Code::InvalidMaterial, "Texture sampler index out of range"};
      }
      tex.samplerIndex = static_cast<std::int32_t>(*smp);
    }
    asset.textures.push_back(std::move(tex));
  }
  return std::nullopt;
}

std::optional<GltfError> ParseBaseColorTexture(const JsonValue& texObj, std::size_t textureCount,
                                               GltfMaterial& mat) {
  if (!texObj.isObject()) {
    return GltfError{GltfError::Code::InvalidMaterial, "baseColorTexture must be an object"};
  }
  const auto idx = ReadIndexField(texObj, "index", textureCount);
  if (!idx.has_value()) {
    return GltfError{GltfError::Code::InvalidMaterial, "baseColorTexture index out of range"};
  }
  mat.baseColorTexture = static_cast<std::int32_t>(*idx);
  if (const JsonValue* tc = texObj.find("texCoord")) {
    const auto tcOpt = tc->toUInt64();
    if (!tcOpt.has_value()) {
      return GltfError{GltfError::Code::InvalidMaterial, "Invalid baseColorTexture texCoord"};
    }
    mat.baseColorTexCoord = static_cast<std::int32_t>(*tcOpt);
  }
  return std::nullopt;
}

std::optional<GltfError> ParseMaterialPbr(const JsonValue& pbrObj, std::size_t textureCount,
                                          GltfMaterial& mat) {
  if (!pbrObj.isObject()) {
    return GltfError{GltfError::Code::InvalidMaterial, "pbrMetallicRoughness must be an object"};
  }
  if (const JsonValue* bc = pbrObj.find("baseColorFactor")) {
    std::array<float, 4> c{};
    if (!ReadFiniteFloatArray(*bc, c)) {
      return GltfError{GltfError::Code::InvalidMaterial, "Invalid baseColorFactor"};
    }
    mat.baseColorFactor = {c[0], c[1], c[2], c[3]};
  }
  bool present = false;
  const auto mf = ReadFiniteFloatField(pbrObj, "metallicFactor", present);
  if (present && !mf.has_value()) {
    return GltfError{GltfError::Code::InvalidMaterial, "Invalid metallicFactor"};
  }
  if (mf.has_value()) {
    mat.metallicFactor = *mf;
  }
  const auto rf = ReadFiniteFloatField(pbrObj, "roughnessFactor", present);
  if (present && !rf.has_value()) {
    return GltfError{GltfError::Code::InvalidMaterial, "Invalid roughnessFactor"};
  }
  if (rf.has_value()) {
    mat.roughnessFactor = *rf;
  }
  if (const JsonValue* tex = pbrObj.find("baseColorTexture")) {
    return ParseBaseColorTexture(*tex, textureCount, mat);
  }
  return std::nullopt;
}

std::optional<GltfError> ParseMaterialAlphaMode(const JsonValue& matObj, GltfMaterial& mat) {
  const JsonValue* am = matObj.find("alphaMode");
  if (am == nullptr) {
    return std::nullopt;
  }
  const std::string* s = am->asString();
  if (s == nullptr) {
    return GltfError{GltfError::Code::InvalidMaterial, "alphaMode must be a string"};
  }
  if (*s == "OPAQUE") {
    mat.alphaMode = GltfAlphaMode::Opaque;
    return std::nullopt;
  }
  if (*s == "MASK") {
    mat.alphaMode = GltfAlphaMode::Mask;
    return std::nullopt;
  }
  if (*s == "BLEND") {
    mat.alphaMode = GltfAlphaMode::Blend;
    return std::nullopt;
  }
  return GltfError{GltfError::Code::InvalidMaterial, "Unknown alphaMode"};
}

std::optional<GltfError> ParseMaterialCutoffAndSided(const JsonValue& matObj, GltfMaterial& mat) {
  bool present = false;
  const auto ac = ReadFiniteFloatField(matObj, "alphaCutoff", present);
  if (present && !ac.has_value()) {
    return GltfError{GltfError::Code::InvalidMaterial, "Invalid alphaCutoff"};
  }
  if (ac.has_value()) {
    mat.alphaCutoff = *ac;
  }
  if (const JsonValue* ds = matObj.find("doubleSided")) {
    const bool* b = ds->asBool();
    if (b == nullptr) {
      return GltfError{GltfError::Code::InvalidMaterial, "doubleSided must be a bool"};
    }
    mat.doubleSided = *b;
  }
  return std::nullopt;
}

std::optional<GltfError> ParseOneMaterial(const JsonValue& matObj, std::size_t textureCount,
                                          GltfMaterial& mat) {
  if (!matObj.isObject()) {
    return GltfError{GltfError::Code::InvalidMaterial, "Material entry must be an object"};
  }
  mat.name = ReadOptionalName(matObj);
  if (const JsonValue* pbr = matObj.find("pbrMetallicRoughness")) {
    if (auto err = ParseMaterialPbr(*pbr, textureCount, mat)) {
      return err;
    }
  }
  if (const JsonValue* em = matObj.find("emissiveFactor")) {
    std::array<float, 3> e{};
    if (!ReadFiniteFloatArray(*em, e)) {
      return GltfError{GltfError::Code::InvalidMaterial, "Invalid emissiveFactor"};
    }
    mat.emissiveFactor = {e[0], e[1], e[2]};
  }
  if (auto err = ParseMaterialAlphaMode(matObj, mat)) {
    return err;
  }
  return ParseMaterialCutoffAndSided(matObj, mat);
}

std::optional<GltfError> ParseMaterials(const JsonValue& root, const GltfLimits& limits,
                                        GltfAsset& asset) {
  const JsonValue* matVal = root.find("materials");
  if (matVal == nullptr) {
    return std::nullopt;
  }
  const JsonValue::Array* arr = matVal->asArray();
  if (arr == nullptr) {
    return GltfError{GltfError::Code::InvalidMaterial, "materials must be an array"};
  }
  if (arr->size() > limits.maxMaterials) {
    return GltfError{GltfError::Code::LimitExceeded, "Material count exceeds maxMaterials"};
  }
  asset.materials.reserve(arr->size());
  for (const JsonValue& item : *arr) {
    GltfMaterial mat;
    if (auto err = ParseOneMaterial(item, asset.textures.size(), mat)) {
      return err;
    }
    asset.materials.push_back(std::move(mat));
  }
  return std::nullopt;
}

std::optional<GltfError> ReadPrimitiveColorAttribute(const JsonValue& attrs,
                                                     const details::GltfBinaryState& binary,
                                                     std::size_t vertexCount, GltfPrimitive& prim) {
  if (!attrs.contains("COLOR_0")) {
    return std::nullopt;
  }
  const auto accIdx = ReadIndexField(attrs, "COLOR_0", binary.accessors.size());
  if (!accIdx.has_value()) {
    return GltfError{GltfError::Code::InvalidMesh, "COLOR_0 accessor index out of range"};
  }
  const details::ParsedAccessor& acc = binary.accessors[*accIdx];
  if (acc.count != vertexCount || (acc.numComponents != 3u && acc.numComponents != 4u)) {
    return GltfError{GltfError::Code::InvalidMesh, "COLOR_0 count or component width invalid"};
  }
  std::vector<float> flat;
  if (auto err = details::ReadAccessorAsFloats(binary, *accIdx, acc.numComponents, true, flat)) {
    return err;
  }
  prim.colors.resize(vertexCount);
  for (std::size_t i = 0u; i < vertexCount; ++i) {
    const std::size_t base = i * acc.numComponents;
    prim.colors[i] = {flat[base], flat[base + 1u], flat[base + 2u],
                      acc.numComponents == 4u ? flat[base + 3u] : 1.0f};
  }
  return std::nullopt;
}

std::optional<GltfError> ReadPrimitiveSkinAttributes(const JsonValue& attrs,
                                                     const details::GltfBinaryState& binary,
                                                     std::size_t vertexCount, GltfPrimitive& prim) {
  if (attrs.contains("JOINTS_0")) {
    const auto accIdx = ReadIndexField(attrs, "JOINTS_0", binary.accessors.size());
    if (!accIdx.has_value() || binary.accessors[*accIdx].count != vertexCount) {
      return GltfError{GltfError::Code::InvalidMesh, "JOINTS_0 accessor invalid or count mismatch"};
    }
    if (auto err = details::ReadAccessorAsJoints(binary, *accIdx, prim.joints)) {
      return err;
    }
  }
  if (attrs.contains("WEIGHTS_0")) {
    const auto accIdx = ReadIndexField(attrs, "WEIGHTS_0", binary.accessors.size());
    if (!accIdx.has_value() || binary.accessors[*accIdx].count != vertexCount) {
      return GltfError{GltfError::Code::InvalidMesh,
                       "WEIGHTS_0 accessor invalid or count mismatch"};
    }
    std::vector<float> flat;
    if (auto err = details::ReadAccessorAsFloats(binary, *accIdx, 4u, true, flat)) {
      return err;
    }
    prim.weights.resize(vertexCount);
    for (std::size_t i = 0u; i < vertexCount; ++i) {
      prim.weights[i] = {flat[i * 4u], flat[i * 4u + 1u], flat[i * 4u + 2u], flat[i * 4u + 3u]};
    }
  }
  return std::nullopt;
}

std::optional<GltfError> ReadPrimitiveNormalsAndUvs(const JsonValue& attrs,
                                                    const details::GltfBinaryState& binary,
                                                    std::size_t vertexCount, GltfPrimitive& prim) {
  if (attrs.contains("NORMAL")) {
    const auto accIdx = ReadIndexField(attrs, "NORMAL", binary.accessors.size());
    if (!accIdx.has_value() || binary.accessors[*accIdx].count != vertexCount) {
      return GltfError{GltfError::Code::InvalidMesh, "NORMAL accessor invalid or count mismatch"};
    }
    std::vector<float> flat;
    if (auto err = details::ReadAccessorAsFloats(binary, *accIdx, 3u, false, flat)) {
      return err;
    }
    prim.normals.resize(vertexCount);
    for (std::size_t i = 0u; i < vertexCount; ++i) {
      prim.normals[i] = {flat[i * 3u], flat[i * 3u + 1u], flat[i * 3u + 2u]};
    }
  }
  if (attrs.contains("TEXCOORD_0")) {
    const auto accIdx = ReadIndexField(attrs, "TEXCOORD_0", binary.accessors.size());
    if (!accIdx.has_value() || binary.accessors[*accIdx].count != vertexCount) {
      return GltfError{GltfError::Code::InvalidMesh,
                       "TEXCOORD_0 accessor invalid or count mismatch"};
    }
    std::vector<float> flat;
    if (auto err = details::ReadAccessorAsFloats(binary, *accIdx, 2u, true, flat)) {
      return err;
    }
    prim.uvs.resize(vertexCount);
    for (std::size_t i = 0u; i < vertexCount; ++i) {
      prim.uvs[i] = {flat[i * 2u], flat[i * 2u + 1u]};
    }
  }
  return std::nullopt;
}

void EmitStripOrFanTriangles(const std::vector<std::uint32_t>& raw, std::uint32_t mode,
                             std::vector<std::uint32_t>& outIndices) {
  const std::size_t triCount = raw.size() - 2u;
  outIndices.reserve(triCount * 3u);
  for (std::size_t i = 0u; i < triCount; ++i) {
    if (mode == kModeTriangleStrip) {
      if ((i & 1u) == 0u) {
        outIndices.insert(outIndices.end(), {raw[i], raw[i + 1u], raw[i + 2u]});
      } else {
        outIndices.insert(outIndices.end(), {raw[i + 1u], raw[i], raw[i + 2u]});
      }
    } else {
      outIndices.insert(outIndices.end(), {raw[0], raw[i + 1u], raw[i + 2u]});
    }
  }
}

std::optional<GltfError> TriangulateIndices(const std::vector<std::uint32_t>& raw,
                                            std::uint32_t mode, const GltfLimits& limits,
                                            std::size_t& totalIndices,
                                            std::vector<std::uint32_t>& outIndices) {
  if (mode == kModeTriangles) {
    if ((raw.size() % 3u) != 0u) {
      return GltfError{GltfError::Code::InvalidMesh,
                       "TRIANGLES index count must be a multiple of 3"};
    }
    if (raw.size() > limits.maxIndicesPerPrimitive ||
        raw.size() > limits.maxTotalIndices - totalIndices) {
      return GltfError{GltfError::Code::LimitExceeded, "Primitive index count exceeds limit"};
    }
    totalIndices += raw.size();
    outIndices = raw;
    return std::nullopt;
  }
  if ((mode != kModeTriangleStrip && mode != kModeTriangleFan) || raw.size() < 3u) {
    return GltfError{GltfError::Code::InvalidMesh, "Unsupported or too-short primitive topology"};
  }
  const std::size_t triCount = raw.size() - 2u;
  if (triCount > limits.maxIndicesPerPrimitive / 3u ||
      triCount * 3u > limits.maxTotalIndices - totalIndices) {
    return GltfError{GltfError::Code::LimitExceeded, "Triangulated index count exceeds limit"};
  }
  EmitStripOrFanTriangles(raw, mode, outIndices);
  totalIndices += outIndices.size();
  return std::nullopt;
}

bool IsSupportedPrimitiveMode(std::uint64_t mode) {
  return mode == kModeTriangles || mode == kModeTriangleStrip || mode == kModeTriangleFan;
}

std::optional<GltfError> LoadPrimitiveIndices(const JsonValue& primObj,
                                              const details::GltfBinaryState& binary,
                                              std::size_t vertexCount, const GltfLimits& limits,
                                              std::size_t& totalIndices,
                                              std::vector<std::uint32_t>& outIndices) {
  std::uint32_t mode = kModeTriangles;
  if (const JsonValue* modeVal = primObj.find("mode")) {
    const auto mOpt = modeVal->toUInt64();
    if (!mOpt.has_value() || !IsSupportedPrimitiveMode(*mOpt)) {
      return GltfError{GltfError::Code::InvalidMesh, "Unsupported primitive topology mode"};
    }
    mode = static_cast<std::uint32_t>(*mOpt);
  }

  std::vector<std::uint32_t> raw;
  if (primObj.contains("indices")) {
    const auto idxAcc = ReadIndexField(primObj, "indices", binary.accessors.size());
    if (!idxAcc.has_value()) {
      return GltfError{GltfError::Code::InvalidMesh, "Primitive indices accessor out of range"};
    }
    if (binary.accessors[*idxAcc].count > limits.maxIndicesPerPrimitive) {
      return GltfError{GltfError::Code::LimitExceeded,
                       "Raw index count exceeds maxIndicesPerPrimitive"};
    }
    if (auto err = details::ReadAccessorAsIndices(binary, *idxAcc, vertexCount, raw)) {
      return err;
    }
  } else {
    if (vertexCount > limits.maxIndicesPerPrimitive) {
      return GltfError{GltfError::Code::LimitExceeded,
                       "Unindexed vertex count exceeds maxIndicesPerPrimitive"};
    }
    raw.resize(vertexCount);
    for (std::size_t i = 0u; i < vertexCount; ++i) {
      raw[i] = static_cast<std::uint32_t>(i);
    }
  }
  return TriangulateIndices(raw, mode, limits, totalIndices, outIndices);
}

struct MeshBudgetCounters {
  std::size_t totalPrimitives = 0u;
  std::size_t totalVertices = 0u;
  std::size_t totalIndices = 0u;
};

std::optional<GltfError> LoadPrimitivePositions(const JsonValue& attrs,
                                                const details::GltfBinaryState& binary,
                                                const GltfLimits& limits,
                                                MeshBudgetCounters& counters,
                                                GltfPrimitive& outPrim) {
  const auto posAcc = ReadIndexField(attrs, "POSITION", binary.accessors.size());
  if (!posAcc.has_value()) {
    return GltfError{GltfError::Code::InvalidMesh, "Primitive missing valid POSITION accessor"};
  }
  const std::size_t vertexCount = binary.accessors[*posAcc].count;
  if (vertexCount == 0u) {
    return GltfError{GltfError::Code::InvalidMesh, "Primitive POSITION accessor is empty"};
  }
  if (vertexCount > limits.maxVerticesPerPrimitive ||
      vertexCount > limits.maxTotalVertices - counters.totalVertices) {
    return GltfError{GltfError::Code::LimitExceeded, "Primitive vertex count exceeds limit"};
  }
  counters.totalVertices += vertexCount;

  std::vector<float> flatPos;
  if (auto err = details::ReadAccessorAsFloats(binary, *posAcc, 3u, false, flatPos)) {
    return err;
  }
  outPrim.positions.resize(vertexCount);
  for (std::size_t i = 0u; i < vertexCount; ++i) {
    outPrim.positions[i] = {flatPos[i * 3u], flatPos[i * 3u + 1u], flatPos[i * 3u + 2u]};
  }
  return std::nullopt;
}

std::optional<GltfError> LoadPrimitiveAttributes(const JsonValue& attrs,
                                                 const details::GltfBinaryState& binary,
                                                 const GltfLimits& limits,
                                                 MeshBudgetCounters& counters,
                                                 GltfPrimitive& outPrim) {
  if (auto err = LoadPrimitivePositions(attrs, binary, limits, counters, outPrim)) {
    return err;
  }
  const std::size_t vertexCount = outPrim.positions.size();
  if (auto err = ReadPrimitiveNormalsAndUvs(attrs, binary, vertexCount, outPrim)) {
    return err;
  }
  if (auto err = ReadPrimitiveColorAttribute(attrs, binary, vertexCount, outPrim)) {
    return err;
  }
  return ReadPrimitiveSkinAttributes(attrs, binary, vertexCount, outPrim);
}

std::optional<GltfError> ParseOnePrimitive(const JsonValue& primObj,
                                           const details::GltfBinaryState& binary,
                                           const GltfLoadOptions& options,
                                           std::size_t materialCount, MeshBudgetCounters& counters,
                                           GltfPrimitive& outPrim) {
  if (!primObj.isObject()) {
    return GltfError{GltfError::Code::InvalidMesh, "Primitive entry must be an object"};
  }
  if (counters.totalPrimitives >= options.limits.maxTotalPrimitives) {
    return GltfError{GltfError::Code::LimitExceeded, "Total primitives exceed maxTotalPrimitives"};
  }
  ++counters.totalPrimitives;

  const JsonValue* attrsVal = primObj.find("attributes");
  if (attrsVal == nullptr || !attrsVal->isObject()) {
    return GltfError{GltfError::Code::InvalidMesh, "Primitive missing attributes object"};
  }
  if (auto err = LoadPrimitiveAttributes(*attrsVal, binary, options.limits, counters, outPrim)) {
    return err;
  }
  if (auto err = LoadPrimitiveIndices(primObj, binary, outPrim.positions.size(), options.limits,
                                      counters.totalIndices, outPrim.indices)) {
    return err;
  }
  if (primObj.contains("material")) {
    const auto matIdx = ReadIndexField(primObj, "material", materialCount);
    if (!matIdx.has_value()) {
      return GltfError{GltfError::Code::InvalidMaterial, "Primitive material index out of range"};
    }
    outPrim.materialIndex = static_cast<std::int32_t>(*matIdx);
  }
  if (outPrim.normals.empty() && options.computeMissingNormals) {
    MeshBuilder::ComputeSmoothNormals(outPrim);
  }
  outPrim.bounds = MeshBuilder::ComputeBounds(outPrim);
  return std::nullopt;
}

std::optional<GltfError> ParseMeshes(const JsonValue& root, const details::GltfBinaryState& binary,
                                     const GltfLoadOptions& options, GltfAsset& asset) {
  const JsonValue* meshesVal = root.find("meshes");
  if (meshesVal == nullptr) {
    return std::nullopt;
  }
  const JsonValue::Array* arr = meshesVal->asArray();
  if (arr == nullptr) {
    return GltfError{GltfError::Code::InvalidMesh, "meshes must be an array"};
  }
  if (arr->size() > options.limits.maxMeshes) {
    return GltfError{GltfError::Code::LimitExceeded, "Mesh count exceeds maxMeshes"};
  }
  asset.meshes.reserve(arr->size());
  MeshBudgetCounters counters;
  for (const JsonValue& meshObj : *arr) {
    if (!meshObj.isObject()) {
      return GltfError{GltfError::Code::InvalidMesh, "Mesh entry must be an object"};
    }
    const JsonValue* primsVal = meshObj.find("primitives");
    const JsonValue::Array* primsArr = (primsVal != nullptr) ? primsVal->asArray() : nullptr;
    if (primsArr == nullptr) {
      return GltfError{GltfError::Code::InvalidMesh, "Mesh missing primitives array"};
    }
    if (primsArr->size() > options.limits.maxPrimitivesPerMesh) {
      return GltfError{GltfError::Code::LimitExceeded,
                       "Mesh primitives exceed maxPrimitivesPerMesh"};
    }
    GltfMesh mesh;
    mesh.name = ReadOptionalName(meshObj);
    mesh.primitives.reserve(primsArr->size());
    for (const JsonValue& primObj : *primsArr) {
      GltfPrimitive prim;
      if (auto err =
              ParseOnePrimitive(primObj, binary, options, asset.materials.size(), counters, prim)) {
        return err;
      }
      mesh.bounds.expand(prim.bounds);
      mesh.primitives.push_back(std::move(prim));
    }
    asset.meshes.push_back(std::move(mesh));
  }
  return std::nullopt;
}

std::optional<GltfError> ParseNodeTrsFields(const JsonValue& nodeObj, GltfNode& node) {
  if (const JsonValue* tVal = nodeObj.find("translation")) {
    std::array<float, 3> t{};
    if (!ReadFiniteFloatArray(*tVal, t)) {
      return GltfError{GltfError::Code::InvalidNode, "Invalid node translation"};
    }
    node.translation = {t[0], t[1], t[2]};
  }
  if (const JsonValue* rVal = nodeObj.find("rotation")) {
    std::array<float, 4> r{};
    if (!ReadFiniteFloatArray(*rVal, r)) {
      return GltfError{GltfError::Code::InvalidNode, "Invalid node rotation"};
    }
    node.rotation = {r[0], r[1], r[2], r[3]};
  }
  if (const JsonValue* sVal = nodeObj.find("scale")) {
    std::array<float, 3> s{};
    if (!ReadFiniteFloatArray(*sVal, s)) {
      return GltfError{GltfError::Code::InvalidNode, "Invalid node scale"};
    }
    node.scale = {s[0], s[1], s[2]};
  }
  node.localMatrix = ComposeTrsMatrix(node.translation, node.rotation, node.scale);
  return std::nullopt;
}

std::optional<GltfError> ParseNodeTransform(const JsonValue& nodeObj, GltfNode& node) {
  const JsonValue* matVal = nodeObj.find("matrix");
  const bool hasTrs =
      nodeObj.contains("translation") || nodeObj.contains("rotation") || nodeObj.contains("scale");
  if (matVal != nullptr && hasTrs) {
    return GltfError{GltfError::Code::InvalidNode, "Node cannot specify both matrix and TRS"};
  }
  if (matVal != nullptr) {
    if (!ReadFiniteFloatArray(*matVal, node.localMatrix.m)) {
      return GltfError{GltfError::Code::InvalidNode, "Invalid node matrix"};
    }
    node.hasMatrix = true;
    return std::nullopt;
  }
  return ParseNodeTrsFields(nodeObj, node);
}

std::optional<GltfError> ParseNodeChildren(const JsonValue& nodeObj, std::size_t nodeCount,
                                           GltfNode& node) {
  const JsonValue* chVal = nodeObj.find("children");
  if (chVal == nullptr) {
    return std::nullopt;
  }
  const JsonValue::Array* chArr = chVal->asArray();
  if (chArr == nullptr || chArr->size() > nodeCount) {
    return GltfError{GltfError::Code::InvalidNode, "Invalid node children array"};
  }
  node.children.reserve(chArr->size());
  for (const JsonValue& childIdxVal : *chArr) {
    const auto idxOpt = childIdxVal.toUInt64();
    if (!idxOpt.has_value() || *idxOpt >= nodeCount) {
      return GltfError{GltfError::Code::InvalidNode, "Node child index out of range"};
    }
    node.children.push_back(static_cast<std::int32_t>(*idxOpt));
  }
  return std::nullopt;
}

std::optional<GltfError> ParseOneNode(const JsonValue& nodeObj, std::size_t nodeCount,
                                      std::size_t meshCount, std::size_t skinCount,
                                      GltfNode& node) {
  if (!nodeObj.isObject()) {
    return GltfError{GltfError::Code::InvalidNode, "Node entry must be an object"};
  }
  node.name = ReadOptionalName(nodeObj);
  if (nodeObj.contains("mesh")) {
    const auto idx = ReadIndexField(nodeObj, "mesh", meshCount);
    if (!idx.has_value()) {
      return GltfError{GltfError::Code::InvalidNode, "Node mesh index out of range"};
    }
    node.meshIndex = static_cast<std::int32_t>(*idx);
  }
  if (nodeObj.contains("skin")) {
    const auto idx = ReadIndexField(nodeObj, "skin", skinCount);
    if (!idx.has_value()) {
      return GltfError{GltfError::Code::InvalidNode, "Node skin index out of range"};
    }
    node.skinIndex = static_cast<std::int32_t>(*idx);
  }
  if (auto err = ParseNodeChildren(nodeObj, nodeCount, node)) {
    return err;
  }
  return ParseNodeTransform(nodeObj, node);
}

std::optional<GltfError> AssignNodeParents(GltfAsset& asset) {
  const std::size_t n = asset.nodes.size();
  for (std::size_t parentIdx = 0u; parentIdx < n; ++parentIdx) {
    for (const std::int32_t childIdx : asset.nodes[parentIdx].children) {
      const auto c = static_cast<std::size_t>(childIdx);
      if (c == parentIdx) {
        return GltfError{GltfError::Code::CyclicNodeGraph, "Node lists itself as a child"};
      }
      if (asset.nodes[c].parent != -1) {
        return GltfError{GltfError::Code::InvalidNode, "Node has multiple parents"};
      }
      asset.nodes[c].parent = static_cast<std::int32_t>(parentIdx);
    }
  }
  return std::nullopt;
}

std::optional<GltfError> BuildNodeHierarchy(const GltfLimits& limits, GltfAsset& asset) {
  if (auto err = AssignNodeParents(asset)) {
    return err;
  }
  const std::size_t n = asset.nodes.size();
  std::vector<std::uint8_t> visited(n, 0u);
  struct Frame {
    std::size_t nodeIndex;
    std::size_t depth;
  };
  std::vector<Frame> stack;
  for (std::size_t i = 0u; i < n; ++i) {
    if (asset.nodes[i].parent == -1) {
      asset.nodes[i].worldMatrix = asset.nodes[i].localMatrix;
      stack.push_back(Frame{i, 1u});
      visited[i] = 1u;
    }
  }
  while (!stack.empty()) {
    const Frame frame = stack.back();
    stack.pop_back();
    if (frame.depth > limits.maxNodeDepth) {
      return GltfError{GltfError::Code::LimitExceeded, "Node hierarchy exceeds maxNodeDepth"};
    }
    const Mat4f parentWorld = asset.nodes[frame.nodeIndex].worldMatrix;
    for (const std::int32_t childIdx : asset.nodes[frame.nodeIndex].children) {
      const auto c = static_cast<std::size_t>(childIdx);
      if (visited[c] != 0u) {
        return GltfError{GltfError::Code::CyclicNodeGraph, "Cycle detected in node hierarchy"};
      }
      visited[c] = 1u;
      asset.nodes[c].worldMatrix = MultiplyMat4(parentWorld, asset.nodes[c].localMatrix);
      stack.push_back(Frame{c, frame.depth + 1u});
    }
  }
  if (std::find(visited.begin(), visited.end(), std::uint8_t{0u}) != visited.end()) {
    return GltfError{GltfError::Code::CyclicNodeGraph, "Disconnected cycle in node hierarchy"};
  }
  return std::nullopt;
}

std::optional<GltfError> ParseNodes(const JsonValue& root, const GltfLimits& limits,
                                    std::size_t skinCount, GltfAsset& asset) {
  const JsonValue* nodesVal = root.find("nodes");
  if (nodesVal == nullptr) {
    return std::nullopt;
  }
  const JsonValue::Array* arr = nodesVal->asArray();
  if (arr == nullptr) {
    return GltfError{GltfError::Code::InvalidNode, "nodes must be an array"};
  }
  if (arr->size() > limits.maxNodes) {
    return GltfError{GltfError::Code::LimitExceeded, "Node count exceeds maxNodes"};
  }
  asset.nodes.reserve(arr->size());
  for (const JsonValue& item : *arr) {
    GltfNode node;
    if (auto err = ParseOneNode(item, arr->size(), asset.meshes.size(), skinCount, node)) {
      return err;
    }
    asset.nodes.push_back(std::move(node));
  }
  return BuildNodeHierarchy(limits, asset);
}

std::optional<GltfError> ParseOneScene(const JsonValue& item, std::size_t nodeCount,
                                       GltfScene& scene) {
  if (!item.isObject()) {
    return GltfError{GltfError::Code::InvalidSchema, "Scene entry must be an object"};
  }
  scene.name = ReadOptionalName(item);
  const JsonValue* nodesVal = item.find("nodes");
  if (nodesVal == nullptr) {
    return std::nullopt;
  }
  const JsonValue::Array* nodesArr = nodesVal->asArray();
  if (nodesArr == nullptr || nodesArr->size() > nodeCount) {
    return GltfError{GltfError::Code::InvalidSchema, "Invalid scene.nodes array"};
  }
  scene.rootNodes.reserve(nodesArr->size());
  for (const JsonValue& idxVal : *nodesArr) {
    const auto idxOpt = idxVal.toUInt64();
    if (!idxOpt.has_value() || *idxOpt >= nodeCount) {
      return GltfError{GltfError::Code::InvalidNode, "Scene root node index out of range"};
    }
    scene.rootNodes.push_back(static_cast<std::int32_t>(*idxOpt));
  }
  return std::nullopt;
}

std::optional<GltfError> ParseScenes(const JsonValue& root, const GltfLimits& limits,
                                     GltfAsset& asset) {
  if (const JsonValue* scenesVal = root.find("scenes")) {
    const JsonValue::Array* arr = scenesVal->asArray();
    if (arr == nullptr) {
      return GltfError{GltfError::Code::InvalidSchema, "scenes must be an array"};
    }
    if (arr->size() > limits.maxScenes) {
      return GltfError{GltfError::Code::LimitExceeded, "Scene count exceeds maxScenes"};
    }
    asset.scenes.reserve(arr->size());
    for (const JsonValue& item : *arr) {
      GltfScene scene;
      if (auto err = ParseOneScene(item, asset.nodes.size(), scene)) {
        return err;
      }
      asset.scenes.push_back(std::move(scene));
    }
  }
  if (root.contains("scene")) {
    const auto defIdx = ReadIndexField(root, "scene", asset.scenes.size());
    if (!defIdx.has_value()) {
      return GltfError{GltfError::Code::InvalidSchema, "Default scene index out of range"};
    }
    asset.defaultScene = static_cast<std::int32_t>(*defIdx);
  } else if (!asset.scenes.empty()) {
    asset.defaultScene = 0;
  }
  return std::nullopt;
}

std::optional<GltfError> ParseSkinJoints(const JsonValue& skinObj, const GltfLimits& limits,
                                         std::size_t nodeCount, std::vector<std::int32_t>& joints) {
  const JsonValue* jointsVal = skinObj.find("joints");
  const JsonValue::Array* jointsArr = (jointsVal != nullptr) ? jointsVal->asArray() : nullptr;
  if (jointsArr == nullptr || jointsArr->empty()) {
    return GltfError{GltfError::Code::InvalidSkin, "Skin requires a non-empty joints array"};
  }
  if (jointsArr->size() > limits.maxJointsPerSkin) {
    return GltfError{GltfError::Code::LimitExceeded, "Skin joint count exceeds maxJointsPerSkin"};
  }
  joints.reserve(jointsArr->size());
  for (const JsonValue& jVal : *jointsArr) {
    const auto jOpt = jVal.toUInt64();
    if (!jOpt.has_value() || *jOpt >= nodeCount) {
      return GltfError{GltfError::Code::InvalidSkin, "Skin joint node index out of range"};
    }
    joints.push_back(static_cast<std::int32_t>(*jOpt));
  }
  return std::nullopt;
}

std::optional<GltfError> ParseOneSkin(const JsonValue& skinObj,
                                      const details::GltfBinaryState& binary,
                                      const GltfLimits& limits, std::size_t nodeCount,
                                      GltfSkin& skin) {
  if (!skinObj.isObject()) {
    return GltfError{GltfError::Code::InvalidSkin, "Skin entry must be an object"};
  }
  skin.name = ReadOptionalName(skinObj);
  if (skinObj.contains("skeleton")) {
    const auto skelIdx = ReadIndexField(skinObj, "skeleton", nodeCount);
    if (!skelIdx.has_value()) {
      return GltfError{GltfError::Code::InvalidSkin, "Skin skeleton node index out of range"};
    }
    skin.skeletonRoot = static_cast<std::int32_t>(*skelIdx);
  }
  if (auto err = ParseSkinJoints(skinObj, limits, nodeCount, skin.joints)) {
    return err;
  }
  if (skinObj.contains("inverseBindMatrices")) {
    const auto ibmIdx = ReadIndexField(skinObj, "inverseBindMatrices", binary.accessors.size());
    if (!ibmIdx.has_value() || binary.accessors[*ibmIdx].count != skin.joints.size()) {
      return GltfError{GltfError::Code::InvalidSkin,
                       "inverseBindMatrices accessor invalid or count mismatch"};
    }
    return details::ReadAccessorAsMat4s(binary, *ibmIdx, skin.inverseBindMatrices);
  }
  return std::nullopt;
}

std::optional<GltfError> ParseSkins(const JsonValue& root, const details::GltfBinaryState& binary,
                                    const GltfLimits& limits, GltfAsset& asset) {
  const JsonValue* skinsVal = root.find("skins");
  if (skinsVal == nullptr) {
    return std::nullopt;
  }
  const JsonValue::Array* arr = skinsVal->asArray();
  if (arr == nullptr) {
    return GltfError{GltfError::Code::InvalidSkin, "skins must be an array"};
  }
  if (arr->size() > limits.maxSkins) {
    return GltfError{GltfError::Code::LimitExceeded, "Skin count exceeds maxSkins"};
  }
  asset.skins.reserve(arr->size());
  for (const JsonValue& item : *arr) {
    GltfSkin skin;
    if (auto err = ParseOneSkin(item, binary, limits, asset.nodes.size(), skin)) {
      return err;
    }
    asset.skins.push_back(std::move(skin));
  }
  return std::nullopt;
}

struct AnimationBudgetCounters {
  std::size_t totalSamplers = 0u;
  std::size_t totalChannels = 0u;
  std::size_t totalKeyframes = 0u;
};

std::optional<GltfAnimationInterpolation> ParseInterpolation(const JsonValue& samplerObj) {
  const JsonValue* interpVal = samplerObj.find("interpolation");
  if (interpVal == nullptr) {
    return GltfAnimationInterpolation::Linear;
  }
  const std::string* s = interpVal->asString();
  if (s == nullptr) {
    return std::nullopt;
  }
  if (*s == "LINEAR") {
    return GltfAnimationInterpolation::Linear;
  }
  if (*s == "STEP") {
    return GltfAnimationInterpolation::Step;
  }
  if (*s == "CUBICSPLINE") {
    return GltfAnimationInterpolation::CubicSpline;
  }
  return std::nullopt;
}

std::optional<GltfError> LoadAnimationInputTimes(const details::GltfBinaryState& binary,
                                                 std::size_t inIdx, const GltfLimits& limits,
                                                 AnimationBudgetCounters& counters,
                                                 std::vector<float>& outTimes) {
  const std::size_t keyCount = binary.accessors[inIdx].count;
  if (keyCount == 0u) {
    return GltfError{GltfError::Code::InvalidAnimation, "Animation sampler input is empty"};
  }
  if (keyCount > limits.maxAnimationKeyframes ||
      keyCount > limits.maxTotalAnimationKeyframes - counters.totalKeyframes) {
    return GltfError{GltfError::Code::LimitExceeded, "Animation keyframe count exceeds limit"};
  }
  counters.totalKeyframes += keyCount;
  if (auto err = details::ReadAccessorAsFloats(binary, inIdx, 1u, false, outTimes)) {
    return err;
  }
  for (std::size_t i = 1u; i < outTimes.size(); ++i) {
    if (outTimes[i] < outTimes[i - 1u]) {
      return GltfError{GltfError::Code::InvalidAnimation,
                       "Animation input timestamps must be non-decreasing"};
    }
  }
  return std::nullopt;
}

std::optional<GltfError> LoadAnimationOutputValues(const details::GltfBinaryState& binary,
                                                   std::size_t outIdx, std::size_t keyCount,
                                                   GltfAnimationInterpolation interp,
                                                   const GltfLimits& limits,
                                                   GltfAnimationSampler& outSampler) {
  const details::ParsedAccessor& outAcc = binary.accessors[outIdx];
  const std::size_t factor = (interp == GltfAnimationInterpolation::CubicSpline) ? 3u : 1u;
  const bool isSupportedWidth =
      outAcc.numComponents == 1u || outAcc.numComponents == 3u || outAcc.numComponents == 4u;
  const bool validCount = (outAcc.numComponents == 1u)
                              ? (outAcc.count > 0u && (outAcc.count % (keyCount * factor)) == 0u &&
                                 outAcc.count <= limits.maxAnimationKeyframes * 64u)
                              : (outAcc.count == keyCount * factor);
  if (!isSupportedWidth || !validCount) {
    return GltfError{GltfError::Code::InvalidAnimation,
                     "Animation output accessor count or type mismatch"};
  }
  outSampler.outputComponents = outAcc.numComponents;
  return details::ReadAccessorAsFloats(binary, outIdx, outAcc.numComponents, true,
                                       outSampler.outputValues);
}

std::optional<GltfError> ParseOneAnimationSampler(const JsonValue& sObj,
                                                  const details::GltfBinaryState& binary,
                                                  const GltfLimits& limits,
                                                  AnimationBudgetCounters& counters,
                                                  GltfAnimationSampler& outSampler) {
  if (!sObj.isObject()) {
    return GltfError{GltfError::Code::InvalidAnimation, "Animation sampler must be an object"};
  }
  if (counters.totalSamplers >= limits.maxAnimationSamplers) {
    return GltfError{GltfError::Code::LimitExceeded,
                     "Animation samplers exceed maxAnimationSamplers"};
  }
  ++counters.totalSamplers;

  const auto interpOpt = ParseInterpolation(sObj);
  const auto inIdx = ReadIndexField(sObj, "input", binary.accessors.size());
  const auto outIdx = ReadIndexField(sObj, "output", binary.accessors.size());
  if (!interpOpt.has_value() || !inIdx.has_value() || !outIdx.has_value()) {
    return GltfError{GltfError::Code::InvalidAnimation,
                     "Animation sampler interpolation or accessor invalid"};
  }
  outSampler.interpolation = *interpOpt;
  if (auto err = LoadAnimationInputTimes(binary, *inIdx, limits, counters, outSampler.inputTimes)) {
    return err;
  }
  return LoadAnimationOutputValues(binary, *outIdx, outSampler.inputTimes.size(), *interpOpt,
                                   limits, outSampler);
}

std::optional<GltfAnimationPath> ParseAnimationPath(std::string_view path) {
  if (path == "translation") {
    return GltfAnimationPath::Translation;
  }
  if (path == "rotation") {
    return GltfAnimationPath::Rotation;
  }
  if (path == "scale") {
    return GltfAnimationPath::Scale;
  }
  if (path == "weights") {
    return GltfAnimationPath::Weights;
  }
  return std::nullopt;
}

bool ChannelPathMatchesComponents(GltfAnimationPath path, std::uint32_t components) {
  switch (path) {
    case GltfAnimationPath::Translation:
    case GltfAnimationPath::Scale: return components == 3u;
    case GltfAnimationPath::Rotation: return components == 4u;
    case GltfAnimationPath::Weights: return components == 1u;
  }
  return false;
}

std::optional<GltfError> ParseChannelTarget(const JsonValue& targetVal,
                                            std::uint32_t samplerComponents, std::size_t nodeCount,
                                            GltfAnimationChannel& outChannel) {
  const JsonValue* pathVal = targetVal.find("path");
  const std::string* pathStr = (pathVal != nullptr) ? pathVal->asString() : nullptr;
  const auto pathOpt = (pathStr != nullptr) ? ParseAnimationPath(*pathStr) : std::nullopt;
  if (!pathOpt.has_value() || !ChannelPathMatchesComponents(*pathOpt, samplerComponents)) {
    return GltfError{GltfError::Code::InvalidAnimation,
                     "Animation channel target path invalid or mismatched with sampler output"};
  }
  outChannel.path = *pathOpt;
  if (targetVal.contains("node")) {
    const auto nodeIdx = ReadIndexField(targetVal, "node", nodeCount);
    if (!nodeIdx.has_value()) {
      return GltfError{GltfError::Code::InvalidAnimation, "Animation target node out of range"};
    }
    outChannel.targetNode = static_cast<std::int32_t>(*nodeIdx);
  }
  return std::nullopt;
}

std::optional<GltfError> ParseOneAnimationChannel(const JsonValue& cObj,
                                                  const std::vector<GltfAnimationSampler>& samplers,
                                                  std::size_t nodeCount, const GltfLimits& limits,
                                                  AnimationBudgetCounters& counters,
                                                  GltfAnimationChannel& outChannel) {
  if (!cObj.isObject()) {
    return GltfError{GltfError::Code::InvalidAnimation, "Animation channel must be an object"};
  }
  if (counters.totalChannels >= limits.maxAnimationChannels) {
    return GltfError{GltfError::Code::LimitExceeded,
                     "Animation channels exceed maxAnimationChannels"};
  }
  ++counters.totalChannels;

  const auto samplerIdx = ReadIndexField(cObj, "sampler", samplers.size());
  const JsonValue* targetVal = cObj.find("target");
  if (!samplerIdx.has_value() || targetVal == nullptr || !targetVal->isObject()) {
    return GltfError{GltfError::Code::InvalidAnimation, "Invalid animation channel sampler/target"};
  }
  outChannel.samplerIndex = static_cast<std::int32_t>(*samplerIdx);
  return ParseChannelTarget(*targetVal, samplers[*samplerIdx].outputComponents, nodeCount,
                            outChannel);
}

std::optional<GltfError> ParseOneAnimation(const JsonValue& animObj,
                                           const details::GltfBinaryState& binary,
                                           const GltfLimits& limits, std::size_t nodeCount,
                                           AnimationBudgetCounters& counters, GltfAnimation& anim) {
  if (!animObj.isObject()) {
    return GltfError{GltfError::Code::InvalidAnimation, "Animation entry must be an object"};
  }
  anim.name = ReadOptionalName(animObj);
  const JsonValue* samplersVal = animObj.find("samplers");
  const JsonValue* channelsVal = animObj.find("channels");
  const JsonValue::Array* samplersArr = (samplersVal != nullptr) ? samplersVal->asArray() : nullptr;
  const JsonValue::Array* channelsArr = (channelsVal != nullptr) ? channelsVal->asArray() : nullptr;
  if (samplersArr == nullptr || channelsArr == nullptr) {
    return GltfError{GltfError::Code::InvalidAnimation,
                     "Animation requires samplers and channels arrays"};
  }
  anim.samplers.reserve(samplersArr->size());
  for (const JsonValue& sObj : *samplersArr) {
    GltfAnimationSampler sampler;
    if (auto err = ParseOneAnimationSampler(sObj, binary, limits, counters, sampler)) {
      return err;
    }
    if (!sampler.inputTimes.empty()) {
      anim.durationSeconds = std::max(anim.durationSeconds, sampler.inputTimes.back());
    }
    anim.samplers.push_back(std::move(sampler));
  }
  anim.channels.reserve(channelsArr->size());
  for (const JsonValue& cObj : *channelsArr) {
    GltfAnimationChannel ch;
    if (auto err = ParseOneAnimationChannel(cObj, anim.samplers, nodeCount, limits, counters, ch)) {
      return err;
    }
    anim.channels.push_back(ch);
  }
  return std::nullopt;
}

std::optional<GltfError> ParseAnimations(const JsonValue& root,
                                         const details::GltfBinaryState& binary,
                                         const GltfLimits& limits, GltfAsset& asset) {
  const JsonValue* animsVal = root.find("animations");
  if (animsVal == nullptr) {
    return std::nullopt;
  }
  const JsonValue::Array* arr = animsVal->asArray();
  if (arr == nullptr) {
    return GltfError{GltfError::Code::InvalidAnimation, "animations must be an array"};
  }
  if (arr->size() > limits.maxAnimations) {
    return GltfError{GltfError::Code::LimitExceeded, "Animation count exceeds maxAnimations"};
  }
  asset.animations.reserve(arr->size());
  AnimationBudgetCounters counters;
  for (const JsonValue& item : *arr) {
    GltfAnimation anim;
    if (auto err = ParseOneAnimation(item, binary, limits, asset.nodes.size(), counters, anim)) {
      return err;
    }
    asset.animations.push_back(std::move(anim));
  }
  return std::nullopt;
}

void ComputeAssetBounds(GltfAsset& asset) {
  Box3f bounds;
  bool anyNodeMesh = false;
  for (const GltfNode& node : asset.nodes) {
    if (node.meshIndex >= 0 && static_cast<std::size_t>(node.meshIndex) < asset.meshes.size()) {
      const Box3f& localBox = asset.meshes[static_cast<std::size_t>(node.meshIndex)].bounds;
      if (localBox.valid) {
        bounds.expand(TransformBox3(node.worldMatrix, localBox));
        anyNodeMesh = true;
      }
    }
  }
  if (!anyNodeMesh) {
    for (const GltfMesh& mesh : asset.meshes) {
      bounds.expand(mesh.bounds);
    }
  }
  asset.bounds = bounds;
}

donner::json::JsonLimits BuildJsonLimits(const GltfLimits& limits) {
  donner::json::JsonLimits jl;
  jl.maxBytes = limits.maxJsonBytes;
  jl.maxDepth = limits.maxJsonDepth;
  jl.maxNodes = limits.maxJsonNodes;
  jl.maxStringBytes = limits.maxJsonStringBytes;
  jl.maxTotalStringBytes = limits.maxTotalStringBytes;
  jl.maxObjectMembers = limits.maxObjectMembers;
  jl.maxArrayElements = limits.maxArrayElements;
  return jl;
}

GltfError MapJsonError(const donner::json::JsonError& err) {
  switch (err.code) {
    case donner::json::JsonError::Code::InputTooLarge:
    case donner::json::JsonError::Code::NestingTooDeep:
    case donner::json::JsonError::Code::TooManyNodes:
    case donner::json::JsonError::Code::StringTooLong:
    case donner::json::JsonError::Code::TotalStringsTooLarge:
    case donner::json::JsonError::Code::TooManyObjectMembers:
    case donner::json::JsonError::Code::TooManyArrayElements:
      return GltfError{GltfError::Code::LimitExceeded, err.message, err.offset};
    default: return GltfError{GltfError::Code::InvalidJson, err.message, err.offset};
  }
}

std::size_t PeekSkinCount(const JsonValue& root, const GltfLimits& limits,
                          std::optional<GltfError>& outError) {
  const JsonValue* skinsVal = root.find("skins");
  if (skinsVal == nullptr) {
    return 0u;
  }
  const JsonValue::Array* arr = skinsVal->asArray();
  if (arr == nullptr) {
    outError = GltfError{GltfError::Code::InvalidSkin, "skins must be an array"};
    return 0u;
  }
  if (arr->size() > limits.maxSkins) {
    outError = GltfError{GltfError::Code::LimitExceeded, "Skin count exceeds maxSkins"};
    return 0u;
  }
  return arr->size();
}

std::optional<GltfError> ParseVisualResources(const JsonValue& root,
                                              const details::GltfBinaryState& binary,
                                              const GltfLoadOptions& options, GltfAsset& asset) {
  if (auto err = ParseImages(root, binary, options, asset)) {
    return err;
  }
  if (auto err = ParseSamplers(root, options.limits, asset)) {
    return err;
  }
  if (auto err = ParseTextures(root, options.limits, asset)) {
    return err;
  }
  if (auto err = ParseMaterials(root, options.limits, asset)) {
    return err;
  }
  return ParseMeshes(root, binary, options, asset);
}

std::optional<GltfError> ParseSceneGraphAndAnimation(const JsonValue& root,
                                                     const details::GltfBinaryState& binary,
                                                     const GltfLimits& limits, GltfAsset& asset) {
  std::optional<GltfError> skinPeekErr;
  const std::size_t skinCount = PeekSkinCount(root, limits, skinPeekErr);
  if (skinPeekErr.has_value()) {
    return skinPeekErr;
  }
  if (auto err = ParseNodes(root, limits, skinCount, asset)) {
    return err;
  }
  if (auto err = ParseScenes(root, limits, asset)) {
    return err;
  }
  if (auto err = ParseSkins(root, binary, limits, asset)) {
    return err;
  }
  return ParseAnimations(root, binary, limits, asset);
}

GltfLoadResult ParseAssetFromJson(const JsonValue& root,
                                  std::optional<std::span<const std::uint8_t>> glbBinChunk,
                                  const GltfLoadOptions& options) {
  if (auto err = ValidateRootMetadata(root)) {
    return *err;
  }
  details::GltfBinaryState binary;
  if (auto err = details::ParseBinaryResources(root, glbBinChunk, options, binary)) {
    return *err;
  }
  GltfAsset asset;
  if (auto err = ParseVisualResources(root, binary, options, asset)) {
    return *err;
  }
  if (auto err = ParseSceneGraphAndAnimation(root, binary, options.limits, asset)) {
    return *err;
  }
  ComputeAssetBounds(asset);
  return asset;
}

std::optional<GltfError> ExtractJsonAndBin(std::span<const std::uint8_t> bytes,
                                           const GltfLimits& limits, std::string_view& outJson,
                                           std::optional<std::span<const std::uint8_t>>& outBin) {
  if (bytes.size() >= 4u && ReadLe32(bytes, 0u) == kGlbMagic) {
    return UnpackGlbContainer(bytes, limits, outJson, outBin);
  }
  if (bytes.size() > limits.maxJsonBytes) {
    return GltfError{GltfError::Code::LimitExceeded, "glTF JSON exceeds maxJsonBytes"};
  }
  outJson = std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  return std::nullopt;
}

}  // namespace

GltfLoadResult GltfImporter::LoadFromBytes(std::span<const std::uint8_t> bytes,
                                           const GltfLoadOptions& options) {
  if (bytes.empty()) {
    return GltfError{GltfError::Code::InvalidJson, "glTF input is empty"};
  }
  if (bytes.size() > options.limits.maxInputBytes) {
    return GltfError{GltfError::Code::InputTooLarge, "glTF input exceeds maxInputBytes"};
  }
  std::string_view jsonText;
  std::optional<std::span<const std::uint8_t>> glbBinChunk;
  if (auto err = ExtractJsonAndBin(bytes, options.limits, jsonText, glbBinChunk)) {
    return *err;
  }
  const auto jsonRes = donner::json::ParseJson(jsonText, BuildJsonLimits(options.limits));
  if (const auto* err = std::get_if<donner::json::JsonError>(&jsonRes)) {
    return MapJsonError(*err);
  }
  return ParseAssetFromJson(std::get<JsonValue>(jsonRes), glbBinChunk, options);
}

GltfLoadResult GltfImporter::LoadFromFile(const std::filesystem::path& path,
                                          const GltfLoadOptions& options) {
  auto bytesRes = details::ReadBoundedRegularFile(path, options.limits.maxInputBytes);
  if (const auto* err = std::get_if<GltfError>(&bytesRes)) {
    return *err;
  }
  GltfLoadOptions effective = options;
  if (effective.allowExternalFiles && effective.baseDirectory.empty()) {
    effective.baseDirectory = path.parent_path();
  }
  return LoadFromBytes(std::get<std::vector<std::uint8_t>>(bytesRes), effective);
}

}  // namespace donner::engine
