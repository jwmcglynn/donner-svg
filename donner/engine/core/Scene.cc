#include "donner/engine/core/Scene.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "donner/base/ParseDiagnostic.h"
#include "donner/base/json/JsonParser.h"
#include "donner/base/json/JsonSerializer.h"
#include "donner/base/parser/LineOffsets.h"
#include "donner/base/parser/NumberParser.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLEscape.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLParser.h"

namespace donner::engine {
namespace {

constexpr std::string_view kSvgNamespaceUri = "http://www.w3.org/2000/svg";
constexpr std::string_view kDefaultEnginePrefix = "engine";

FileOffset OffsetWithLineInfo(std::string_view source, const parser::LineOffsets& lineOffsets,
                              size_t offset) {
  const size_t clamped = std::min(offset, source.size());
  const size_t line = lineOffsets.offsetToLine(clamped);
  const size_t lineStart = lineOffsets.lineOffset(line);
  return FileOffset::OffsetWithLineInfo(clamped, FileOffset::LineInfo{line, clamped - lineStart});
}

ParseDiagnostic MakeErrorAt(std::string_view source, const parser::LineOffsets& lineOffsets,
                            size_t offset, std::string_view message) {
  return ParseDiagnostic::Error(RcString(message), OffsetWithLineInfo(source, lineOffsets, offset));
}

ParseDiagnostic MakeErrorZero(std::string_view message) {
  return ParseDiagnostic::Error(RcString(message),
                                FileOffset::OffsetWithLineInfo(0, FileOffset::LineInfo{1, 0}));
}

std::string FormatDouble(double value) {
  if (value == 0.0) {
    value = 0.0;
  }
  return std::format("{}", value);
}

bool IsFiniteTransform2D(const Transform2D& t) {
  return std::isfinite(t.position.x) && std::isfinite(t.position.y) &&
         std::isfinite(t.rotationRadians) && std::isfinite(t.scale.x) && std::isfinite(t.scale.y);
}

bool IsFiniteTransform3D(const Transform3D& t) {
  return std::isfinite(t.position.x) && std::isfinite(t.position.y) &&
         std::isfinite(t.position.z) && std::isfinite(t.rotation.x) &&
         std::isfinite(t.rotation.y) && std::isfinite(t.rotation.z) &&
         std::isfinite(t.rotation.w) && std::isfinite(t.scale.x) && std::isfinite(t.scale.y) &&
         std::isfinite(t.scale.z);
}

bool IsValidXmlSimpleName(std::string_view name) {
  if (name.empty()) {
    return false;
  }
  auto isStart = [](unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
  };
  auto isChar = [&](unsigned char c) {
    return isStart(c) || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == ':';
  };
  if (!isStart(static_cast<unsigned char>(name[0]))) {
    return false;
  }
  for (size_t i = 1; i < name.size(); ++i) {
    if (!isChar(static_cast<unsigned char>(name[i]))) {
      return false;
    }
  }
  return true;
}

bool ParseStrictUInt64(std::string_view text, uint64_t& out) {
  if (text.empty()) {
    return false;
  }
  for (char c : text) {
    if (c < '0' || c > '9') {
      return false;
    }
  }
  uint64_t value = 0;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc() || ptr != text.data() + text.size()) {
    return false;
  }
  out = value;
  return true;
}

bool ParseDoubleList(std::string_view text, size_t expectedCount, std::vector<double>& out) {
  out.clear();
  out.reserve(expectedCount);
  size_t pos = 0;
  auto skipSep = [&]() {
    while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\r' ||
                                 text[pos] == '\n' || text[pos] == ',')) {
      ++pos;
    }
  };
  skipSep();
  while (pos < text.size()) {
    ParseResult<parser::NumberParser::Result> parsed =
        parser::NumberParser::Parse(text.substr(pos));
    if (parsed.hasError() || !std::isfinite(parsed.result().number)) {
      return false;
    }
    out.push_back(parsed.result().number);
    pos += parsed.result().consumedChars;
    skipSep();
    if (out.size() > expectedCount) {
      return false;
    }
  }
  return out.size() == expectedCount;
}

bool ParseDoubleArray(const json::JsonValue& value, size_t expectedCount,
                      std::vector<double>& out) {
  const json::JsonValue::Array* arr = value.asArray();
  if (arr == nullptr || arr->size() != expectedCount) {
    return false;
  }
  out.clear();
  out.reserve(expectedCount);
  for (const json::JsonValue& elem : *arr) {
    const std::optional<double> num = elem.toDouble();
    if (!num.has_value() || !std::isfinite(*num)) {
      return false;
    }
    out.push_back(*num);
  }
  return true;
}

json::JsonLimits MakeJsonLimits(const SceneLimits& limits) {
  json::JsonLimits jsonLimits;
  jsonLimits.maxBytes = limits.maxBytes;
  jsonLimits.maxDepth = std::min<size_t>(limits.maxDepth + 16u, 256u);
  jsonLimits.maxStringBytes = limits.maxStringBytes;
  jsonLimits.maxTotalStringBytes = std::max(limits.maxBytes, limits.maxStringBytes);
  jsonLimits.duplicateKeys = json::DuplicateKeyPolicy::Reject;
  return jsonLimits;
}

/// Validates structural invariants of a scene (IDs, parents, cycles, depth, counts, finite math).
std::optional<std::string> ValidateSceneStructure(const Scene& scene, const SceneLimits& limits) {
  if (scene.version != kSceneSchemaVersion) {
    return std::format("unsupported scene version {}, expected {}", scene.version,
                       kSceneSchemaVersion);
  }
  if (scene.name.size() > limits.maxNameLength) {
    return "scene name exceeds maximum length";
  }
  if (scene.entities.size() > limits.maxEntities) {
    return "scene exceeds maximum entity count";
  }

  std::unordered_map<uint64_t, size_t> idToIndex;
  idToIndex.reserve(scene.entities.size());
  for (size_t i = 0; i < scene.entities.size(); ++i) {
    const SceneEntity& entity = scene.entities[i];
    if (!entity.id.isValid()) {
      return "entity has invalid stable id 0";
    }
    if (!idToIndex.emplace(entity.id.value, i).second) {
      return std::format("duplicate entity stable id {}", entity.id.value);
    }
    if (entity.name.size() > limits.maxNameLength) {
      return std::format("entity {} name exceeds maximum length", entity.id.value);
    }
    if (entity.transform2d.has_value() && !IsFiniteTransform2D(*entity.transform2d)) {
      return std::format("entity {} has non-finite 2D transform", entity.id.value);
    }
    if (entity.transform3d.has_value() && !IsFiniteTransform3D(*entity.transform3d)) {
      return std::format("entity {} has non-finite 3D transform", entity.id.value);
    }
    if (entity.components.size() > limits.maxComponentsPerEntity) {
      return std::format("entity {} exceeds maximum component count", entity.id.value);
    }
    for (const auto& [compName, props] : entity.components) {
      if (compName.empty() || compName.size() > limits.maxNameLength) {
        return std::format("entity {} has invalid component name", entity.id.value);
      }
      if (props.size() > limits.maxPropertiesPerComponent) {
        return std::format("entity {} component '{}' exceeds maximum property count",
                           entity.id.value, compName);
      }
      for (const auto& [propName, propVal] : props) {
        if (propName.empty() || propName.size() > limits.maxNameLength) {
          return std::format("entity {} component '{}' has invalid property name", entity.id.value,
                             compName);
        }
        if (const double* f = propVal.asFloat(); f != nullptr && !std::isfinite(*f)) {
          return std::format("entity {} component '{}' property '{}' is non-finite",
                             entity.id.value, compName, propName);
        }
      }
    }
    if (entity.prefab.has_value()) {
      if (entity.prefab->source.empty() || entity.prefab->source.size() > limits.maxStringBytes) {
        return std::format("entity {} has invalid prefab source", entity.id.value);
      }
      if (entity.prefab->overrides.size() > limits.maxPrefabOverrides) {
        return std::format("entity {} exceeds maximum prefab override count", entity.id.value);
      }
    }
    if (entity.svgAttributes.size() > limits.maxSvgAttributesPerEntity) {
      return std::format("entity {} exceeds maximum SVG attribute count", entity.id.value);
    }
    if (scene.format == SceneFormat::Svg) {
      if (!IsValidXmlSimpleName(entity.svgTag)) {
        return std::format("entity {} has invalid SVG tag name '{}'", entity.id.value,
                           entity.svgTag);
      }
      for (const auto& [attrName, attrVal] : entity.svgAttributes) {
        if (!IsValidXmlSimpleName(attrName)) {
          return std::format("entity {} has invalid SVG attribute name '{}'", entity.id.value,
                             attrName);
        }
        if (attrVal.size() > limits.maxStringBytes) {
          return std::format("entity {} SVG attribute '{}' exceeds maximum string length",
                             entity.id.value, attrName);
        }
      }
    }
  }

  // Validate parent references, cycles, and depth.
  for (const SceneEntity& entity : scene.entities) {
    size_t depth = 1;
    std::optional<StableId> currentParent = entity.parent;
    while (currentParent.has_value()) {
      const auto it = idToIndex.find(currentParent->value);
      if (it == idToIndex.end()) {
        return std::format("entity {} references unknown parent {}", entity.id.value,
                           currentParent->value);
      }
      if (currentParent->value == entity.id.value) {
        return std::format("entity {} has a parent cycle", entity.id.value);
      }
      if (++depth > limits.maxDepth) {
        return std::format("entity {} exceeds maximum depth {}", entity.id.value, limits.maxDepth);
      }
      currentParent = scene.entities[it->second].parent;
    }
  }

  return std::nullopt;
}

bool PrefabOverrideLess(const PrefabOverride& a, const PrefabOverride& b) {
  if (a.target != b.target) {
    return a.target < b.target;
  }
  if (a.component != b.component) {
    return a.component < b.component;
  }
  if (a.property != b.property) {
    return a.property < b.property;
  }
  return a.remove < b.remove;
}

// ============================================================================
// JSON serialization & parsing
// ============================================================================

json::JsonValue Transform2DToJson(const Transform2D& t) {
  json::JsonValue obj = json::JsonValue::MakeObject();
  json::JsonValue::Array pos;
  pos.emplace_back(t.position.x == 0.0 ? 0.0 : t.position.x);
  pos.emplace_back(t.position.y == 0.0 ? 0.0 : t.position.y);
  obj.set("position", json::JsonValue(std::move(pos)));
  obj.set("rotation", json::JsonValue(t.rotationRadians == 0.0 ? 0.0 : t.rotationRadians));
  json::JsonValue::Array scale;
  scale.emplace_back(t.scale.x == 0.0 ? 0.0 : t.scale.x);
  scale.emplace_back(t.scale.y == 0.0 ? 0.0 : t.scale.y);
  obj.set("scale", json::JsonValue(std::move(scale)));
  return obj;
}

json::JsonValue Transform3DToJson(const Transform3D& t) {
  json::JsonValue obj = json::JsonValue::MakeObject();
  json::JsonValue::Array pos;
  pos.emplace_back(t.position.x == 0.0 ? 0.0 : t.position.x);
  pos.emplace_back(t.position.y == 0.0 ? 0.0 : t.position.y);
  pos.emplace_back(t.position.z == 0.0 ? 0.0 : t.position.z);
  obj.set("position", json::JsonValue(std::move(pos)));

  json::JsonValue::Array rot;
  rot.emplace_back(t.rotation.x == 0.0 ? 0.0 : t.rotation.x);
  rot.emplace_back(t.rotation.y == 0.0 ? 0.0 : t.rotation.y);
  rot.emplace_back(t.rotation.z == 0.0 ? 0.0 : t.rotation.z);
  rot.emplace_back(t.rotation.w == 0.0 ? 0.0 : t.rotation.w);
  obj.set("rotation", json::JsonValue(std::move(rot)));

  json::JsonValue::Array scale;
  scale.emplace_back(t.scale.x == 0.0 ? 0.0 : t.scale.x);
  scale.emplace_back(t.scale.y == 0.0 ? 0.0 : t.scale.y);
  scale.emplace_back(t.scale.z == 0.0 ? 0.0 : t.scale.z);
  obj.set("scale", json::JsonValue(std::move(scale)));
  return obj;
}

json::JsonValue PropertyMapToJson(const PropertyMap& props) {
  json::JsonValue obj = json::JsonValue::MakeObject();
  for (const auto& [k, v] : props) {
    obj.set(k, v);
  }
  return obj;
}

bool ParseTransform2DFromJson(const json::JsonValue& val, Transform2D& out) {
  const json::JsonValue::Object* obj = val.asObject();
  if (obj == nullptr) {
    return false;
  }
  Transform2D result;
  for (const auto& member : *obj) {
    std::vector<double> nums;
    if (member.key == "position") {
      if (!ParseDoubleArray(member.value, 2, nums)) {
        return false;
      }
      result.position = Vector2d(nums[0], nums[1]);
    } else if (member.key == "rotation") {
      const std::optional<double> r = member.value.toDouble();
      if (!r.has_value() || !std::isfinite(*r)) {
        return false;
      }
      result.rotationRadians = *r;
    } else if (member.key == "scale") {
      if (!ParseDoubleArray(member.value, 2, nums)) {
        return false;
      }
      result.scale = Vector2d(nums[0], nums[1]);
    } else {
      return false;
    }
  }
  out = result;
  return true;
}

bool ParseTransform3DFromJson(const json::JsonValue& val, Transform3D& out) {
  const json::JsonValue::Object* obj = val.asObject();
  if (obj == nullptr) {
    return false;
  }
  Transform3D result;
  for (const auto& member : *obj) {
    std::vector<double> nums;
    if (member.key == "position") {
      if (!ParseDoubleArray(member.value, 3, nums)) {
        return false;
      }
      result.position = {nums[0], nums[1], nums[2]};
    } else if (member.key == "rotation") {
      if (!ParseDoubleArray(member.value, 4, nums)) {
        return false;
      }
      result.rotation = {nums[0], nums[1], nums[2], nums[3]};
    } else if (member.key == "scale") {
      if (!ParseDoubleArray(member.value, 3, nums)) {
        return false;
      }
      result.scale = {nums[0], nums[1], nums[2]};
    } else {
      return false;
    }
  }
  out = result;
  return true;
}

/// Best-effort byte offset locator in already-validated JSON text so semantic diagnostics report
/// accurate line and column numbers.
size_t FindJsonKeyOffset(std::string_view source, std::string_view key, size_t startFrom = 0) {
  const std::string needle = "\"" + std::string(key) + "\"";
  size_t pos = startFrom;
  while (pos < source.size()) {
    const size_t found = source.find(needle, pos);
    if (found == std::string_view::npos) {
      return startFrom;
    }
    size_t after = found + needle.size();
    while (after < source.size() && (source[after] == ' ' || source[after] == '\t' ||
                                     source[after] == '\r' || source[after] == '\n')) {
      ++after;
    }
    if (after < source.size() && source[after] == ':') {
      return found;
    }
    pos = found + 1;
  }
  return startFrom;
}

/// Finds the byte offsets of each element in the top-level `"entities"` array.
std::vector<size_t> LocateJsonEntitiesOffsets(std::string_view source) {
  std::vector<size_t> offsets;
  const size_t entitiesKey = FindJsonKeyOffset(source, "entities", 0);
  size_t pos = source.find('[', entitiesKey);
  if (pos == std::string_view::npos) {
    return offsets;
  }
  ++pos;
  int depth = 0;
  bool inString = false;
  bool escaped = false;
  for (; pos < source.size(); ++pos) {
    const char c = source[pos];
    if (inString) {
      if (escaped) {
        escaped = false;
      } else if (c == '\\') {
        escaped = true;
      } else if (c == '"') {
        inString = false;
      }
      continue;
    }
    if (c == '"') {
      inString = true;
    } else if (c == '{') {
      if (depth == 0) {
        offsets.push_back(pos);
      }
      ++depth;
    } else if (c == '}') {
      --depth;
    } else if (c == '[') {
      ++depth;
    } else if (c == ']') {
      if (depth == 0) {
        break;
      }
      --depth;
    }
  }
  return offsets;
}

ParseResult<std::string> SaveJsonSceneInternal(const Scene& scene) {
  std::vector<const SceneEntity*> sorted;
  sorted.reserve(scene.entities.size());
  for (const SceneEntity& entity : scene.entities) {
    sorted.push_back(&entity);
  }
  std::sort(sorted.begin(), sorted.end(),
            [](const SceneEntity* a, const SceneEntity* b) { return a->id < b->id; });

  json::JsonValue root = json::JsonValue::MakeObject();
  root.set("version", json::JsonValue(static_cast<uint64_t>(scene.version)));
  if (!scene.name.empty()) {
    root.set("name", json::JsonValue(scene.name));
  }

  json::JsonValue::Array entitiesArr;
  entitiesArr.reserve(sorted.size());
  for (const SceneEntity* entity : sorted) {
    json::JsonValue obj = json::JsonValue::MakeObject();
    obj.set("id", json::JsonValue(entity->id.value));
    if (!entity->name.empty()) {
      obj.set("name", json::JsonValue(entity->name));
    }
    if (entity->parent.has_value()) {
      obj.set("parent", json::JsonValue(entity->parent->value));
    }
    if (entity->transform2d.has_value()) {
      obj.set("transform2d", Transform2DToJson(*entity->transform2d));
    }
    if (entity->transform3d.has_value()) {
      obj.set("transform3d", Transform3DToJson(*entity->transform3d));
    }
    if (entity->prefab.has_value()) {
      json::JsonValue prefabObj = json::JsonValue::MakeObject();
      prefabObj.set("source", json::JsonValue(entity->prefab->source));
      if (!entity->prefab->overrides.empty()) {
        std::vector<PrefabOverride> sortedOverrides = entity->prefab->overrides;
        std::sort(sortedOverrides.begin(), sortedOverrides.end(), PrefabOverrideLess);
        json::JsonValue::Array overridesArr;
        overridesArr.reserve(sortedOverrides.size());
        for (const PrefabOverride& ov : sortedOverrides) {
          json::JsonValue ovObj = json::JsonValue::MakeObject();
          ovObj.set("target", json::JsonValue(ov.target));
          ovObj.set("component", json::JsonValue(ov.component));
          if (!ov.property.empty()) {
            ovObj.set("property", json::JsonValue(ov.property));
          }
          if (ov.remove) {
            ovObj.set("remove", json::JsonValue(true));
          } else {
            ovObj.set("value", ov.value);
          }
          overridesArr.push_back(std::move(ovObj));
        }
        prefabObj.set("overrides", json::JsonValue(std::move(overridesArr)));
      }
      obj.set("prefab", std::move(prefabObj));
    }
    if (!entity->components.empty()) {
      json::JsonValue compsObj = json::JsonValue::MakeObject();
      for (const auto& [compName, props] : entity->components) {
        compsObj.set(compName, PropertyMapToJson(props));
      }
      obj.set("components", std::move(compsObj));
    }
    entitiesArr.push_back(std::move(obj));
  }
  root.set("entities", json::JsonValue(std::move(entitiesArr)));

  std::string out =
      json::SerializeJson(root, json::JsonSerializeOptions{.indent = 2, .sortObjectKeys = true});
  out.push_back('\n');
  return out;
}

// ============================================================================
// SVG serialization & parsing
// ============================================================================

bool AppendEscapedXmlAttr(std::string& out, std::string_view name, std::string_view value) {
  const std::optional<RcString> escaped = xml::EscapeAttributeValue(value, '"');
  if (!escaped.has_value()) {
    return false;
  }
  out.push_back(' ');
  out.append(name);
  out.append("=\"");
  out.append(std::string_view(*escaped));
  out.push_back('"');
  return true;
}

bool WriteSvgEntityRecursive(const Scene& scene, const SceneEntity& entity,
                             const std::unordered_map<uint64_t, std::vector<size_t>>& childrenMap,
                             size_t depth, std::string& out) {
  const std::string indent(depth * 2u, ' ');
  out.append(indent);
  out.push_back('<');
  out.append(entity.svgTag);

  if (!entity.svgId.empty() && !AppendEscapedXmlAttr(out, "id", entity.svgId)) {
    return false;
  }
  if (!AppendEscapedXmlAttr(out, "engine:id", std::to_string(entity.id.value))) {
    return false;
  }
  if (!entity.name.empty() && !AppendEscapedXmlAttr(out, "engine:name", entity.name)) {
    return false;
  }
  if (entity.transform2d.has_value()) {
    const Transform2D& t = *entity.transform2d;
    const std::string posStr = FormatDouble(t.position.x) + " " + FormatDouble(t.position.y);
    if (!AppendEscapedXmlAttr(out, "engine:position", posStr)) {
      return false;
    }
    if (t.rotationRadians != 0.0) {
      if (!AppendEscapedXmlAttr(out, "engine:rotation", FormatDouble(t.rotationRadians))) {
        return false;
      }
    }
    if (t.scale.x != 1.0 || t.scale.y != 1.0) {
      const std::string scaleStr = FormatDouble(t.scale.x) + " " + FormatDouble(t.scale.y);
      if (!AppendEscapedXmlAttr(out, "engine:scale", scaleStr)) {
        return false;
      }
    }
  }
  if (entity.transform3d.has_value()) {
    const Transform3D& t = *entity.transform3d;
    const std::string posStr = FormatDouble(t.position.x) + " " + FormatDouble(t.position.y) + " " +
                               FormatDouble(t.position.z);
    if (!AppendEscapedXmlAttr(out, "engine:position3d", posStr)) {
      return false;
    }
    if (t.rotation != Quaterniond::Identity()) {
      const std::string rotStr = FormatDouble(t.rotation.x) + " " + FormatDouble(t.rotation.y) +
                                 " " + FormatDouble(t.rotation.z) + " " +
                                 FormatDouble(t.rotation.w);
      if (!AppendEscapedXmlAttr(out, "engine:rotation3d", rotStr)) {
        return false;
      }
    }
    if (t.scale != Vector3d::One()) {
      const std::string scaleStr =
          FormatDouble(t.scale.x) + " " + FormatDouble(t.scale.y) + " " + FormatDouble(t.scale.z);
      if (!AppendEscapedXmlAttr(out, "engine:scale3d", scaleStr)) {
        return false;
      }
    }
  }
  if (entity.prefab.has_value()) {
    if (!AppendEscapedXmlAttr(out, "engine:prefab", entity.prefab->source)) {
      return false;
    }
  }
  for (const auto& [attrName, attrVal] : entity.svgAttributes) {
    if (!AppendEscapedXmlAttr(out, attrName, attrVal)) {
      return false;
    }
  }

  const auto kidsIt = childrenMap.find(entity.id.value);
  const bool hasKids = kidsIt != childrenMap.end() && !kidsIt->second.empty();
  const bool hasOverrides = entity.prefab.has_value() && !entity.prefab->overrides.empty();
  if (entity.components.empty() && !hasOverrides && !hasKids) {
    out.append("/>\n");
    return true;
  }

  out.append(">\n");
  const std::string childIndent((depth + 1u) * 2u, ' ');

  for (const auto& [compName, props] : entity.components) {
    out.append(childIndent);
    out.append("<engine:component");
    if (!AppendEscapedXmlAttr(out, "type", compName)) {
      return false;
    }
    if (!props.empty()) {
      const std::string dataJson =
          json::SerializeJson(PropertyMapToJson(props),
                              json::JsonSerializeOptions{.indent = -1, .sortObjectKeys = true});
      if (!AppendEscapedXmlAttr(out, "data", dataJson)) {
        return false;
      }
    }
    out.append("/>\n");
  }

  if (hasOverrides) {
    std::vector<PrefabOverride> sortedOverrides = entity.prefab->overrides;
    std::sort(sortedOverrides.begin(), sortedOverrides.end(), PrefabOverrideLess);
    for (const PrefabOverride& ov : sortedOverrides) {
      out.append(childIndent);
      out.append("<engine:override");
      if (!ov.target.empty() && !AppendEscapedXmlAttr(out, "target", ov.target)) {
        return false;
      }
      if (!AppendEscapedXmlAttr(out, "component", ov.component)) {
        return false;
      }
      if (!ov.property.empty() && !AppendEscapedXmlAttr(out, "property", ov.property)) {
        return false;
      }
      if (ov.remove) {
        out.append(" remove=\"true\"");
      } else {
        const std::string valJson = json::SerializeJson(
            ov.value, json::JsonSerializeOptions{.indent = -1, .sortObjectKeys = true});
        if (!AppendEscapedXmlAttr(out, "value", valJson)) {
          return false;
        }
      }
      out.append("/>\n");
    }
  }

  if (hasKids) {
    for (size_t childIdx : kidsIt->second) {
      if (!WriteSvgEntityRecursive(scene, scene.entities[childIdx], childrenMap, depth + 1u, out)) {
        return false;
      }
    }
  }

  out.append(indent);
  out.append("</");
  out.append(entity.svgTag);
  out.append(">\n");
  return true;
}

ParseResult<std::string> SaveSvgSceneInternal(const Scene& scene) {
  std::string out = "<svg";
  if (!AppendEscapedXmlAttr(out, "xmlns", kSvgNamespaceUri) ||
      !AppendEscapedXmlAttr(out, "xmlns:engine", kEngineNamespaceUri) ||
      !AppendEscapedXmlAttr(out, "engine:version", std::to_string(scene.version))) {
    return MakeErrorZero("failed to encode SVG scene root attributes");
  }
  if (!scene.name.empty() && !AppendEscapedXmlAttr(out, "engine:name", scene.name)) {
    return MakeErrorZero("scene name contains unrepresentable XML characters");
  }
  for (const auto& [attrName, attrVal] : scene.svgRootAttributes) {
    if (!IsValidXmlSimpleName(attrName)) {
      return MakeErrorZero(std::format("invalid SVG root attribute name '{}'", attrName));
    }
    if (!AppendEscapedXmlAttr(out, attrName, attrVal)) {
      return MakeErrorZero(
          std::format("SVG root attribute '{}' contains unrepresentable XML characters", attrName));
    }
  }

  std::vector<size_t> rootIndices;
  std::unordered_map<uint64_t, std::vector<size_t>> childrenMap;
  for (size_t i = 0; i < scene.entities.size(); ++i) {
    const SceneEntity& entity = scene.entities[i];
    if (entity.parent.has_value()) {
      childrenMap[entity.parent->value].push_back(i);
    } else {
      rootIndices.push_back(i);
    }
  }
  auto byId = [&](size_t a, size_t b) { return scene.entities[a].id < scene.entities[b].id; };
  std::sort(rootIndices.begin(), rootIndices.end(), byId);
  for (auto& [parentId, kids] : childrenMap) {
    std::sort(kids.begin(), kids.end(), byId);
  }

  if (rootIndices.empty()) {
    out.append("/>\n");
    return out;
  }

  out.append(">\n");
  for (size_t rootIdx : rootIndices) {
    if (!WriteSvgEntityRecursive(scene, scene.entities[rootIdx], childrenMap, 1u, out)) {
      return MakeErrorZero("entity contains unrepresentable XML characters");
    }
  }
  out.append("</svg>\n");
  return out;
}

size_t NodeOffset(const xml::XMLNode& node) {
  if (const std::optional<SourceRange> openTag = node.getOpeningTagLocation()) {
    if (openTag->start.offset.has_value()) {
      return *openTag->start.offset;
    }
  }
  if (const std::optional<FileOffset> start = node.sourceStartOffset()) {
    if (start->offset.has_value()) {
      return *start->offset;
    }
  }
  return 0;
}

size_t AttrOffset(std::string_view source, const xml::XMLNode& node,
                  const xml::XMLQualifiedNameRef& attrName) {
  if (const std::optional<SourceRange> loc = node.getAttributeLocation(source, attrName)) {
    if (loc->start.offset.has_value()) {
      return *loc->start.offset;
    }
  }
  return NodeOffset(node);
}

size_t AttrValueOffset(std::string_view source, const xml::XMLNode& node,
                       const xml::XMLQualifiedNameRef& attrName) {
  if (const std::optional<SourceRange> loc = node.getAttributeLocation(source, attrName)) {
    if (loc->start.offset.has_value()) {
      const size_t start = *loc->start.offset;
      const size_t end = loc->end.offset.value_or(source.size());
      const size_t quote = source.find_first_of("\"'", start);
      if (quote != std::string_view::npos && quote + 1u <= end) {
        return quote + 1u;
      }
      return start;
    }
  }
  return NodeOffset(node);
}

bool HasEnginePresence(const xml::XMLNode& node, std::string_view enginePrefix) {
  for (const xml::XMLQualifiedNameRef& attr : node.attributes()) {
    if (std::string_view(attr.namespacePrefix) == enginePrefix) {
      return true;
    }
  }
  for (std::optional<xml::XMLNode> child = node.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (child->type() == xml::XMLNode::Type::Element &&
        std::string_view(child->tagName().namespacePrefix) == enginePrefix) {
      return true;
    }
  }
  return false;
}

std::optional<ParseDiagnostic> ParseComponentJsonObject(
    std::string_view svgSource, const parser::LineOffsets& lineOffsets, size_t baseOffset,
    std::string_view jsonText, const SceneLimits& limits, PropertyMap& outProps) {
  if (jsonText.size() > limits.maxStringBytes) {
    return MakeErrorAt(svgSource, lineOffsets, baseOffset,
                       "component data exceeds maximum string size");
  }
  const json::JsonResult parsed = json::ParseJson(jsonText, MakeJsonLimits(limits));
  if (const json::JsonError* err = std::get_if<json::JsonError>(&parsed)) {
    return MakeErrorAt(svgSource, lineOffsets, baseOffset + err->offset,
                       "invalid component JSON data: " + err->message);
  }
  const json::JsonValue& val = std::get<json::JsonValue>(parsed);
  const json::JsonValue::Object* obj = val.asObject();
  if (obj == nullptr) {
    return MakeErrorAt(svgSource, lineOffsets, baseOffset, "component data must be a JSON object");
  }
  if (obj->size() > limits.maxPropertiesPerComponent) {
    return MakeErrorAt(svgSource, lineOffsets, baseOffset,
                       "component exceeds maximum property count");
  }
  for (const auto& member : *obj) {
    if (member.key.empty() || member.key.size() > limits.maxNameLength) {
      return MakeErrorAt(svgSource, lineOffsets, baseOffset, "invalid component property name");
    }
    outProps.emplace(member.key, member.value);
  }
  return std::nullopt;
}

struct SvgParseContext {
  std::string_view source;
  const parser::LineOffsets& lineOffsets;
  std::string enginePrefix;
  const SceneLimits& limits;
  std::unordered_set<uint64_t> seenIds;
  Scene& scene;
};

std::optional<ParseDiagnostic> ParseSvgElementRecursive(SvgParseContext& ctx,
                                                        const xml::XMLNode& node,
                                                        std::optional<StableId> parentId,
                                                        size_t entityDepth) {
  if (node.type() != xml::XMLNode::Type::Element) {
    return std::nullopt;
  }

  const xml::XMLQualifiedName& tag = node.tagName();
  if (std::string_view(tag.namespacePrefix) == ctx.enginePrefix) {
    return MakeErrorAt(ctx.source, ctx.lineOffsets, NodeOffset(node),
                       std::format("unexpected engine element '<{}:{}>' outside an entity",
                                   ctx.enginePrefix, std::string_view(tag.name)));
  }

  if (!HasEnginePresence(node, ctx.enginePrefix)) {
    // Plain SVG art node: recurse in case an annotated entity lives inside a grouping element.
    for (std::optional<xml::XMLNode> child = node.firstChild(); child.has_value();
         child = child->nextSibling()) {
      if (std::optional<ParseDiagnostic> err =
              ParseSvgElementRecursive(ctx, *child, parentId, entityDepth)) {
        return err;
      }
    }
    return std::nullopt;
  }

  if (ctx.scene.entities.size() >= ctx.limits.maxEntities) {
    return MakeErrorAt(ctx.source, ctx.lineOffsets, NodeOffset(node),
                       "scene exceeds maximum entity count");
  }
  if (entityDepth > ctx.limits.maxDepth) {
    return MakeErrorAt(ctx.source, ctx.lineOffsets, NodeOffset(node),
                       "entity exceeds maximum nesting depth");
  }

  SceneEntity entity;
  entity.parent = parentId;
  entity.svgTag = std::string(std::string_view(tag.name));

  const xml::XMLQualifiedNameRef idAttrName(std::string_view(ctx.enginePrefix), "id");
  const std::optional<RcString> idAttr = node.getAttribute(idAttrName);
  if (!idAttr.has_value()) {
    return MakeErrorAt(ctx.source, ctx.lineOffsets, NodeOffset(node),
                       "entity element is missing engine:id");
  }
  uint64_t parsedId = 0;
  if (!ParseStrictUInt64(std::string_view(*idAttr), parsedId) || parsedId == 0) {
    return MakeErrorAt(ctx.source, ctx.lineOffsets, AttrValueOffset(ctx.source, node, idAttrName),
                       "engine:id must be a positive integer");
  }
  if (!ctx.seenIds.insert(parsedId).second) {
    return MakeErrorAt(ctx.source, ctx.lineOffsets, AttrValueOffset(ctx.source, node, idAttrName),
                       std::format("duplicate engine:id {}", parsedId));
  }
  entity.id = StableId{parsedId};

  std::optional<std::string> shorthandComponent;
  std::optional<std::pair<std::string, size_t>> shorthandData;

  for (const xml::XMLQualifiedNameRef& attr : node.attributes()) {
    const std::string_view prefix(attr.namespacePrefix);
    const std::string_view local(attr.name);
    const std::optional<RcString> rawVal = node.getAttribute(attr);
    const std::string_view val =
        rawVal.has_value() ? std::string_view(*rawVal) : std::string_view();
    if (val.size() > ctx.limits.maxStringBytes) {
      return MakeErrorAt(ctx.source, ctx.lineOffsets, AttrValueOffset(ctx.source, node, attr),
                         "attribute value exceeds maximum string size");
    }

    if (prefix == ctx.enginePrefix) {
      if (local == "id") {
        continue;
      } else if (local == "name") {
        if (val.size() > ctx.limits.maxNameLength) {
          return MakeErrorAt(ctx.source, ctx.lineOffsets, AttrValueOffset(ctx.source, node, attr),
                             "engine:name exceeds maximum length");
        }
        entity.name = std::string(val);
      } else if (local == "position") {
        std::vector<double> nums;
        if (!ParseDoubleList(val, 2, nums)) {
          return MakeErrorAt(ctx.source, ctx.lineOffsets, AttrValueOffset(ctx.source, node, attr),
                             "engine:position expects two finite numbers");
        }
        if (!entity.transform2d.has_value()) {
          entity.transform2d = Transform2D{};
        }
        entity.transform2d->position = Vector2d(nums[0], nums[1]);
      } else if (local == "rotation") {
        std::vector<double> nums;
        if (!ParseDoubleList(val, 1, nums)) {
          return MakeErrorAt(ctx.source, ctx.lineOffsets, AttrValueOffset(ctx.source, node, attr),
                             "engine:rotation expects one finite number");
        }
        if (!entity.transform2d.has_value()) {
          entity.transform2d = Transform2D{};
        }
        entity.transform2d->rotationRadians = nums[0];
      } else if (local == "scale") {
        std::vector<double> nums;
        if (!ParseDoubleList(val, 2, nums)) {
          return MakeErrorAt(ctx.source, ctx.lineOffsets, AttrValueOffset(ctx.source, node, attr),
                             "engine:scale expects two finite numbers");
        }
        if (!entity.transform2d.has_value()) {
          entity.transform2d = Transform2D{};
        }
        entity.transform2d->scale = Vector2d(nums[0], nums[1]);
      } else if (local == "position3d") {
        std::vector<double> nums;
        if (!ParseDoubleList(val, 3, nums)) {
          return MakeErrorAt(ctx.source, ctx.lineOffsets, AttrValueOffset(ctx.source, node, attr),
                             "engine:position3d expects three finite numbers");
        }
        if (!entity.transform3d.has_value()) {
          entity.transform3d = Transform3D{};
        }
        entity.transform3d->position = {nums[0], nums[1], nums[2]};
      } else if (local == "rotation3d") {
        std::vector<double> nums;
        if (!ParseDoubleList(val, 4, nums)) {
          return MakeErrorAt(ctx.source, ctx.lineOffsets, AttrValueOffset(ctx.source, node, attr),
                             "engine:rotation3d expects four finite numbers");
        }
        if (!entity.transform3d.has_value()) {
          entity.transform3d = Transform3D{};
        }
        entity.transform3d->rotation = {nums[0], nums[1], nums[2], nums[3]};
      } else if (local == "scale3d") {
        std::vector<double> nums;
        if (!ParseDoubleList(val, 3, nums)) {
          return MakeErrorAt(ctx.source, ctx.lineOffsets, AttrValueOffset(ctx.source, node, attr),
                             "engine:scale3d expects three finite numbers");
        }
        if (!entity.transform3d.has_value()) {
          entity.transform3d = Transform3D{};
        }
        entity.transform3d->scale = {nums[0], nums[1], nums[2]};
      } else if (local == "prefab") {
        if (val.empty()) {
          return MakeErrorAt(ctx.source, ctx.lineOffsets, AttrValueOffset(ctx.source, node, attr),
                             "engine:prefab must not be empty");
        }
        entity.prefab = PrefabRef{std::string(val), {}};
      } else if (local == "component") {
        if (val.empty() || val.size() > ctx.limits.maxNameLength) {
          return MakeErrorAt(ctx.source, ctx.lineOffsets, AttrValueOffset(ctx.source, node, attr),
                             "engine:component must be a non-empty name within length limit");
        }
        shorthandComponent = std::string(val);
      } else if (local == "data") {
        shorthandData = std::make_pair(std::string(val), AttrValueOffset(ctx.source, node, attr));
      } else {
        return MakeErrorAt(ctx.source, ctx.lineOffsets, AttrOffset(ctx.source, node, attr),
                           std::format("unknown engine attribute '{}:{}'", prefix, local));
      }
    } else if (prefix.empty() && local == "id") {
      entity.svgId = std::string(val);
    } else {
      if (entity.svgAttributes.size() >= ctx.limits.maxSvgAttributesPerEntity) {
        return MakeErrorAt(ctx.source, ctx.lineOffsets, AttrOffset(ctx.source, node, attr),
                           "entity exceeds maximum SVG attribute count");
      }
      const std::string fullName =
          prefix.empty() ? std::string(local) : (std::string(prefix) + ":" + std::string(local));
      entity.svgAttributes.emplace(fullName, std::string(val));
    }
  }

  if (shorthandData.has_value() && !shorthandComponent.has_value()) {
    return MakeErrorAt(ctx.source, ctx.lineOffsets, shorthandData->second,
                       "engine:data requires engine:component on the same element");
  }
  if (shorthandComponent.has_value()) {
    PropertyMap props;
    if (shorthandData.has_value()) {
      if (std::optional<ParseDiagnostic> err =
              ParseComponentJsonObject(ctx.source, ctx.lineOffsets, shorthandData->second,
                                       shorthandData->first, ctx.limits, props)) {
        return err;
      }
    }
    entity.components.emplace(*shorthandComponent, std::move(props));
  }

  // First process child `<engine:component>` and `<engine:override>` nodes, collecting child entity
  // nodes to recurse after inserting this entity.
  std::vector<xml::XMLNode> childElementNodes;
  for (std::optional<xml::XMLNode> child = node.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (child->type() != xml::XMLNode::Type::Element) {
      continue;
    }
    const xml::XMLQualifiedName& childTag = child->tagName();
    if (std::string_view(childTag.namespacePrefix) == ctx.enginePrefix) {
      const std::string_view childLocal(childTag.name);
      if (childLocal == "component") {
        if (entity.components.size() >= ctx.limits.maxComponentsPerEntity) {
          return MakeErrorAt(ctx.source, ctx.lineOffsets, NodeOffset(*child),
                             "entity exceeds maximum component count");
        }
        const xml::XMLQualifiedNameRef typeAttr("", "type");
        const std::optional<RcString> typeVal = child->getAttribute(typeAttr);
        if (!typeVal.has_value() || std::string_view(*typeVal).empty() ||
            std::string_view(*typeVal).size() > ctx.limits.maxNameLength) {
          return MakeErrorAt(ctx.source, ctx.lineOffsets, NodeOffset(*child),
                             "engine:component requires a non-empty 'type' attribute");
        }
        const std::string compType{std::string_view(*typeVal)};
        if (entity.components.contains(compType)) {
          return MakeErrorAt(
              ctx.source, ctx.lineOffsets, AttrValueOffset(ctx.source, *child, typeAttr),
              std::format("duplicate component '{}' on entity {}", compType, entity.id.value));
        }
        // Check for unknown attributes on <engine:component>.
        for (const xml::XMLQualifiedNameRef& ca : child->attributes()) {
          if (!std::string_view(ca.namespacePrefix).empty() ||
              (std::string_view(ca.name) != "type" && std::string_view(ca.name) != "data")) {
            return MakeErrorAt(ctx.source, ctx.lineOffsets, AttrOffset(ctx.source, *child, ca),
                               std::format("unknown attribute '{}' on engine:component",
                                           std::string_view(ca.name)));
          }
        }
        PropertyMap props;
        const xml::XMLQualifiedNameRef dataAttr("", "data");
        if (const std::optional<RcString> dataVal = child->getAttribute(dataAttr)) {
          if (std::optional<ParseDiagnostic> err = ParseComponentJsonObject(
                  ctx.source, ctx.lineOffsets, AttrValueOffset(ctx.source, *child, dataAttr),
                  std::string_view(*dataVal), ctx.limits, props)) {
            return err;
          }
        }
        entity.components.emplace(compType, std::move(props));
      } else if (childLocal == "override") {
        if (!entity.prefab.has_value()) {
          return MakeErrorAt(ctx.source, ctx.lineOffsets, NodeOffset(*child),
                             "engine:override is only allowed on an entity with engine:prefab");
        }
        if (entity.prefab->overrides.size() >= ctx.limits.maxPrefabOverrides) {
          return MakeErrorAt(ctx.source, ctx.lineOffsets, NodeOffset(*child),
                             "entity exceeds maximum prefab override count");
        }
        for (const xml::XMLQualifiedNameRef& ca : child->attributes()) {
          const std::string_view aName(ca.name);
          if (!std::string_view(ca.namespacePrefix).empty() ||
              (aName != "target" && aName != "component" && aName != "property" &&
               aName != "value" && aName != "remove")) {
            return MakeErrorAt(ctx.source, ctx.lineOffsets, AttrOffset(ctx.source, *child, ca),
                               std::format("unknown attribute '{}' on engine:override", aName));
          }
        }
        PrefabOverride ov;
        if (const std::optional<RcString> t =
                child->getAttribute(xml::XMLQualifiedNameRef("", "target"))) {
          ov.target = std::string(std::string_view(*t));
        }
        const xml::XMLQualifiedNameRef compAttr("", "component");
        const std::optional<RcString> comp = child->getAttribute(compAttr);
        if (!comp.has_value() || std::string_view(*comp).empty() ||
            std::string_view(*comp).size() > ctx.limits.maxNameLength) {
          return MakeErrorAt(ctx.source, ctx.lineOffsets, NodeOffset(*child),
                             "engine:override requires a non-empty 'component' attribute");
        }
        ov.component = std::string(std::string_view(*comp));
        if (const std::optional<RcString> prop =
                child->getAttribute(xml::XMLQualifiedNameRef("", "property"))) {
          ov.property = std::string(std::string_view(*prop));
        }
        const xml::XMLQualifiedNameRef remAttr("", "remove");
        if (const std::optional<RcString> rem = child->getAttribute(remAttr)) {
          if (std::string_view(*rem) == "true") {
            ov.remove = true;
          } else if (std::string_view(*rem) == "false") {
            ov.remove = false;
          } else {
            return MakeErrorAt(ctx.source, ctx.lineOffsets,
                               AttrValueOffset(ctx.source, *child, remAttr),
                               "engine:override 'remove' must be 'true' or 'false'");
          }
        }
        const xml::XMLQualifiedNameRef valAttr("", "value");
        const std::optional<RcString> valStr = child->getAttribute(valAttr);
        if (ov.remove) {
          if (valStr.has_value()) {
            return MakeErrorAt(ctx.source, ctx.lineOffsets, AttrOffset(ctx.source, *child, valAttr),
                               "engine:override cannot specify both 'remove=\"true\"' and 'value'");
          }
        } else {
          if (!valStr.has_value()) {
            return MakeErrorAt(ctx.source, ctx.lineOffsets, NodeOffset(*child),
                               "engine:override requires 'value' unless remove=\"true\"");
          }
          const json::JsonResult parsed =
              json::ParseJson(std::string_view(*valStr), MakeJsonLimits(ctx.limits));
          if (const json::JsonError* err = std::get_if<json::JsonError>(&parsed)) {
            return MakeErrorAt(ctx.source, ctx.lineOffsets,
                               AttrValueOffset(ctx.source, *child, valAttr) + err->offset,
                               "invalid JSON in engine:override value: " + err->message);
          }
          ov.value = std::get<json::JsonValue>(parsed);
        }
        entity.prefab->overrides.push_back(std::move(ov));
      } else {
        return MakeErrorAt(
            ctx.source, ctx.lineOffsets, NodeOffset(*child),
            std::format("unknown engine element '<{}:{}>'", ctx.enginePrefix, childLocal));
      }
    } else {
      childElementNodes.push_back(*child);
    }
  }

  const StableId thisId = entity.id;
  ctx.scene.entities.push_back(std::move(entity));

  for (const xml::XMLNode& childNode : childElementNodes) {
    if (std::optional<ParseDiagnostic> err =
            ParseSvgElementRecursive(ctx, childNode, thisId, entityDepth + 1u)) {
      return err;
    }
  }

  return std::nullopt;
}

// ============================================================================
// Prefab resolution helpers
// ============================================================================

std::optional<std::string> ApplyOverride(SceneEntity& entity, const PrefabOverride& ov,
                                         const SceneLimits& limits) {
  if (ov.component == "@name") {
    if (ov.remove) {
      entity.name.clear();
      return std::nullopt;
    }
    const std::string* s = ov.value.asString();
    if (s == nullptr || s->size() > limits.maxNameLength) {
      return "override for @name must be a valid string";
    }
    entity.name = *s;
    return std::nullopt;
  }

  if (ov.component == "@transform2d") {
    if (ov.remove) {
      entity.transform2d.reset();
      return std::nullopt;
    }
    if (ov.property.empty()) {
      Transform2D t;
      if (!ParseTransform2DFromJson(ov.value, t)) {
        return "override for @transform2d must be a transform2d object";
      }
      entity.transform2d = t;
      return std::nullopt;
    }
    if (!entity.transform2d.has_value()) {
      entity.transform2d = Transform2D{};
    }
    std::vector<double> nums;
    if (ov.property == "position") {
      if (!ParseDoubleArray(ov.value, 2, nums)) {
        return "override for @transform2d.position expects [x, y]";
      }
      entity.transform2d->position = Vector2d(nums[0], nums[1]);
    } else if (ov.property == "rotation") {
      const std::optional<double> r = ov.value.toDouble();
      if (!r.has_value() || !std::isfinite(*r)) {
        return "override for @transform2d.rotation expects a finite number";
      }
      entity.transform2d->rotationRadians = *r;
    } else if (ov.property == "scale") {
      if (!ParseDoubleArray(ov.value, 2, nums)) {
        return "override for @transform2d.scale expects [sx, sy]";
      }
      entity.transform2d->scale = Vector2d(nums[0], nums[1]);
    } else {
      return std::format("unknown @transform2d property '{}'", ov.property);
    }
    return std::nullopt;
  }

  if (ov.component == "@transform3d") {
    if (ov.remove) {
      entity.transform3d.reset();
      return std::nullopt;
    }
    if (ov.property.empty()) {
      Transform3D t;
      if (!ParseTransform3DFromJson(ov.value, t)) {
        return "override for @transform3d must be a transform3d object";
      }
      entity.transform3d = t;
      return std::nullopt;
    }
    if (!entity.transform3d.has_value()) {
      entity.transform3d = Transform3D{};
    }
    std::vector<double> nums;
    if (ov.property == "position") {
      if (!ParseDoubleArray(ov.value, 3, nums)) {
        return "override for @transform3d.position expects [x, y, z]";
      }
      entity.transform3d->position = {nums[0], nums[1], nums[2]};
    } else if (ov.property == "rotation") {
      if (!ParseDoubleArray(ov.value, 4, nums)) {
        return "override for @transform3d.rotation expects [x, y, z, w]";
      }
      entity.transform3d->rotation = {nums[0], nums[1], nums[2], nums[3]};
    } else if (ov.property == "scale") {
      if (!ParseDoubleArray(ov.value, 3, nums)) {
        return "override for @transform3d.scale expects [sx, sy, sz]";
      }
      entity.transform3d->scale = {nums[0], nums[1], nums[2]};
    } else {
      return std::format("unknown @transform3d property '{}'", ov.property);
    }
    return std::nullopt;
  }

  if (ov.remove) {
    if (ov.property.empty()) {
      entity.components.erase(ov.component);
    } else if (const auto it = entity.components.find(ov.component);
               it != entity.components.end()) {
      it->second.erase(ov.property);
    }
    return std::nullopt;
  }

  if (ov.property.empty()) {
    // Replace entire component from a JSON object.
    const json::JsonValue::Object* obj = ov.value.asObject();
    if (obj == nullptr) {
      return std::format("override for component '{}' with empty property must be a JSON object",
                         ov.component);
    }
    if (obj->size() > limits.maxPropertiesPerComponent) {
      return "component override exceeds maximum property count";
    }
    if (!entity.components.contains(ov.component) &&
        entity.components.size() >= limits.maxComponentsPerEntity) {
      return "entity exceeds maximum component count";
    }
    PropertyMap props;
    for (const auto& m : *obj) {
      props.emplace(m.key, m.value);
    }
    entity.components[ov.component] = std::move(props);
    return std::nullopt;
  }

  if (!entity.components.contains(ov.component) &&
      entity.components.size() >= limits.maxComponentsPerEntity) {
    return "entity exceeds maximum component count";
  }
  PropertyMap& props = entity.components[ov.component];
  if (!props.contains(ov.property) && props.size() >= limits.maxPropertiesPerComponent) {
    return "component exceeds maximum property count";
  }
  props[ov.property] = ov.value;
  return std::nullopt;
}

ParseResult<Scene> ResolvePrefabsInternal(const Scene& scene, const PrefabResolver& resolver,
                                          const SceneLimits& limits, size_t prefabDepth,
                                          std::set<std::string>& activeSources) {
  if (const std::optional<std::string> err = ValidateSceneStructure(scene, limits)) {
    return MakeErrorZero(*err);
  }

  Scene out;
  out.format = scene.format;
  out.version = scene.version;
  out.name = scene.name;
  out.svgRootAttributes = scene.svgRootAttributes;

  uint64_t nextId = scene.nextStableId().value;

  for (const SceneEntity& entity : scene.entities) {
    if (!entity.prefab.has_value()) {
      if (out.entities.size() >= limits.maxEntities) {
        return MakeErrorZero("resolved scene exceeds maximum entity count");
      }
      out.entities.push_back(entity);
      continue;
    }

    if (!resolver) {
      return MakeErrorZero(
          std::format("no prefab resolver provided for prefab '{}'", entity.prefab->source));
    }
    if (prefabDepth >= limits.maxPrefabDepth) {
      return MakeErrorZero(
          std::format("prefab nesting depth exceeds limit {}", limits.maxPrefabDepth));
    }
    if (!activeSources.insert(entity.prefab->source).second) {
      return MakeErrorZero(
          std::format("prefab cycle detected involving '{}'", entity.prefab->source));
    }

    ParseResult<Scene> rawPrefab = resolver(entity.prefab->source);
    if (rawPrefab.hasError()) {
      activeSources.erase(entity.prefab->source);
      return std::move(rawPrefab.error());
    }

    ParseResult<Scene> resolvedPrefab = ResolvePrefabsInternal(rawPrefab.result(), resolver, limits,
                                                               prefabDepth + 1u, activeSources);
    activeSources.erase(entity.prefab->source);
    if (resolvedPrefab.hasError()) {
      return std::move(resolvedPrefab.error());
    }

    const Scene& prefab = resolvedPrefab.result();
    std::vector<size_t> prefabRoots;
    for (size_t i = 0; i < prefab.entities.size(); ++i) {
      if (!prefab.entities[i].parent.has_value()) {
        prefabRoots.push_back(i);
      }
    }

    // Map original prefab entity stable IDs -> index in `out.entities`.
    std::unordered_map<uint64_t, size_t> prefabIdToOutIndex;
    std::unordered_map<uint64_t, StableId> prefabIdToNewId;
    std::optional<size_t> singleRootIndex;

    // Sort prefab entities parent-before-child by sorting by depth then stable ID.
    std::vector<size_t> order(prefab.entities.size());
    for (size_t i = 0; i < order.size(); ++i) {
      order[i] = i;
    }
    std::unordered_map<uint64_t, size_t> prefabIdToIdx;
    for (size_t i = 0; i < prefab.entities.size(); ++i) {
      prefabIdToIdx[prefab.entities[i].id.value] = i;
    }
    auto depthOf = [&](size_t idx) {
      size_t d = 0;
      std::optional<StableId> p = prefab.entities[idx].parent;
      while (p.has_value()) {
        ++d;
        p = prefab.entities[prefabIdToIdx[p->value]].parent;
      }
      return d;
    };
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
      const size_t da = depthOf(a);
      const size_t db = depthOf(b);
      if (da != db) {
        return da < db;
      }
      return prefab.entities[a].id < prefab.entities[b].id;
    });

    const bool mergeSingleRoot = (prefabRoots.size() == 1u);
    if (!mergeSingleRoot) {
      // Keep the instance entity as a parent wrapper for multi-root or empty prefabs.
      if (out.entities.size() >= limits.maxEntities) {
        return MakeErrorZero("resolved scene exceeds maximum entity count");
      }
      SceneEntity wrapper = entity;
      wrapper.prefab.reset();
      singleRootIndex = out.entities.size();
      out.entities.push_back(std::move(wrapper));
    }

    for (size_t prefabIdx : order) {
      const SceneEntity& src = prefab.entities[prefabIdx];
      if (out.entities.size() >= limits.maxEntities) {
        return MakeErrorZero("resolved scene exceeds maximum entity count");
      }

      if (mergeSingleRoot && !src.parent.has_value()) {
        SceneEntity merged = src;
        merged.id = entity.id;
        merged.parent = entity.parent;
        merged.prefab.reset();
        if (!entity.name.empty()) {
          merged.name = entity.name;
        }
        if (entity.transform2d.has_value()) {
          merged.transform2d = entity.transform2d;
        }
        if (entity.transform3d.has_value()) {
          merged.transform3d = entity.transform3d;
        }
        if (!entity.svgId.empty()) {
          merged.svgId = entity.svgId;
        }
        for (const auto& [k, v] : entity.svgAttributes) {
          merged.svgAttributes[k] = v;
        }
        for (const auto& [compName, props] : entity.components) {
          PropertyMap& dstProps = merged.components[compName];
          for (const auto& [propName, propVal] : props) {
            dstProps[propName] = propVal;
          }
        }
        const size_t outIdx = out.entities.size();
        singleRootIndex = outIdx;
        prefabIdToOutIndex[src.id.value] = outIdx;
        prefabIdToNewId[src.id.value] = entity.id;
        out.entities.push_back(std::move(merged));
      } else {
        SceneEntity copy = src;
        copy.id = StableId{nextId++};
        copy.prefab.reset();
        if (src.parent.has_value()) {
          copy.parent = prefabIdToNewId[src.parent->value];
        } else {
          copy.parent = entity.id;
        }
        const size_t outIdx = out.entities.size();
        prefabIdToOutIndex[src.id.value] = outIdx;
        prefabIdToNewId[src.id.value] = copy.id;
        out.entities.push_back(std::move(copy));
      }
    }

    // Build relative name paths inside the prefab for override targeting.
    std::unordered_map<std::string, size_t> pathToOutIndex;
    for (size_t prefabIdx : order) {
      const SceneEntity& src = prefab.entities[prefabIdx];
      const size_t outIdx = prefabIdToOutIndex[src.id.value];
      if (mergeSingleRoot && !src.parent.has_value()) {
        pathToOutIndex[""] = outIdx;
        if (!src.name.empty()) {
          pathToOutIndex[src.name] = outIdx;
        }
        continue;
      }
      // Walk up inside the prefab to construct "child/grandchild".
      std::vector<std::string> segments;
      std::optional<size_t> cur = prefabIdx;
      bool validPath = true;
      while (cur.has_value()) {
        const SceneEntity& curEnt = prefab.entities[*cur];
        if (mergeSingleRoot && !curEnt.parent.has_value()) {
          break;
        }
        if (curEnt.name.empty()) {
          validPath = false;
          break;
        }
        segments.push_back(curEnt.name);
        if (curEnt.parent.has_value()) {
          cur = prefabIdToIdx[curEnt.parent->value];
        } else {
          cur.reset();
        }
      }
      if (validPath && !segments.empty()) {
        std::string relPath;
        for (auto it = segments.rbegin(); it != segments.rend(); ++it) {
          if (!relPath.empty()) {
            relPath.push_back('/');
          }
          relPath.append(*it);
        }
        pathToOutIndex.emplace(std::move(relPath), outIdx);
      }
    }
    if (!mergeSingleRoot && singleRootIndex.has_value()) {
      pathToOutIndex[""] = *singleRootIndex;
    }

    // Apply overrides in deterministic order.
    for (const PrefabOverride& ov : entity.prefab->overrides) {
      std::optional<size_t> targetOutIdx;
      if (ov.target.empty()) {
        targetOutIdx = singleRootIndex;
      } else if (ov.target[0] == '#') {
        uint64_t targetId = 0;
        if (ParseStrictUInt64(std::string_view(ov.target).substr(1), targetId)) {
          if (const auto it = prefabIdToOutIndex.find(targetId); it != prefabIdToOutIndex.end()) {
            targetOutIdx = it->second;
          }
        }
      } else {
        if (const auto it = pathToOutIndex.find(ov.target); it != pathToOutIndex.end()) {
          targetOutIdx = it->second;
        }
      }

      if (!targetOutIdx.has_value()) {
        return MakeErrorZero(std::format("prefab '{}' override target '{}' not found",
                                         entity.prefab->source, ov.target));
      }
      if (const std::optional<std::string> err =
              ApplyOverride(out.entities[*targetOutIdx], ov, limits)) {
        return MakeErrorZero(*err);
      }
    }
  }

  if (const std::optional<std::string> err = ValidateSceneStructure(out, limits)) {
    return MakeErrorZero(*err);
  }
  return out;
}

void HashJsonValue(const json::JsonValue& val, StateHasher& hasher) {
  switch (val.type()) {
    case json::JsonValue::Type::Null: hasher.add(0); break;
    case json::JsonValue::Type::Bool:
      hasher.add(1);
      hasher.addBool(*val.asBool());
      break;
    case json::JsonValue::Type::Integer: {
      const int64_t v = *val.asInteger();
      if (v >= 0) {
        hasher.add(2);
        hasher.add(static_cast<uint64_t>(v));
      } else {
        hasher.add(3);
        hasher.addSigned(v);
      }
      break;
    }
    case json::JsonValue::Type::Unsigned:
      hasher.add(2);
      hasher.add(*val.asUnsigned());
      break;
    case json::JsonValue::Type::Float:
      hasher.add(4);
      hasher.addDouble(*val.asFloat());
      break;
    case json::JsonValue::Type::String:
      hasher.add(5);
      hasher.addString(*val.asString());
      break;
    case json::JsonValue::Type::Array: {
      hasher.add(6);
      const auto& arr = *val.asArray();
      hasher.add(arr.size());
      for (const json::JsonValue& elem : arr) {
        HashJsonValue(elem, hasher);
      }
      break;
    }
    case json::JsonValue::Type::Object: {
      hasher.add(7);
      const auto& obj = *val.asObject();
      std::vector<size_t> order(obj.size());
      for (size_t i = 0; i < obj.size(); ++i) {
        order[i] = i;
      }
      std::sort(order.begin(), order.end(),
                [&obj](size_t a, size_t b) { return obj[a].key < obj[b].key; });
      hasher.add(order.size());
      for (size_t idx : order) {
        hasher.addString(obj[idx].key);
        HashJsonValue(obj[idx].value, hasher);
      }
      break;
    }
  }
}

}  // namespace

std::ostream& operator<<(std::ostream& os, SceneFormat format) {
  switch (format) {
    case SceneFormat::Svg: return os << "Svg";
    case SceneFormat::Json3d: return os << "Json3d";
  }
  return os << "Unknown";
}

SceneEntity* Scene::find(StableId id) {
  for (SceneEntity& entity : entities) {
    if (entity.id == id) {
      return &entity;
    }
  }
  return nullptr;
}

const SceneEntity* Scene::find(StableId id) const {
  for (const SceneEntity& entity : entities) {
    if (entity.id == id) {
      return &entity;
    }
  }
  return nullptr;
}

SceneEntity* Scene::findByName(std::string_view entityName) {
  for (SceneEntity& entity : entities) {
    if (entity.name == entityName) {
      return &entity;
    }
  }
  return nullptr;
}

const SceneEntity* Scene::findByName(std::string_view entityName) const {
  for (const SceneEntity& entity : entities) {
    if (entity.name == entityName) {
      return &entity;
    }
  }
  return nullptr;
}

StableId Scene::nextStableId() const {
  uint64_t maxId = 0;
  for (const SceneEntity& entity : entities) {
    maxId = std::max(maxId, entity.id.value);
  }
  return StableId{maxId + 1u};
}

ParseResult<Scene> LoadSvgScene(std::string_view svgSource, const SceneLimits& limits) {
  if (svgSource.size() > limits.maxBytes) {
    return MakeErrorZero("SVG scene exceeds maximum byte size");
  }

  const parser::LineOffsets lineOffsets(svgSource);

  xml::XMLParser::Options xmlOptions;
  xmlOptions.parseComments = false;
  xmlOptions.parseDoctype = false;
  xmlOptions.parseCustomEntities = false;
  xmlOptions.parseProcessingInstructions = false;
  xmlOptions.trackSourceOffsets = true;
  xmlOptions.maxElements = std::max<uint64_t>(limits.maxEntities * 4u, 256u);
  xmlOptions.maxNestingDepth = static_cast<int>(std::min<size_t>(limits.maxDepth + 32u, 1024u));

  ParseResult<xml::XMLDocument> parsedDoc = xml::XMLParser::Parse(svgSource, xmlOptions);
  if (parsedDoc.hasError()) {
    ParseDiagnostic diag = std::move(parsedDoc.error());
    const size_t off = diag.range.start.offset.value_or(0);
    return MakeErrorAt(svgSource, lineOffsets, off, std::string_view(diag.reason));
  }

  const xml::XMLNode docRoot = parsedDoc.result().root();
  std::optional<xml::XMLNode> svgRoot;
  for (std::optional<xml::XMLNode> child = docRoot.firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (child->type() == xml::XMLNode::Type::Element) {
      svgRoot = child;
      break;
    }
  }
  if (!svgRoot.has_value()) {
    return MakeErrorAt(svgSource, lineOffsets, 0, "SVG scene has no root element");
  }
  if (std::string_view(svgRoot->tagName().name) != "svg") {
    return MakeErrorAt(svgSource, lineOffsets, NodeOffset(*svgRoot),
                       "SVG scene root element must be <svg>");
  }

  // Verify default xmlns (if present) and find the engine namespace prefix.
  std::string enginePrefix(kDefaultEnginePrefix);
  bool hasEngineNamespace = false;

  for (const xml::XMLQualifiedNameRef& attr : svgRoot->attributes()) {
    const std::string_view prefix(attr.namespacePrefix);
    const std::string_view local(attr.name);
    const std::optional<RcString> rawVal = svgRoot->getAttribute(attr);
    const std::string_view val =
        rawVal.has_value() ? std::string_view(*rawVal) : std::string_view();

    if (prefix.empty() && local == "xmlns") {
      if (val != kSvgNamespaceUri) {
        return MakeErrorAt(
            svgSource, lineOffsets, AttrValueOffset(svgSource, *svgRoot, attr),
            std::format("unexpected root xmlns '{}', expected '{}'", val, kSvgNamespaceUri));
      }
    } else if (prefix == "xmlns") {
      if (val == kEngineNamespaceUri) {
        enginePrefix = std::string(local);
        hasEngineNamespace = true;
      } else if (local == kDefaultEnginePrefix) {
        return MakeErrorAt(
            svgSource, lineOffsets, AttrValueOffset(svgSource, *svgRoot, attr),
            std::format("xmlns:engine is bound to '{}', expected '{}'", val, kEngineNamespaceUri));
      }
    }
  }

  Scene scene;
  scene.format = SceneFormat::Svg;
  scene.version = kSceneSchemaVersion;

  for (const xml::XMLQualifiedNameRef& attr : svgRoot->attributes()) {
    const std::string_view prefix(attr.namespacePrefix);
    const std::string_view local(attr.name);
    const std::optional<RcString> rawVal = svgRoot->getAttribute(attr);
    const std::string_view val =
        rawVal.has_value() ? std::string_view(*rawVal) : std::string_view();

    if (prefix == "xmlns" || (prefix.empty() && local == "xmlns")) {
      continue;
    }
    if (hasEngineNamespace && prefix == enginePrefix) {
      if (local == "version") {
        uint64_t ver = 0;
        if (!ParseStrictUInt64(val, ver) || ver != kSceneSchemaVersion) {
          return MakeErrorAt(svgSource, lineOffsets, AttrValueOffset(svgSource, *svgRoot, attr),
                             std::format("unsupported engine:version '{}', expected '{}'", val,
                                         kSceneSchemaVersion));
        }
      } else if (local == "name") {
        if (val.size() > limits.maxNameLength) {
          return MakeErrorAt(svgSource, lineOffsets, AttrValueOffset(svgSource, *svgRoot, attr),
                             "engine:name exceeds maximum length");
        }
        scene.name = std::string(val);
      } else {
        return MakeErrorAt(svgSource, lineOffsets, AttrOffset(svgSource, *svgRoot, attr),
                           std::format("unknown root engine attribute '{}:{}'", prefix, local));
      }
    } else {
      const std::string fullName =
          prefix.empty() ? std::string(local) : (std::string(prefix) + ":" + std::string(local));
      scene.svgRootAttributes.emplace(fullName, std::string(val));
    }
  }

  if (!hasEngineNamespace) {
    // Plain SVG without engine namespace: valid scene with zero engine entities.
    return scene;
  }

  SvgParseContext ctx{svgSource, lineOffsets, enginePrefix, limits, {}, scene};
  for (std::optional<xml::XMLNode> child = svgRoot->firstChild(); child.has_value();
       child = child->nextSibling()) {
    if (std::optional<ParseDiagnostic> err =
            ParseSvgElementRecursive(ctx, *child, std::nullopt, 1u)) {
      return std::move(*err);
    }
  }

  return scene;
}

ParseResult<Scene> LoadJsonScene(std::string_view jsonSource, const SceneLimits& limits) {
  if (jsonSource.size() > limits.maxBytes) {
    return MakeErrorZero("JSON scene exceeds maximum byte size");
  }

  const parser::LineOffsets lineOffsets(jsonSource);
  const json::JsonResult parsed = json::ParseJson(jsonSource, MakeJsonLimits(limits));
  if (const json::JsonError* err = std::get_if<json::JsonError>(&parsed)) {
    return MakeErrorAt(jsonSource, lineOffsets, err->offset, err->message);
  }

  const json::JsonValue& root = std::get<json::JsonValue>(parsed);
  const json::JsonValue::Object* rootObj = root.asObject();
  if (rootObj == nullptr) {
    return MakeErrorAt(jsonSource, lineOffsets, 0, "JSON scene root must be an object");
  }

  // Reject unknown top-level keys.
  for (const auto& member : *rootObj) {
    if (member.key != "version" && member.key != "name" && member.key != "entities") {
      return MakeErrorAt(jsonSource, lineOffsets, FindJsonKeyOffset(jsonSource, member.key),
                         std::format("unknown top-level scene field '{}'", member.key));
    }
  }

  const json::JsonValue* versionVal = root.find("version");
  if (versionVal == nullptr) {
    return MakeErrorAt(jsonSource, lineOffsets, 0, "JSON scene is missing 'version'");
  }
  const std::optional<uint64_t> version = versionVal->toUInt64();
  if (!version.has_value() || *version != kSceneSchemaVersion) {
    return MakeErrorAt(jsonSource, lineOffsets, FindJsonKeyOffset(jsonSource, "version"),
                       std::format("unsupported scene version, expected {}", kSceneSchemaVersion));
  }

  Scene scene;
  scene.format = SceneFormat::Json3d;
  scene.version = kSceneSchemaVersion;

  if (const json::JsonValue* nameVal = root.find("name")) {
    const std::string* nameStr = nameVal->asString();
    if (nameStr == nullptr || nameStr->size() > limits.maxNameLength) {
      return MakeErrorAt(jsonSource, lineOffsets, FindJsonKeyOffset(jsonSource, "name"),
                         "scene 'name' must be a string within length limit");
    }
    scene.name = *nameStr;
  }

  const json::JsonValue* entitiesVal = root.find("entities");
  if (entitiesVal == nullptr) {
    return scene;
  }
  const json::JsonValue::Array* entitiesArr = entitiesVal->asArray();
  if (entitiesArr == nullptr) {
    return MakeErrorAt(jsonSource, lineOffsets, FindJsonKeyOffset(jsonSource, "entities"),
                       "scene 'entities' must be an array");
  }
  if (entitiesArr->size() > limits.maxEntities) {
    return MakeErrorAt(jsonSource, lineOffsets, FindJsonKeyOffset(jsonSource, "entities"),
                       "scene exceeds maximum entity count");
  }

  const std::vector<size_t> entityOffsets = LocateJsonEntitiesOffsets(jsonSource);
  scene.entities.reserve(entitiesArr->size());
  std::unordered_set<uint64_t> seenIds;
  seenIds.reserve(entitiesArr->size());

  for (size_t i = 0; i < entitiesArr->size(); ++i) {
    const size_t entOff = i < entityOffsets.size() ? entityOffsets[i] : 0;
    const json::JsonValue& entVal = (*entitiesArr)[i];
    const json::JsonValue::Object* entObj = entVal.asObject();
    if (entObj == nullptr) {
      return MakeErrorAt(jsonSource, lineOffsets, entOff, "entity entry must be a JSON object");
    }

    SceneEntity entity;
    bool hasId = false;

    for (const auto& member : *entObj) {
      const size_t keyOff = FindJsonKeyOffset(jsonSource, member.key, entOff);
      if (member.key == "id") {
        const std::optional<uint64_t> id = member.value.toUInt64();
        if (!id.has_value() || *id == 0) {
          return MakeErrorAt(jsonSource, lineOffsets, keyOff,
                             "entity 'id' must be a positive integer");
        }
        if (!seenIds.insert(*id).second) {
          return MakeErrorAt(jsonSource, lineOffsets, keyOff,
                             std::format("duplicate entity id {}", *id));
        }
        entity.id = StableId{*id};
        hasId = true;
      } else if (member.key == "name") {
        const std::string* s = member.value.asString();
        if (s == nullptr || s->size() > limits.maxNameLength) {
          return MakeErrorAt(jsonSource, lineOffsets, keyOff,
                             "entity 'name' must be a string within length limit");
        }
        entity.name = *s;
      } else if (member.key == "parent") {
        if (!member.value.isNull()) {
          const std::optional<uint64_t> pid = member.value.toUInt64();
          if (!pid.has_value() || *pid == 0) {
            return MakeErrorAt(jsonSource, lineOffsets, keyOff,
                               "entity 'parent' must be null or a positive integer");
          }
          entity.parent = StableId{*pid};
        }
      } else if (member.key == "transform2d") {
        Transform2D t;
        if (!ParseTransform2DFromJson(member.value, t)) {
          return MakeErrorAt(jsonSource, lineOffsets, keyOff, "invalid 'transform2d' object");
        }
        entity.transform2d = t;
      } else if (member.key == "transform3d") {
        Transform3D t;
        if (!ParseTransform3DFromJson(member.value, t)) {
          return MakeErrorAt(jsonSource, lineOffsets, keyOff, "invalid 'transform3d' object");
        }
        entity.transform3d = t;
      } else if (member.key == "prefab") {
        const json::JsonValue::Object* pObj = member.value.asObject();
        if (pObj == nullptr) {
          return MakeErrorAt(jsonSource, lineOffsets, keyOff, "entity 'prefab' must be an object");
        }
        PrefabRef prefab;
        for (const auto& pm : *pObj) {
          if (pm.key == "source") {
            const std::string* s = pm.value.asString();
            if (s == nullptr || s->empty()) {
              return MakeErrorAt(jsonSource, lineOffsets,
                                 FindJsonKeyOffset(jsonSource, "source", keyOff),
                                 "prefab 'source' must be a non-empty string");
            }
            prefab.source = *s;
          } else if (pm.key == "overrides") {
            const json::JsonValue::Array* ovArr = pm.value.asArray();
            if (ovArr == nullptr) {
              return MakeErrorAt(jsonSource, lineOffsets,
                                 FindJsonKeyOffset(jsonSource, "overrides", keyOff),
                                 "prefab 'overrides' must be an array");
            }
            if (ovArr->size() > limits.maxPrefabOverrides) {
              return MakeErrorAt(jsonSource, lineOffsets,
                                 FindJsonKeyOffset(jsonSource, "overrides", keyOff),
                                 "prefab exceeds maximum override count");
            }
            prefab.overrides.reserve(ovArr->size());
            for (const json::JsonValue& ovVal : *ovArr) {
              const json::JsonValue::Object* ovObj = ovVal.asObject();
              if (ovObj == nullptr) {
                return MakeErrorAt(jsonSource, lineOffsets, keyOff,
                                   "prefab override must be an object");
              }
              PrefabOverride ov;
              bool hasValue = false;
              for (const auto& om : *ovObj) {
                if (om.key == "target") {
                  const std::string* s = om.value.asString();
                  if (s == nullptr) {
                    return MakeErrorAt(jsonSource, lineOffsets, keyOff,
                                       "override 'target' must be a string");
                  }
                  ov.target = *s;
                } else if (om.key == "component") {
                  const std::string* s = om.value.asString();
                  if (s == nullptr || s->empty() || s->size() > limits.maxNameLength) {
                    return MakeErrorAt(jsonSource, lineOffsets, keyOff,
                                       "override 'component' must be a non-empty string");
                  }
                  ov.component = *s;
                } else if (om.key == "property") {
                  const std::string* s = om.value.asString();
                  if (s == nullptr || s->size() > limits.maxNameLength) {
                    return MakeErrorAt(jsonSource, lineOffsets, keyOff,
                                       "override 'property' must be a string");
                  }
                  ov.property = *s;
                } else if (om.key == "remove") {
                  const bool* b = om.value.asBool();
                  if (b == nullptr) {
                    return MakeErrorAt(jsonSource, lineOffsets, keyOff,
                                       "override 'remove' must be a boolean");
                  }
                  ov.remove = *b;
                } else if (om.key == "value") {
                  ov.value = om.value;
                  hasValue = true;
                } else {
                  return MakeErrorAt(jsonSource, lineOffsets, keyOff,
                                     std::format("unknown prefab override field '{}'", om.key));
                }
              }
              if (ov.component.empty()) {
                return MakeErrorAt(jsonSource, lineOffsets, keyOff,
                                   "prefab override is missing 'component'");
              }
              if (ov.remove && hasValue) {
                return MakeErrorAt(jsonSource, lineOffsets, keyOff,
                                   "prefab override cannot have both 'remove: true' and 'value'");
              }
              if (!ov.remove && !hasValue) {
                return MakeErrorAt(jsonSource, lineOffsets, keyOff,
                                   "prefab override is missing 'value'");
              }
              prefab.overrides.push_back(std::move(ov));
            }
          } else {
            return MakeErrorAt(jsonSource, lineOffsets, keyOff,
                               std::format("unknown prefab field '{}'", pm.key));
          }
        }
        if (prefab.source.empty()) {
          return MakeErrorAt(jsonSource, lineOffsets, keyOff, "prefab is missing 'source'");
        }
        entity.prefab = std::move(prefab);
      } else if (member.key == "components") {
        const json::JsonValue::Object* compsObj = member.value.asObject();
        if (compsObj == nullptr) {
          return MakeErrorAt(jsonSource, lineOffsets, keyOff,
                             "entity 'components' must be an object");
        }
        if (compsObj->size() > limits.maxComponentsPerEntity) {
          return MakeErrorAt(jsonSource, lineOffsets, keyOff,
                             "entity exceeds maximum component count");
        }
        for (const auto& cm : *compsObj) {
          if (cm.key.empty() || cm.key.size() > limits.maxNameLength) {
            return MakeErrorAt(jsonSource, lineOffsets, keyOff, "invalid component name");
          }
          const json::JsonValue::Object* propsObj = cm.value.asObject();
          if (propsObj == nullptr) {
            return MakeErrorAt(jsonSource, lineOffsets,
                               FindJsonKeyOffset(jsonSource, cm.key, keyOff),
                               std::format("component '{}' must be a JSON object", cm.key));
          }
          if (propsObj->size() > limits.maxPropertiesPerComponent) {
            return MakeErrorAt(
                jsonSource, lineOffsets, FindJsonKeyOffset(jsonSource, cm.key, keyOff),
                std::format("component '{}' exceeds maximum property count", cm.key));
          }
          PropertyMap props;
          for (const auto& prop : *propsObj) {
            if (prop.key.empty() || prop.key.size() > limits.maxNameLength) {
              return MakeErrorAt(jsonSource, lineOffsets, keyOff, "invalid property name");
            }
            props.emplace(prop.key, prop.value);
          }
          entity.components.emplace(cm.key, std::move(props));
        }
      } else {
        return MakeErrorAt(jsonSource, lineOffsets, keyOff,
                           std::format("unknown entity field '{}'", member.key));
      }
    }

    if (!hasId) {
      return MakeErrorAt(jsonSource, lineOffsets, entOff, "entity is missing required 'id'");
    }
    scene.entities.push_back(std::move(entity));
  }

  // Validate parent references, cycles, and depth with accurate offsets.
  std::unordered_map<uint64_t, size_t> idToIdx;
  idToIdx.reserve(scene.entities.size());
  for (size_t i = 0; i < scene.entities.size(); ++i) {
    idToIdx[scene.entities[i].id.value] = i;
  }
  for (size_t i = 0; i < scene.entities.size(); ++i) {
    const SceneEntity& entity = scene.entities[i];
    const size_t entOff = i < entityOffsets.size() ? entityOffsets[i] : 0;
    size_t depth = 1;
    std::optional<StableId> cur = entity.parent;
    while (cur.has_value()) {
      const auto it = idToIdx.find(cur->value);
      if (it == idToIdx.end()) {
        return MakeErrorAt(
            jsonSource, lineOffsets, FindJsonKeyOffset(jsonSource, "parent", entOff),
            std::format("entity {} references unknown parent {}", entity.id.value, cur->value));
      }
      if (cur->value == entity.id.value) {
        return MakeErrorAt(jsonSource, lineOffsets, FindJsonKeyOffset(jsonSource, "parent", entOff),
                           std::format("entity {} has a parent cycle", entity.id.value));
      }
      if (++depth > limits.maxDepth) {
        return MakeErrorAt(jsonSource, lineOffsets, entOff,
                           std::format("entity {} exceeds maximum nesting depth", entity.id.value));
      }
      cur = scene.entities[it->second].parent;
    }
  }

  return scene;
}

ParseResult<Scene> LoadScene(std::string_view source, const SceneLimits& limits) {
  if (source.size() > limits.maxBytes) {
    return MakeErrorZero("scene exceeds maximum byte size");
  }
  size_t pos = 0;
  while (pos < source.size() && (source[pos] == ' ' || source[pos] == '\t' || source[pos] == '\r' ||
                                 source[pos] == '\n')) {
    ++pos;
  }
  if (pos >= source.size()) {
    return MakeErrorZero("scene input is empty");
  }
  if (source[pos] == '<') {
    return LoadSvgScene(source, limits);
  }
  if (source[pos] == '{') {
    return LoadJsonScene(source, limits);
  }
  const parser::LineOffsets lineOffsets(source);
  return MakeErrorAt(source, lineOffsets, pos,
                     "unrecognized scene format: expected SVG ('<') or JSON ('{')");
}

ParseResult<std::string> SaveScene(const Scene& scene, const SceneLimits& limits) {
  if (const std::optional<std::string> err = ValidateSceneStructure(scene, limits)) {
    return MakeErrorZero(*err);
  }
  switch (scene.format) {
    case SceneFormat::Svg: return SaveSvgSceneInternal(scene);
    case SceneFormat::Json3d: return SaveJsonSceneInternal(scene);
  }
  return MakeErrorZero("unknown scene format");
}

ParseResult<Scene> ResolvePrefabs(const Scene& scene, const PrefabResolver& resolver,
                                  const SceneLimits& limits) {
  std::set<std::string> activeSources;
  return ResolvePrefabsInternal(scene, resolver, limits, 0u, activeSources);
}

void HashSceneComponents(const SceneComponents& components, StateHasher& hasher) {
  hasher.add(components.components.size());
  for (const auto& [compName, props] : components.components) {
    hasher.addString(compName);
    hasher.add(props.size());
    for (const auto& [propName, propVal] : props) {
      hasher.addString(propName);
      HashJsonValue(propVal, hasher);
    }
  }
}

ParseResult<World> InstantiateScene(const Scene& scene, const SceneLimits& limits) {
  if (const std::optional<std::string> err = ValidateSceneStructure(scene, limits)) {
    return MakeErrorZero(*err);
  }

  World world;
  world.registerHashedComponent<SceneComponents>("scene_components", HashSceneComponents);

  // Create entities in parent-before-child order so every parent exists when its children spawn.
  std::unordered_map<uint64_t, size_t> idToIdx;
  idToIdx.reserve(scene.entities.size());
  for (size_t i = 0; i < scene.entities.size(); ++i) {
    idToIdx[scene.entities[i].id.value] = i;
  }

  std::vector<size_t> order(scene.entities.size());
  for (size_t i = 0; i < order.size(); ++i) {
    order[i] = i;
  }
  auto depthOf = [&](size_t idx) {
    size_t d = 0;
    std::optional<StableId> p = scene.entities[idx].parent;
    while (p.has_value()) {
      ++d;
      p = scene.entities[idToIdx[p->value]].parent;
    }
    return d;
  };
  std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
    const size_t da = depthOf(a);
    const size_t db = depthOf(b);
    if (da != db) {
      return da < db;
    }
    return scene.entities[a].id < scene.entities[b].id;
  });

  for (size_t idx : order) {
    const SceneEntity& se = scene.entities[idx];
    std::optional<Entity> parentEntity;
    if (se.parent.has_value()) {
      parentEntity = world.find(*se.parent);
      if (!parentEntity.has_value()) {
        return MakeErrorZero(
            std::format("parent entity {} not found during instantiation", se.parent->value));
      }
    }
    const std::optional<Entity> created = world.createWithId(se.id, se.name, parentEntity);
    if (!created.has_value()) {
      return MakeErrorZero(std::format("failed to create entity {}", se.id.value));
    }
    if (se.transform2d.has_value()) {
      world.registry().emplace<Transform2D>(*created, *se.transform2d);
    }
    if (se.transform3d.has_value()) {
      world.registry().emplace<Transform3D>(*created, *se.transform3d);
    }
    if (!se.components.empty()) {
      world.registry().emplace<SceneComponents>(*created, SceneComponents{se.components});
    }
  }

  world.updateTransforms();
  return world;
}

}  // namespace donner::engine
