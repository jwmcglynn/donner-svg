#include "donner/engine/gltf/GltfAccessor.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string_view>

#include "donner/engine/gltf/GltfUri.h"

namespace donner::engine::details {
namespace {

using donner::json::JsonValue;

constexpr std::uint32_t kCompByte = 5120u;
constexpr std::uint32_t kCompUByte = 5121u;
constexpr std::uint32_t kCompShort = 5122u;
constexpr std::uint32_t kCompUShort = 5123u;
constexpr std::uint32_t kCompUInt = 5125u;
constexpr std::uint32_t kCompFloat = 5126u;

bool CheckedAdd(std::uint64_t a, std::uint64_t b, std::uint64_t& out) {
  if (a > std::numeric_limits<std::uint64_t>::max() - b) {
    return false;
  }
  out = a + b;
  return true;
}

bool CheckedMul(std::uint64_t a, std::uint64_t b, std::uint64_t& out) {
  if (a != 0u && b > std::numeric_limits<std::uint64_t>::max() / a) {
    return false;
  }
  out = a * b;
  return true;
}

std::optional<std::uint32_t> ComponentByteSize(std::uint32_t componentType) {
  switch (componentType) {
    case kCompByte:
    case kCompUByte: return 1u;
    case kCompShort:
    case kCompUShort: return 2u;
    case kCompUInt:
    case kCompFloat: return 4u;
    default: return std::nullopt;
  }
}

std::optional<std::uint32_t> TypeComponentCount(std::string_view type) {
  if (type == "SCALAR") {
    return 1u;
  }
  if (type == "VEC2") {
    return 2u;
  }
  if (type == "VEC3") {
    return 3u;
  }
  if (type == "VEC4" || type == "MAT2") {
    return 4u;
  }
  if (type == "MAT3") {
    return 9u;
  }
  if (type == "MAT4") {
    return 16u;
  }
  return std::nullopt;
}

std::optional<std::uint64_t> ReadUInt64Field(const JsonValue& obj, std::string_view key) {
  const JsonValue* val = obj.find(key);
  if (val == nullptr) {
    return std::nullopt;
  }
  return val->toUInt64();
}

std::optional<std::uint64_t> ReadOptionalByteOffset(const JsonValue& obj) {
  const JsonValue* offVal = obj.find("byteOffset");
  if (offVal == nullptr) {
    return 0u;
  }
  return offVal->toUInt64();
}

bool IsUnsignedIndexType(std::uint32_t compType) {
  return compType == kCompUByte || compType == kCompUShort || compType == kCompUInt;
}

bool IsAllowedFloatComponentType(const ParsedAccessor& acc, bool allowNormalizedInt) {
  if (acc.componentType == kCompFloat) {
    return true;
  }
  if (!allowNormalizedInt || !acc.normalized) {
    return false;
  }
  return acc.componentType == kCompByte || acc.componentType == kCompUByte ||
         acc.componentType == kCompShort || acc.componentType == kCompUShort;
}

std::optional<std::uint32_t> ReadUnsignedIntAt(const std::uint8_t* ptr, std::uint32_t compType) {
  if (compType == kCompUByte) {
    return static_cast<std::uint32_t>(*ptr);
  }
  if (compType == kCompUShort) {
    std::uint16_t v = 0u;
    std::memcpy(&v, ptr, sizeof(v));
    return static_cast<std::uint32_t>(v);
  }
  if (compType == kCompUInt) {
    std::uint32_t v = 0u;
    std::memcpy(&v, ptr, sizeof(v));
    return v;
  }
  return std::nullopt;
}

float ReadNormalizedSignedInt(std::int32_t v, float divisor, bool normalized) {
  if (!normalized) {
    return static_cast<float>(v);
  }
  return std::max(static_cast<float>(v) / divisor, -1.0f);
}

std::optional<float> ReadIntegerAsFloat(const std::uint8_t* ptr, std::uint32_t compType,
                                        bool normalized) {
  if (compType == kCompUByte) {
    return normalized ? (static_cast<float>(*ptr) / 255.0f) : static_cast<float>(*ptr);
  }
  if (compType == kCompByte) {
    std::int8_t v = 0;
    std::memcpy(&v, ptr, sizeof(v));
    return ReadNormalizedSignedInt(v, 127.0f, normalized);
  }
  if (compType == kCompUShort) {
    std::uint16_t v = 0u;
    std::memcpy(&v, ptr, sizeof(v));
    return normalized ? (static_cast<float>(v) / 65535.0f) : static_cast<float>(v);
  }
  if (compType == kCompShort) {
    std::int16_t v = 0;
    std::memcpy(&v, ptr, sizeof(v));
    return ReadNormalizedSignedInt(v, 32767.0f, normalized);
  }
  if (compType == kCompUInt) {
    std::uint32_t v = 0u;
    std::memcpy(&v, ptr, sizeof(v));
    return static_cast<float>(v);
  }
  return std::nullopt;
}

std::optional<float> ReadScalarAsFloat(const std::uint8_t* ptr, std::uint32_t compType,
                                       bool normalized) {
  if (compType == kCompFloat) {
    float v = 0.0f;
    std::memcpy(&v, ptr, sizeof(v));
    if (!std::isfinite(v)) {
      return std::nullopt;
    }
    return v;
  }
  return ReadIntegerAsFloat(ptr, compType, normalized);
}

std::optional<GltfError> CheckBufferLimits(std::uint64_t byteLength, const GltfLimits& limits,
                                           std::size_t totalBufferBytes) {
  if (byteLength == 0u) {
    return GltfError{GltfError::Code::InvalidBuffer, "Buffer missing positive byteLength"};
  }
  if (byteLength > limits.maxBufferBytes) {
    return GltfError{GltfError::Code::LimitExceeded, "Buffer byteLength exceeds maxBufferBytes"};
  }
  if (byteLength > limits.maxTotalBufferBytes ||
      totalBufferBytes > limits.maxTotalBufferBytes - static_cast<std::size_t>(byteLength)) {
    return GltfError{GltfError::Code::LimitExceeded, "Total buffers exceed maxTotalBufferBytes"};
  }
  return std::nullopt;
}

std::optional<GltfError> LoadBufferBytes(const JsonValue* uriVal, std::size_t index,
                                         std::uint64_t byteLength,
                                         std::optional<std::span<const std::uint8_t>> glbBinChunk,
                                         const GltfLoadOptions& options,
                                         std::vector<std::uint8_t>& outBytes) {
  if (uriVal == nullptr) {
    if (index != 0u || !glbBinChunk.has_value() || glbBinChunk->size() < byteLength) {
      return GltfError{GltfError::Code::InvalidBuffer,
                       "Buffer without URI requires a sufficiently large GLB BIN chunk"};
    }
    outBytes.assign(glbBinChunk->begin(),
                    glbBinChunk->begin() + static_cast<std::ptrdiff_t>(byteLength));
    return std::nullopt;
  }
  const std::string* uriStr = uriVal->asString();
  if (uriStr == nullptr) {
    return GltfError{GltfError::Code::InvalidBuffer, "Buffer uri must be a string"};
  }
  auto loaded = LoadGltfUriBytes(*uriStr, options, options.limits.maxBufferBytes);
  if (const auto* err = std::get_if<GltfError>(&loaded)) {
    return *err;
  }
  auto bytes = std::move(std::get<std::vector<std::uint8_t>>(loaded));
  if (bytes.size() < byteLength) {
    return GltfError{GltfError::Code::InvalidBuffer, "Loaded buffer shorter than byteLength"};
  }
  bytes.resize(static_cast<std::size_t>(byteLength));
  outBytes = std::move(bytes);
  return std::nullopt;
}

std::optional<GltfError> ParseOneBuffer(const JsonValue& bufObj, std::size_t index,
                                        std::optional<std::span<const std::uint8_t>> glbBinChunk,
                                        const GltfLoadOptions& options,
                                        std::size_t& totalBufferBytes,
                                        std::vector<ParsedBuffer>& outBuffers) {
  if (!bufObj.isObject()) {
    return GltfError{GltfError::Code::InvalidBuffer, "Buffer entry must be a JSON object"};
  }
  const auto byteLengthOpt = ReadUInt64Field(bufObj, "byteLength");
  if (!byteLengthOpt.has_value()) {
    return GltfError{GltfError::Code::InvalidBuffer, "Buffer missing byteLength"};
  }
  if (auto err = CheckBufferLimits(*byteLengthOpt, options.limits, totalBufferBytes)) {
    return err;
  }
  ParsedBuffer parsed;
  if (auto err = LoadBufferBytes(bufObj.find("uri"), index, *byteLengthOpt, glbBinChunk, options,
                                 parsed.bytes)) {
    return err;
  }
  totalBufferBytes += parsed.bytes.size();
  outBuffers.push_back(std::move(parsed));
  return std::nullopt;
}

std::optional<GltfError> ParseBuffers(const JsonValue& root,
                                      std::optional<std::span<const std::uint8_t>> glbBinChunk,
                                      const GltfLoadOptions& options, GltfBinaryState& outState) {
  const JsonValue* buffersVal = root.find("buffers");
  if (buffersVal == nullptr) {
    return std::nullopt;
  }
  const JsonValue::Array* arr = buffersVal->asArray();
  if (arr == nullptr) {
    return GltfError{GltfError::Code::InvalidBuffer, "buffers must be an array"};
  }
  if (arr->size() > options.limits.maxBuffers) {
    return GltfError{GltfError::Code::LimitExceeded, "Buffer count exceeds maxBuffers"};
  }
  outState.buffers.reserve(arr->size());
  std::size_t totalBytes = 0u;
  for (std::size_t i = 0u; i < arr->size(); ++i) {
    if (auto err =
            ParseOneBuffer((*arr)[i], i, glbBinChunk, options, totalBytes, outState.buffers)) {
      return err;
    }
  }
  return std::nullopt;
}

std::optional<GltfError> ParseBufferViewStride(const JsonValue& bvObj, std::size_t& outStride) {
  const JsonValue* strideVal = bvObj.find("byteStride");
  if (strideVal == nullptr) {
    outStride = 0u;
    return std::nullopt;
  }
  const auto strideOpt = strideVal->toUInt64();
  if (!strideOpt.has_value() || *strideOpt < 4u || *strideOpt > 252u || (*strideOpt % 4u) != 0u) {
    return GltfError{GltfError::Code::InvalidBufferView,
                     "bufferView byteStride must be a multiple of 4 in [4, 252]"};
  }
  outStride = static_cast<std::size_t>(*strideOpt);
  return std::nullopt;
}

std::optional<GltfError> ParseOneBufferView(const JsonValue& bvObj, const GltfBinaryState& state,
                                            ParsedBufferView& outView) {
  if (!bvObj.isObject()) {
    return GltfError{GltfError::Code::InvalidBufferView, "bufferView entry must be an object"};
  }
  const auto bufIdxOpt = ReadUInt64Field(bvObj, "buffer");
  const auto byteLenOpt = ReadUInt64Field(bvObj, "byteLength");
  const auto byteOffOpt = ReadOptionalByteOffset(bvObj);
  if (!bufIdxOpt.has_value() || !byteLenOpt.has_value() || *byteLenOpt == 0u ||
      !byteOffOpt.has_value() || *bufIdxOpt >= state.buffers.size()) {
    return GltfError{GltfError::Code::InvalidBufferView,
                     "bufferView has invalid buffer, byteOffset, or byteLength"};
  }

  std::uint64_t endByte = 0u;
  const std::size_t bufSize = state.buffers[static_cast<std::size_t>(*bufIdxOpt)].bytes.size();
  if (!CheckedAdd(*byteOffOpt, *byteLenOpt, endByte) || endByte > bufSize) {
    return GltfError{GltfError::Code::InvalidBufferView, "bufferView range overflows buffer"};
  }
  if (auto err = ParseBufferViewStride(bvObj, outView.byteStride)) {
    return err;
  }

  outView.bufferIndex = static_cast<std::size_t>(*bufIdxOpt);
  outView.byteOffset = static_cast<std::size_t>(*byteOffOpt);
  outView.byteLength = static_cast<std::size_t>(*byteLenOpt);
  return std::nullopt;
}

std::optional<GltfError> ParseBufferViews(const JsonValue& root, const GltfLimits& limits,
                                          GltfBinaryState& outState) {
  const JsonValue* bvVal = root.find("bufferViews");
  if (bvVal == nullptr) {
    return std::nullopt;
  }
  const JsonValue::Array* arr = bvVal->asArray();
  if (arr == nullptr) {
    return GltfError{GltfError::Code::InvalidBufferView, "bufferViews must be an array"};
  }
  if (arr->size() > limits.maxBufferViews) {
    return GltfError{GltfError::Code::LimitExceeded, "bufferViews count exceeds maxBufferViews"};
  }
  outState.bufferViews.reserve(arr->size());
  for (const JsonValue& item : *arr) {
    ParsedBufferView view;
    if (auto err = ParseOneBufferView(item, outState, view)) {
      return err;
    }
    outState.bufferViews.push_back(view);
  }
  return std::nullopt;
}

bool CheckAlignedSlice(const ParsedBufferView& bv, std::uint64_t byteOffset,
                       std::uint32_t alignment, std::uint64_t count, std::uint64_t elemSize) {
  std::uint64_t absOffset = 0u;
  if (byteOffset > bv.byteLength || !CheckedAdd(bv.byteOffset, byteOffset, absOffset)) {
    return false;
  }
  if ((byteOffset % alignment) != 0u || (absOffset % alignment) != 0u) {
    return false;
  }
  std::uint64_t totalBytes = 0u;
  std::uint64_t endByte = 0u;
  return CheckedMul(count, elemSize, totalBytes) && CheckedAdd(byteOffset, totalBytes, endByte) &&
         endByte <= bv.byteLength;
}

std::optional<GltfError> ValidateSparseIndicesMonotonic(const GltfBinaryState& state,
                                                        const ParsedAccessor& acc,
                                                        const ParsedSparse& sparse) {
  const auto span = GetBufferViewSpan(state, sparse.indicesBufferView);
  if (!span.has_value()) {
    return GltfError{GltfError::Code::InvalidSparseAccessor, "Sparse indices bufferView invalid"};
  }
  const std::size_t idxSize = *ComponentByteSize(sparse.indicesComponentType);
  std::uint32_t prev = 0u;
  for (std::size_t i = 0u; i < sparse.count; ++i) {
    const std::uint8_t* ptr = span->data() + sparse.indicesByteOffset + i * idxSize;
    const auto idxOpt = ReadUnsignedIntAt(ptr, sparse.indicesComponentType);
    if (!idxOpt.has_value() || *idxOpt >= acc.count) {
      return GltfError{GltfError::Code::InvalidSparseAccessor,
                       "Sparse index out of accessor range"};
    }
    // SPEC: glTF 2.0 section 3.6.2.3: sparse indices must be strictly increasing.
    if (i > 0u && *idxOpt <= prev) {
      return GltfError{GltfError::Code::InvalidSparseAccessor,
                       "Sparse indices must be strictly increasing"};
    }
    prev = *idxOpt;
  }
  return std::nullopt;
}

std::optional<GltfError> ParseSparseIndicesObject(const JsonValue& indObj, std::size_t sparseCount,
                                                  const GltfBinaryState& state,
                                                  ParsedSparse& sparse) {
  const auto bvOpt = ReadUInt64Field(indObj, "bufferView");
  const auto ctOpt = ReadUInt64Field(indObj, "componentType");
  const auto offOpt = ReadOptionalByteOffset(indObj);
  if (!bvOpt.has_value() || !ctOpt.has_value() || !offOpt.has_value() ||
      *bvOpt >= state.bufferViews.size()) {
    return GltfError{GltfError::Code::InvalidSparseAccessor, "Invalid sparse.indices object"};
  }
  const auto compType = static_cast<std::uint32_t>(*ctOpt);
  if (!IsUnsignedIndexType(compType)) {
    return GltfError{GltfError::Code::InvalidSparseAccessor,
                     "Sparse indices componentType must be unsigned integer"};
  }
  const ParsedBufferView& bv = state.bufferViews[static_cast<std::size_t>(*bvOpt)];
  const std::uint32_t compSize = *ComponentByteSize(compType);
  if (bv.byteStride != 0u || !CheckAlignedSlice(bv, *offOpt, compSize, sparseCount, compSize)) {
    return GltfError{GltfError::Code::InvalidSparseAccessor,
                     "sparse.indices bufferView stride, alignment, or range invalid"};
  }
  sparse.indicesBufferView = static_cast<std::size_t>(*bvOpt);
  sparse.indicesByteOffset = static_cast<std::size_t>(*offOpt);
  sparse.indicesComponentType = compType;
  return std::nullopt;
}

std::optional<GltfError> ParseSparseValuesObject(const JsonValue& valObj, const ParsedAccessor& acc,
                                                 const GltfBinaryState& state,
                                                 ParsedSparse& sparse) {
  const auto bvOpt = ReadUInt64Field(valObj, "bufferView");
  const auto offOpt = ReadOptionalByteOffset(valObj);
  if (!bvOpt.has_value() || !offOpt.has_value() || *bvOpt >= state.bufferViews.size()) {
    return GltfError{GltfError::Code::InvalidSparseAccessor, "Invalid sparse.values bufferView"};
  }
  const ParsedBufferView& bv = state.bufferViews[static_cast<std::size_t>(*bvOpt)];
  const std::uint64_t elemSize =
      static_cast<std::uint64_t>(acc.componentSize) * static_cast<std::uint64_t>(acc.numComponents);
  if (bv.byteStride != 0u ||
      !CheckAlignedSlice(bv, *offOpt, acc.componentSize, sparse.count, elemSize)) {
    return GltfError{GltfError::Code::InvalidSparseAccessor,
                     "sparse.values bufferView stride, alignment, or range invalid"};
  }
  sparse.valuesBufferView = static_cast<std::size_t>(*bvOpt);
  sparse.valuesByteOffset = static_cast<std::size_t>(*offOpt);
  return std::nullopt;
}

std::optional<GltfError> ValidateSparseCount(const JsonValue& sparseObj, const GltfLimits& limits,
                                             const ParsedAccessor& acc, std::size_t& outCount) {
  if (!sparseObj.isObject()) {
    return GltfError{GltfError::Code::InvalidSparseAccessor, "accessor.sparse must be an object"};
  }
  const auto countOpt = ReadUInt64Field(sparseObj, "count");
  if (!countOpt.has_value() || *countOpt == 0u) {
    return GltfError{GltfError::Code::InvalidSparseAccessor, "sparse.count must be positive"};
  }
  if (*countOpt > limits.maxSparseCount) {
    return GltfError{GltfError::Code::LimitExceeded, "sparse.count exceeds maxSparseCount"};
  }
  if (*countOpt > acc.count) {
    return GltfError{GltfError::Code::InvalidSparseAccessor, "sparse.count exceeds accessor.count"};
  }
  outCount = static_cast<std::size_t>(*countOpt);
  return std::nullopt;
}

std::optional<GltfError> ParseSparse(const JsonValue& sparseObj, const GltfLimits& limits,
                                     const GltfBinaryState& state, ParsedAccessor& acc) {
  ParsedSparse sparse;
  if (auto err = ValidateSparseCount(sparseObj, limits, acc, sparse.count)) {
    return err;
  }
  const JsonValue* indVal = sparseObj.find("indices");
  const JsonValue* valVal = sparseObj.find("values");
  if (indVal == nullptr || !indVal->isObject() || valVal == nullptr || !valVal->isObject()) {
    return GltfError{GltfError::Code::InvalidSparseAccessor,
                     "sparse requires indices and values objects"};
  }
  if (auto err = ParseSparseIndicesObject(*indVal, sparse.count, state, sparse)) {
    return err;
  }
  if (auto err = ParseSparseValuesObject(*valVal, acc, state, sparse)) {
    return err;
  }
  if (auto err = ValidateSparseIndicesMonotonic(state, acc, sparse)) {
    return err;
  }
  acc.sparse = sparse;
  return std::nullopt;
}

bool CheckStridedAccessorBounds(const ParsedBufferView& bv, std::uint64_t byteOffset,
                                const ParsedAccessor& acc) {
  std::uint64_t absOffset = 0u;
  if (byteOffset > bv.byteLength || !CheckedAdd(bv.byteOffset, byteOffset, absOffset)) {
    return false;
  }
  if ((byteOffset % acc.componentSize) != 0u || (absOffset % acc.componentSize) != 0u) {
    return false;
  }
  const std::uint64_t elemSize =
      static_cast<std::uint64_t>(acc.componentSize) * static_cast<std::uint64_t>(acc.numComponents);
  const std::uint64_t stride = (bv.byteStride != 0u) ? bv.byteStride : elemSize;
  if (stride < elemSize) {
    return false;
  }
  if (acc.count == 0u) {
    return true;
  }
  std::uint64_t spanBytes = 0u;
  std::uint64_t lastOff = 0u;
  std::uint64_t endByte = 0u;
  return CheckedMul(acc.count - 1u, stride, spanBytes) &&
         CheckedAdd(byteOffset, spanBytes, lastOff) && CheckedAdd(lastOff, elemSize, endByte) &&
         endByte <= bv.byteLength;
}

std::optional<GltfError> ValidateAccessorBufferViewRange(const JsonValue& accObj,
                                                         const GltfBinaryState& state,
                                                         ParsedAccessor& acc) {
  const JsonValue* bvVal = accObj.find("bufferView");
  if (bvVal == nullptr) {
    if (accObj.contains("byteOffset")) {
      return GltfError{GltfError::Code::InvalidAccessor,
                       "Accessor byteOffset requires a bufferView"};
    }
    return std::nullopt;
  }
  const auto bvOpt = bvVal->toUInt64();
  const auto offOpt = ReadOptionalByteOffset(accObj);
  if (!bvOpt.has_value() || !offOpt.has_value() || *bvOpt >= state.bufferViews.size()) {
    return GltfError{GltfError::Code::InvalidAccessor,
                     "Accessor bufferView or byteOffset is invalid"};
  }
  const ParsedBufferView& bv = state.bufferViews[static_cast<std::size_t>(*bvOpt)];
  if (!CheckStridedAccessorBounds(bv, *offOpt, acc)) {
    return GltfError{GltfError::Code::InvalidAccessor,
                     "Accessor alignment, stride, or range exceeds bufferView"};
  }
  acc.bufferViewIndex = static_cast<std::size_t>(*bvOpt);
  acc.byteOffset = static_cast<std::size_t>(*offOpt);
  return std::nullopt;
}

std::optional<GltfError> ParseAccessorNormalizedFlag(const JsonValue& accObj, ParsedAccessor& acc) {
  const JsonValue* normVal = accObj.find("normalized");
  if (normVal == nullptr) {
    return std::nullopt;
  }
  const bool* b = normVal->asBool();
  if (b == nullptr) {
    return GltfError{GltfError::Code::InvalidAccessor, "Accessor normalized must be a bool"};
  }
  if (*b && (acc.componentType == kCompFloat || acc.componentType == kCompUInt)) {
    return GltfError{GltfError::Code::InvalidAccessor,
                     "normalized=true is invalid for FLOAT or UNSIGNED_INT"};
  }
  acc.normalized = *b;
  return std::nullopt;
}

std::optional<GltfError> ParseAccessorHeader(const JsonValue& accObj, ParsedAccessor& outAcc) {
  if (!accObj.isObject()) {
    return GltfError{GltfError::Code::InvalidAccessor, "Accessor entry must be an object"};
  }
  const auto ctOpt = ReadUInt64Field(accObj, "componentType");
  const auto countOpt = ReadUInt64Field(accObj, "count");
  const JsonValue* typeVal = accObj.find("type");
  if (!ctOpt.has_value() || !countOpt.has_value() || typeVal == nullptr || !typeVal->isString()) {
    return GltfError{GltfError::Code::InvalidAccessor,
                     "Accessor missing componentType, count, or type"};
  }
  const auto compSizeOpt = ComponentByteSize(static_cast<std::uint32_t>(*ctOpt));
  const auto numCompOpt = TypeComponentCount(*typeVal->asString());
  if (!compSizeOpt.has_value() || !numCompOpt.has_value()) {
    return GltfError{GltfError::Code::InvalidAccessor, "Unsupported accessor componentType/type"};
  }
  if (*countOpt > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
    return GltfError{GltfError::Code::LimitExceeded, "Accessor count overflows size_t"};
  }
  outAcc.componentType = static_cast<std::uint32_t>(*ctOpt);
  outAcc.componentSize = *compSizeOpt;
  outAcc.numComponents = *numCompOpt;
  outAcc.count = static_cast<std::size_t>(*countOpt);
  return std::nullopt;
}

std::optional<GltfError> ParseOneAccessor(const JsonValue& accObj, const GltfLimits& limits,
                                          const GltfBinaryState& state, ParsedAccessor& outAcc) {
  if (auto err = ParseAccessorHeader(accObj, outAcc)) {
    return err;
  }
  if (auto err = ParseAccessorNormalizedFlag(accObj, outAcc)) {
    return err;
  }
  if (auto err = ValidateAccessorBufferViewRange(accObj, state, outAcc)) {
    return err;
  }
  if (const JsonValue* sparseVal = accObj.find("sparse")) {
    return ParseSparse(*sparseVal, limits, state, outAcc);
  }
  return std::nullopt;
}

std::optional<GltfError> ReadBaseFloats(const GltfBinaryState& state, const ParsedAccessor& acc,
                                        std::vector<float>& out) {
  if (!acc.bufferViewIndex.has_value()) {
    return std::nullopt;
  }
  const auto span = GetBufferViewSpan(state, *acc.bufferViewIndex);
  const ParsedBufferView& bv = state.bufferViews[*acc.bufferViewIndex];
  const std::size_t elemSize =
      static_cast<std::size_t>(acc.componentSize) * static_cast<std::size_t>(acc.numComponents);
  const std::size_t stride = (bv.byteStride != 0u) ? bv.byteStride : elemSize;
  for (std::size_t i = 0u; i < acc.count; ++i) {
    const std::uint8_t* elemPtr = span->data() + acc.byteOffset + i * stride;
    for (std::uint32_t c = 0u; c < acc.numComponents; ++c) {
      const auto fOpt =
          ReadScalarAsFloat(elemPtr + c * acc.componentSize, acc.componentType, acc.normalized);
      if (!fOpt.has_value()) {
        return GltfError{GltfError::Code::NonFiniteValue, "Non-finite value in float accessor"};
      }
      out[i * acc.numComponents + c] = *fOpt;
    }
  }
  return std::nullopt;
}

std::optional<GltfError> ApplySparseFloats(const GltfBinaryState& state, const ParsedAccessor& acc,
                                           std::vector<float>& out) {
  if (!acc.sparse.has_value()) {
    return std::nullopt;
  }
  const ParsedSparse& sparse = *acc.sparse;
  const auto idxSpan = GetBufferViewSpan(state, sparse.indicesBufferView);
  const auto valSpan = GetBufferViewSpan(state, sparse.valuesBufferView);
  const std::size_t idxSize = *ComponentByteSize(sparse.indicesComponentType);
  const std::size_t elemSize =
      static_cast<std::size_t>(acc.componentSize) * static_cast<std::size_t>(acc.numComponents);
  for (std::size_t i = 0u; i < sparse.count; ++i) {
    const std::uint32_t targetIndex = *ReadUnsignedIntAt(
        idxSpan->data() + sparse.indicesByteOffset + i * idxSize, sparse.indicesComponentType);
    const std::uint8_t* elemPtr = valSpan->data() + sparse.valuesByteOffset + i * elemSize;
    for (std::uint32_t c = 0u; c < acc.numComponents; ++c) {
      const auto fOpt =
          ReadScalarAsFloat(elemPtr + c * acc.componentSize, acc.componentType, acc.normalized);
      if (!fOpt.has_value()) {
        return GltfError{GltfError::Code::NonFiniteValue, "Non-finite sparse float value"};
      }
      out[static_cast<std::size_t>(targetIndex) * acc.numComponents + c] = *fOpt;
    }
  }
  return std::nullopt;
}

void ApplySparseIndices(const GltfBinaryState& state, const ParsedAccessor& acc,
                        std::vector<std::uint32_t>& out) {
  if (!acc.sparse.has_value()) {
    return;
  }
  const ParsedSparse& sp = *acc.sparse;
  const auto idxSpan = GetBufferViewSpan(state, sp.indicesBufferView);
  const auto valSpan = GetBufferViewSpan(state, sp.valuesBufferView);
  const std::size_t idxSize = *ComponentByteSize(sp.indicesComponentType);
  for (std::size_t i = 0u; i < sp.count; ++i) {
    const std::uint32_t dst = *ReadUnsignedIntAt(
        idxSpan->data() + sp.indicesByteOffset + i * idxSize, sp.indicesComponentType);
    const std::uint32_t val = *ReadUnsignedIntAt(
        valSpan->data() + sp.valuesByteOffset + i * acc.componentSize, acc.componentType);
    out[dst] = val;
  }
}

void ApplySparseJoints(const GltfBinaryState& state, const ParsedAccessor& acc,
                       std::vector<std::array<std::uint16_t, 4>>& out) {
  if (!acc.sparse.has_value()) {
    return;
  }
  const ParsedSparse& sp = *acc.sparse;
  const auto idxSpan = GetBufferViewSpan(state, sp.indicesBufferView);
  const auto valSpan = GetBufferViewSpan(state, sp.valuesBufferView);
  const std::size_t idxSize = *ComponentByteSize(sp.indicesComponentType);
  const std::size_t elemSize = static_cast<std::size_t>(acc.componentSize) * 4u;
  for (std::size_t i = 0u; i < sp.count; ++i) {
    const std::uint32_t dst = *ReadUnsignedIntAt(
        idxSpan->data() + sp.indicesByteOffset + i * idxSize, sp.indicesComponentType);
    const std::uint8_t* ptr = valSpan->data() + sp.valuesByteOffset + i * elemSize;
    for (std::size_t c = 0u; c < 4u; ++c) {
      out[dst][c] = static_cast<std::uint16_t>(
          *ReadUnsignedIntAt(ptr + c * acc.componentSize, acc.componentType));
    }
  }
}

}  // namespace

std::optional<GltfError> ParseBinaryResources(
    const JsonValue& root, std::optional<std::span<const std::uint8_t>> glbBinChunk,
    const GltfLoadOptions& options, GltfBinaryState& outState) {
  if (auto err = ParseBuffers(root, glbBinChunk, options, outState)) {
    return err;
  }
  if (auto err = ParseBufferViews(root, options.limits, outState)) {
    return err;
  }
  const JsonValue* accVal = root.find("accessors");
  if (accVal == nullptr) {
    return std::nullopt;
  }
  const JsonValue::Array* arr = accVal->asArray();
  if (arr == nullptr) {
    return GltfError{GltfError::Code::InvalidAccessor, "accessors must be an array"};
  }
  if (arr->size() > options.limits.maxAccessors) {
    return GltfError{GltfError::Code::LimitExceeded, "Accessor count exceeds maxAccessors"};
  }
  outState.accessors.reserve(arr->size());
  for (const JsonValue& item : *arr) {
    ParsedAccessor acc;
    if (auto err = ParseOneAccessor(item, options.limits, outState, acc)) {
      return err;
    }
    outState.accessors.push_back(acc);
  }
  return std::nullopt;
}

std::optional<std::span<const std::uint8_t>> GetBufferViewSpan(const GltfBinaryState& state,
                                                               std::size_t bufferViewIndex) {
  if (bufferViewIndex >= state.bufferViews.size()) {
    return std::nullopt;
  }
  const ParsedBufferView& bv = state.bufferViews[bufferViewIndex];
  const ParsedBuffer& buf = state.buffers[bv.bufferIndex];
  return std::span<const std::uint8_t>(buf.bytes.data() + bv.byteOffset, bv.byteLength);
}

std::optional<GltfError> ReadAccessorAsFloats(const GltfBinaryState& state,
                                              std::size_t accessorIndex,
                                              std::uint32_t expectedComponents,
                                              bool allowNormalizedInt, std::vector<float>& out) {
  if (accessorIndex >= state.accessors.size()) {
    return GltfError{GltfError::Code::InvalidAccessor, "Accessor index out of range"};
  }
  const ParsedAccessor& acc = state.accessors[accessorIndex];
  if (acc.numComponents != expectedComponents ||
      !IsAllowedFloatComponentType(acc, allowNormalizedInt)) {
    return GltfError{GltfError::Code::InvalidAccessor,
                     "Unsupported float accessor type or componentType"};
  }
  if (acc.count > std::numeric_limits<std::size_t>::max() / acc.numComponents) {
    return GltfError{GltfError::Code::LimitExceeded, "Accessor element count overflows size_t"};
  }
  out.assign(acc.count * static_cast<std::size_t>(acc.numComponents), 0.0f);
  if (auto err = ReadBaseFloats(state, acc, out)) {
    return err;
  }
  return ApplySparseFloats(state, acc, out);
}

std::optional<GltfError> ReadAccessorAsIndices(const GltfBinaryState& state,
                                               std::size_t accessorIndex,
                                               std::size_t maxVertexCount,
                                               std::vector<std::uint32_t>& out) {
  if (accessorIndex >= state.accessors.size()) {
    return GltfError{GltfError::Code::InvalidAccessor, "Index accessor out of range"};
  }
  const ParsedAccessor& acc = state.accessors[accessorIndex];
  if (acc.numComponents != 1u || !IsUnsignedIndexType(acc.componentType)) {
    return GltfError{GltfError::Code::InvalidAccessor,
                     "Index accessor must be unsigned integer SCALAR"};
  }
  out.assign(acc.count, 0u);
  if (acc.bufferViewIndex.has_value()) {
    const auto span = GetBufferViewSpan(state, *acc.bufferViewIndex);
    const ParsedBufferView& bv = state.bufferViews[*acc.bufferViewIndex];
    const std::size_t stride = (bv.byteStride != 0u) ? bv.byteStride : acc.componentSize;
    for (std::size_t i = 0u; i < acc.count; ++i) {
      out[i] = *ReadUnsignedIntAt(span->data() + acc.byteOffset + i * stride, acc.componentType);
    }
  }
  ApplySparseIndices(state, acc, out);
  for (const std::uint32_t idx : out) {
    if (idx >= maxVertexCount) {
      return GltfError{GltfError::Code::InvalidMesh, "Primitive index out of vertex bounds"};
    }
  }
  return std::nullopt;
}

std::optional<GltfError> ReadAccessorAsJoints(const GltfBinaryState& state,
                                              std::size_t accessorIndex,
                                              std::vector<std::array<std::uint16_t, 4>>& out) {
  if (accessorIndex >= state.accessors.size()) {
    return GltfError{GltfError::Code::InvalidAccessor, "Joints accessor out of range"};
  }
  const ParsedAccessor& acc = state.accessors[accessorIndex];
  if (acc.numComponents != 4u ||
      (acc.componentType != kCompUByte && acc.componentType != kCompUShort)) {
    return GltfError{GltfError::Code::InvalidAccessor,
                     "JOINTS_0 accessor must be VEC4 UNSIGNED_BYTE or UNSIGNED_SHORT"};
  }
  out.assign(acc.count, std::array<std::uint16_t, 4>{0, 0, 0, 0});
  if (acc.bufferViewIndex.has_value()) {
    const auto span = GetBufferViewSpan(state, *acc.bufferViewIndex);
    const ParsedBufferView& bv = state.bufferViews[*acc.bufferViewIndex];
    const std::size_t elemSize = static_cast<std::size_t>(acc.componentSize) * 4u;
    const std::size_t stride = (bv.byteStride != 0u) ? bv.byteStride : elemSize;
    for (std::size_t i = 0u; i < acc.count; ++i) {
      const std::uint8_t* ptr = span->data() + acc.byteOffset + i * stride;
      for (std::size_t c = 0u; c < 4u; ++c) {
        out[i][c] = static_cast<std::uint16_t>(
            *ReadUnsignedIntAt(ptr + c * acc.componentSize, acc.componentType));
      }
    }
  }
  ApplySparseJoints(state, acc, out);
  return std::nullopt;
}

std::optional<GltfError> ReadAccessorAsMat4s(const GltfBinaryState& state,
                                             std::size_t accessorIndex, std::vector<Mat4f>& out) {
  std::vector<float> flat;
  if (auto err = ReadAccessorAsFloats(state, accessorIndex, 16u, false, flat)) {
    return err;
  }
  const std::size_t count = flat.size() / 16u;
  out.resize(count);
  for (std::size_t i = 0u; i < count; ++i) {
    std::memcpy(out[i].m.data(), flat.data() + i * 16u, 16u * sizeof(float));
  }
  return std::nullopt;
}

}  // namespace donner::engine::details
