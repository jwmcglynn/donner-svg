#include "donner/engine/render3d/SceneJson.h"

#include <stb/stb_image_write.h>

#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "donner/base/FileUtils.h"
#include "donner/base/json/JsonParser.h"
#include "donner/engine/render3d/MeshPrimitives.h"

namespace donner::engine::render3d {

namespace {

constexpr size_t kMaxSceneJsonBytes = 4u * 1024u * 1024u;
constexpr size_t kMaxSvgFileBytes = 2u * 1024u * 1024u;
constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;

Expected<float, Render3DError> ReadFloat(const json::JsonValue& v, std::string_view name) {
  auto d = v.toDouble();
  if (!d.has_value() || !std::isfinite(*d)) {
    return MakeError(Render3DErrorCode::ParseError,
                     "expected finite number for '" + std::string(name) + "'");
  }
  return static_cast<float>(*d);
}

Expected<uint32_t, Render3DError> ReadUint(const json::JsonValue& v, std::string_view name) {
  auto u = v.toUInt64();
  if (!u.has_value() || *u > UINT32_MAX) {
    return MakeError(Render3DErrorCode::ParseError,
                     "expected non-negative integer for '" + std::string(name) + "'");
  }
  return static_cast<uint32_t>(*u);
}

Expected<bool, Render3DError> ReadBool(const json::JsonValue& v, std::string_view name) {
  if (const bool* b = v.asBool()) {
    return *b;
  }
  return MakeError(Render3DErrorCode::ParseError,
                   "expected boolean for '" + std::string(name) + "'");
}

Expected<Vector2f, Render3DError> ReadVec2(const json::JsonValue& v, std::string_view name) {
  const auto* arr = v.asArray();
  if (!arr || arr->size() != 2) {
    return MakeError(Render3DErrorCode::ParseError,
                     "expected 2-element array for '" + std::string(name) + "'");
  }
  auto x = ReadFloat((*arr)[0], name);
  if (!x.has_value()) {
    return Unexpected(x.error());
  }
  auto y = ReadFloat((*arr)[1], name);
  if (!y.has_value()) {
    return Unexpected(y.error());
  }
  return Vector2f{*x, *y};
}

Expected<Vector3f, Render3DError> ReadVec3(const json::JsonValue& v, std::string_view name) {
  const auto* arr = v.asArray();
  if (!arr || arr->size() != 3) {
    return MakeError(Render3DErrorCode::ParseError,
                     "expected 3-element array for '" + std::string(name) + "'");
  }
  auto x = ReadFloat((*arr)[0], name);
  if (!x.has_value()) {
    return Unexpected(x.error());
  }
  auto y = ReadFloat((*arr)[1], name);
  if (!y.has_value()) {
    return Unexpected(y.error());
  }
  auto z = ReadFloat((*arr)[2], name);
  if (!z.has_value()) {
    return Unexpected(z.error());
  }
  return Vector3f{*x, *y, *z};
}

Expected<Vector4f, Render3DError> ReadColor(const json::JsonValue& v, std::string_view name) {
  const auto* arr = v.asArray();
  if (!arr || (arr->size() != 3 && arr->size() != 4)) {
    return MakeError(Render3DErrorCode::ParseError,
                     "expected 3- or 4-element color array for '" + std::string(name) + "'");
  }
  auto r = ReadFloat((*arr)[0], name);
  if (!r.has_value()) {
    return Unexpected(r.error());
  }
  auto g = ReadFloat((*arr)[1], name);
  if (!g.has_value()) {
    return Unexpected(g.error());
  }
  auto b = ReadFloat((*arr)[2], name);
  if (!b.has_value()) {
    return Unexpected(b.error());
  }
  float a = 1.0f;
  if (arr->size() == 4) {
    auto av = ReadFloat((*arr)[3], name);
    if (!av.has_value()) {
      return Unexpected(av.error());
    }
    a = *av;
  }
  return Vector4f{*r, *g, *b, a};
}

Expected<std::string, Render3DError> ReadSafeRelativeSvgFile(const std::filesystem::path& baseDir,
                                                             std::string_view relPath) {
  if (baseDir.empty()) {
    return MakeError(Render3DErrorCode::InvalidArgument,
                     "external svgFile is disallowed without a base directory");
  }
  const std::filesystem::path rel(relPath);
  if (rel.is_absolute()) {
    return MakeError(Render3DErrorCode::InvalidArgument, "svgFile must be a relative path");
  }
  for (const auto& part : rel) {
    if (part == "..") {
      return MakeError(Render3DErrorCode::InvalidArgument,
                       "svgFile path must not traverse outside the scene directory");
    }
  }
  const std::filesystem::path full = baseDir / rel;
  auto readRes = ReadFileBounded(full, kMaxSvgFileBytes);
  const auto* text = std::get_if<std::string>(&readRes);
  if (!text) {
    return MakeError(Render3DErrorCode::IoError,
                     "failed to read svgFile '" + std::string(relPath) + "'");
  }
  return *text;
}

Expected<SvgSource, Render3DError> ParseSvgSource(const json::JsonValue& obj,
                                                  const std::filesystem::path& baseDir) {
  SvgSource src;
  if (const json::JsonValue* k = obj.find("key")) {
    if (const std::string* s = k->asString()) {
      src.key = *s;
    }
  }
  if (const json::JsonValue* rev = obj.find("revision")) {
    auto r = ReadUint(*rev, "revision");
    if (!r.has_value()) {
      return Unexpected(r.error());
    }
    src.revision = *r;
  }
  if (const json::JsonValue* inlineSvg = obj.find("svg")) {
    const std::string* s = inlineSvg->asString();
    if (!s || s->empty()) {
      return MakeError(Render3DErrorCode::ParseError, "'svg' must be a non-empty string");
    }
    if (s->size() > kMaxSvgFileBytes) {
      return MakeError(Render3DErrorCode::LimitExceeded, "inline SVG exceeds size limit");
    }
    src.svgContent = *s;
    return src;
  }
  if (const json::JsonValue* fileSvg = obj.find("svgFile")) {
    const std::string* s = fileSvg->asString();
    if (!s || s->empty()) {
      return MakeError(Render3DErrorCode::ParseError, "'svgFile' must be a non-empty string");
    }
    auto content = ReadSafeRelativeSvgFile(baseDir, *s);
    if (!content.has_value()) {
      return Unexpected(content.error());
    }
    if (src.key.empty()) {
      src.key = *s;
    }
    src.svgContent = std::move(*content);
    return src;
  }
  return MakeError(Render3DErrorCode::ParseError, "SVG item requires 'svg' or 'svgFile'");
}

}  // namespace

Expected<LoadedScene, Render3DError> LoadSceneJson(std::string_view jsonText,
                                                   const std::filesystem::path& baseDir,
                                                   const Render3DLimits& limits) {
  json::JsonLimits jLimits;
  jLimits.maxBytes = kMaxSceneJsonBytes;
  jLimits.maxDepth = 16;
  jLimits.maxNodes = 250000;
  json::JsonResult parsed = json::ParseJson(jsonText, jLimits);
  if (const auto* err = std::get_if<json::JsonError>(&parsed)) {
    const Render3DErrorCode code = (err->code == json::JsonError::Code::InputTooLarge ||
                                    err->code == json::JsonError::Code::TooManyNodes ||
                                    err->code == json::JsonError::Code::TooManyArrayElements ||
                                    err->code == json::JsonError::Code::TooManyObjectMembers)
                                       ? Render3DErrorCode::LimitExceeded
                                       : Render3DErrorCode::ParseError;
    return MakeError(code, "JSON parse error: " + err->message);
  }
  const json::JsonValue& root = std::get<json::JsonValue>(parsed);
  if (!root.isObject()) {
    return MakeError(Render3DErrorCode::ParseError, "scene JSON root must be an object");
  }

  LoadedScene out;

  // Frame.
  if (const json::JsonValue* f = root.find("frame")) {
    if (!f->isObject()) {
      return MakeError(Render3DErrorCode::ParseError, "'frame' must be an object");
    }
    if (const auto* v = f->find("width")) {
      auto u = ReadUint(*v, "frame.width");
      if (!u.has_value()) {
        return Unexpected(u.error());
      }
      out.frame.width = *u;
    }
    if (const auto* v = f->find("height")) {
      auto u = ReadUint(*v, "frame.height");
      if (!u.has_value()) {
        return Unexpected(u.error());
      }
      out.frame.height = *u;
    }
    if (const auto* v = f->find("samplesPerAxis")) {
      auto u = ReadUint(*v, "frame.samplesPerAxis");
      if (!u.has_value()) {
        return Unexpected(u.error());
      }
      out.frame.samplesPerAxis = *u;
    }
  }

  // Camera.
  if (const json::JsonValue* c = root.find("camera")) {
    if (!c->isObject()) {
      return MakeError(Render3DErrorCode::ParseError, "'camera' must be an object");
    }
    if (const auto* v = c->find("projection")) {
      const std::string* s = v->asString();
      if (!s) {
        return MakeError(Render3DErrorCode::ParseError, "'camera.projection' must be string");
      }
      if (*s == "perspective") {
        out.scene.camera.projection = Projection::Perspective;
      } else if (*s == "orthographic") {
        out.scene.camera.projection = Projection::Orthographic;
      } else {
        return MakeError(Render3DErrorCode::ParseError, "unknown camera.projection '" + *s + "'");
      }
    }
    if (const auto* v = c->find("position")) {
      auto r = ReadVec3(*v, "camera.position");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.camera.position = *r;
    }
    if (const auto* v = c->find("target")) {
      auto r = ReadVec3(*v, "camera.target");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.camera.target = *r;
    }
    if (const auto* v = c->find("up")) {
      auto r = ReadVec3(*v, "camera.up");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.camera.up = *r;
    }
    if (const auto* v = c->find("fovYDegrees")) {
      auto r = ReadFloat(*v, "camera.fovYDegrees");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.camera.fovYDegrees = *r;
    }
    if (const auto* v = c->find("orthoHeight")) {
      auto r = ReadFloat(*v, "camera.orthoHeight");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.camera.orthoHeight = *r;
    }
    if (const auto* v = c->find("nearZ")) {
      auto r = ReadFloat(*v, "camera.nearZ");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.camera.nearZ = *r;
    }
    if (const auto* v = c->find("farZ")) {
      auto r = ReadFloat(*v, "camera.farZ");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.camera.farZ = *r;
    }
  }

  // Light.
  if (const json::JsonValue* l = root.find("light")) {
    if (!l->isObject()) {
      return MakeError(Render3DErrorCode::ParseError, "'light' must be an object");
    }
    if (const auto* v = l->find("direction")) {
      auto r = ReadVec3(*v, "light.direction");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.light.direction = *r;
    }
    if (const auto* v = l->find("lightColor")) {
      auto r = ReadVec3(*v, "light.lightColor");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.light.lightColor = *r;
    }
    if (const auto* v = l->find("shadowColor")) {
      auto r = ReadVec3(*v, "light.shadowColor");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.light.shadowColor = *r;
    }
    if (const auto* v = l->find("steps")) {
      auto r = ReadUint(*v, "light.steps");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.light.steps = *r;
    }
    if (const auto* v = l->find("shadowThreshold")) {
      auto r = ReadFloat(*v, "light.shadowThreshold");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.light.shadowThreshold = *r;
    }
    if (const auto* v = l->find("midThreshold")) {
      auto r = ReadFloat(*v, "light.midThreshold");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.light.midThreshold = *r;
    }
    if (const auto* v = l->find("midWeight")) {
      auto r = ReadFloat(*v, "light.midWeight");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.light.midWeight = *r;
    }
    if (const auto* v = l->find("castShadows")) {
      auto r = ReadBool(*v, "light.castShadows");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.light.castShadows = *r;
    }
    if (const auto* v = l->find("shadowMapSize")) {
      auto r = ReadUint(*v, "light.shadowMapSize");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.light.shadowMapSize = *r;
    }
  }

  // Rim.
  if (const json::JsonValue* rj = root.find("rim")) {
    if (!rj->isObject()) {
      return MakeError(Render3DErrorCode::ParseError, "'rim' must be an object");
    }
    if (const auto* v = rj->find("enabled")) {
      auto r = ReadBool(*v, "rim.enabled");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.rim.enabled = *r;
    }
    if (const auto* v = rj->find("color")) {
      auto r = ReadVec3(*v, "rim.color");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.rim.color = *r;
    }
    if (const auto* v = rj->find("threshold")) {
      auto r = ReadFloat(*v, "rim.threshold");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.rim.threshold = *r;
    }
    if (const auto* v = rj->find("strength")) {
      auto r = ReadFloat(*v, "rim.strength");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.rim.strength = *r;
    }
  }

  // Outline.
  if (const json::JsonValue* oj = root.find("outline")) {
    if (!oj->isObject()) {
      return MakeError(Render3DErrorCode::ParseError, "'outline' must be an object");
    }
    if (const auto* v = oj->find("enabled")) {
      auto r = ReadBool(*v, "outline.enabled");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.outline.enabled = *r;
    }
    if (const auto* v = oj->find("widthPx")) {
      auto r = ReadFloat(*v, "outline.widthPx");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.outline.widthPx = *r;
    }
    if (const auto* v = oj->find("color")) {
      auto r = ReadVec3(*v, "outline.color");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.outline.color = *r;
    }
    if (const auto* v = oj->find("creaseAngleDegrees")) {
      auto r = ReadFloat(*v, "outline.creaseAngleDegrees");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.outline.creaseAngleDegrees = *r;
    }
    if (const auto* v = oj->find("depthJump")) {
      auto r = ReadFloat(*v, "outline.depthJump");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.outline.depthJump = *r;
    }
  }

  // Fog.
  if (const json::JsonValue* fj = root.find("fog")) {
    if (!fj->isObject()) {
      return MakeError(Render3DErrorCode::ParseError, "'fog' must be an object");
    }
    if (const auto* v = fj->find("enabled")) {
      auto r = ReadBool(*v, "fog.enabled");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.fog.enabled = *r;
    }
    if (const auto* v = fj->find("color")) {
      auto r = ReadVec3(*v, "fog.color");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.fog.color = *r;
    }
    if (const auto* v = fj->find("start")) {
      auto r = ReadFloat(*v, "fog.start");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.fog.start = *r;
    }
    if (const auto* v = fj->find("end")) {
      auto r = ReadFloat(*v, "fog.end");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.fog.end = *r;
    }
    if (const auto* v = fj->find("bands")) {
      auto r = ReadUint(*v, "fog.bands");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.fog.bands = *r;
    }
    if (const auto* v = fj->find("maxAmount")) {
      auto r = ReadFloat(*v, "fog.maxAmount");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.fog.maxAmount = *r;
    }
  }

  // Sky.
  if (const json::JsonValue* sj = root.find("sky")) {
    if (!sj->isObject()) {
      return MakeError(Render3DErrorCode::ParseError, "'sky' must be an object");
    }
    if (const auto* v = sj->find("horizonColor")) {
      auto r = ReadVec3(*v, "sky.horizonColor");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.sky.horizonColor = *r;
    }
    if (const auto* v = sj->find("zenithColor")) {
      auto r = ReadVec3(*v, "sky.zenithColor");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.sky.zenithColor = *r;
    }
    if (const auto* v = sj->find("bands")) {
      auto r = ReadUint(*v, "sky.bands");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.sky.bands = *r;
    }
    if (const auto* v = sj->find("topElevation")) {
      auto r = ReadFloat(*v, "sky.topElevation");
      if (!r.has_value()) {
        return Unexpected(r.error());
      }
      out.scene.sky.topElevation = *r;
    }
  }

  // Meshes.
  std::unordered_map<std::string, std::shared_ptr<const Mesh>> namedMeshes;
  if (const json::JsonValue* mj = root.find("meshes")) {
    const auto* arr = mj->asArray();
    if (!arr) {
      return MakeError(Render3DErrorCode::ParseError, "'meshes' must be an array");
    }
    if (arr->size() > limits.maxInstances) {
      return MakeError(Render3DErrorCode::LimitExceeded, "mesh definition count exceeds limit");
    }
    for (const json::JsonValue& item : *arr) {
      if (!item.isObject()) {
        return MakeError(Render3DErrorCode::ParseError, "mesh entry must be an object");
      }
      const auto* nameVal = item.find("name");
      const auto* typeVal = item.find("type");
      if (!nameVal || !nameVal->asString() || !typeVal || !typeVal->asString()) {
        return MakeError(Render3DErrorCode::ParseError, "mesh entry requires 'name' and 'type'");
      }
      const std::string& name = *nameVal->asString();
      const std::string& type = *typeVal->asString();
      MeshData data;
      if (type == "box") {
        Vector3f size{1, 1, 1};
        Vector4f topColor{1, 1, 1, 1};
        Vector4f sideColor{0.85f, 0.90f, 0.96f, 1};
        if (const auto* v = item.find("size")) {
          auto r = ReadVec3(*v, "box.size");
          if (!r.has_value()) {
            return Unexpected(r.error());
          }
          size = *r;
        }
        if (const auto* v = item.find("topColor")) {
          auto r = ReadColor(*v, "box.topColor");
          if (!r.has_value()) {
            return Unexpected(r.error());
          }
          topColor = *r;
        }
        if (const auto* v = item.find("sideColor")) {
          auto r = ReadColor(*v, "box.sideColor");
          if (!r.has_value()) {
            return Unexpected(r.error());
          }
          sideColor = *r;
        } else if (const auto* v = item.find("color")) {
          auto r = ReadColor(*v, "box.color");
          if (!r.has_value()) {
            return Unexpected(r.error());
          }
          topColor = *r;
          sideColor = *r;
        }
        data = MakeBox(size, topColor, sideColor);
      } else if (type == "cone" || type == "cylinder") {
        float radius = 1.0f;
        float height = 2.0f;
        uint32_t segments = 12;
        Vector4f color{0.3f, 0.6f, 0.4f, 1.0f};
        if (const auto* v = item.find("radius")) {
          auto r = ReadFloat(*v, "radius");
          if (!r.has_value()) {
            return Unexpected(r.error());
          }
          radius = *r;
        }
        if (const auto* v = item.find("height")) {
          auto r = ReadFloat(*v, "height");
          if (!r.has_value()) {
            return Unexpected(r.error());
          }
          height = *r;
        }
        if (const auto* v = item.find("segments")) {
          auto r = ReadUint(*v, "segments");
          if (!r.has_value()) {
            return Unexpected(r.error());
          }
          segments = *r;
        }
        if (const auto* v = item.find("color")) {
          auto r = ReadColor(*v, "color");
          if (!r.has_value()) {
            return Unexpected(r.error());
          }
          color = *r;
        }
        data = (type == "cone") ? MakeCone(radius, height, segments, color)
                                : MakeCylinder(radius, height, segments, color);
      } else if (type == "rock") {
        float radius = 1.0f;
        uint32_t seed = 1;
        Vector4f color{0.55f, 0.60f, 0.68f, 1.0f};
        if (const auto* v = item.find("radius")) {
          auto r = ReadFloat(*v, "rock.radius");
          if (!r.has_value()) {
            return Unexpected(r.error());
          }
          radius = *r;
        }
        if (const auto* v = item.find("seed")) {
          auto r = ReadUint(*v, "rock.seed");
          if (!r.has_value()) {
            return Unexpected(r.error());
          }
          seed = *r;
        }
        if (const auto* v = item.find("color")) {
          auto r = ReadColor(*v, "rock.color");
          if (!r.has_value()) {
            return Unexpected(r.error());
          }
          color = *r;
        }
        data = MakeRock(radius, seed, color);
      } else if (type == "plane") {
        float width = 2.0f;
        float depth = 2.0f;
        Vector4f color{0.95f, 0.97f, 1.0f, 1.0f};
        if (const auto* v = item.find("width")) {
          auto r = ReadFloat(*v, "plane.width");
          if (!r.has_value()) {
            return Unexpected(r.error());
          }
          width = *r;
        }
        if (const auto* v = item.find("depth")) {
          auto r = ReadFloat(*v, "plane.depth");
          if (!r.has_value()) {
            return Unexpected(r.error());
          }
          depth = *r;
        }
        if (const auto* v = item.find("color")) {
          auto r = ReadColor(*v, "plane.color");
          if (!r.has_value()) {
            return Unexpected(r.error());
          }
          color = *r;
        }
        data = MakePlane(width, depth, color);
      } else {
        return MakeError(Render3DErrorCode::ParseError, "unknown mesh type '" + type + "'");
      }
      auto meshRes = Mesh::Create(std::move(data), limits);
      if (!meshRes.has_value()) {
        return Unexpected(meshRes.error());
      }
      namedMeshes[name] = std::move(*meshRes);
    }
  }

  // Instances.
  if (const json::JsonValue* ij = root.find("instances")) {
    const auto* arr = ij->asArray();
    if (!arr) {
      return MakeError(Render3DErrorCode::ParseError, "'instances' must be an array");
    }
    if (arr->size() > limits.maxInstances) {
      return MakeError(Render3DErrorCode::LimitExceeded, "instance count exceeds maxInstances");
    }
    out.scene.instances.reserve(arr->size());
    for (const json::JsonValue& item : *arr) {
      if (!item.isObject()) {
        return MakeError(Render3DErrorCode::ParseError, "instance entry must be an object");
      }
      const auto* meshNameVal = item.find("mesh");
      if (!meshNameVal || !meshNameVal->asString()) {
        return MakeError(Render3DErrorCode::ParseError, "instance requires 'mesh' name");
      }
      auto it = namedMeshes.find(*meshNameVal->asString());
      if (it == namedMeshes.end()) {
        return MakeError(Render3DErrorCode::NotFound,
                         "unknown mesh '" + *meshNameVal->asString() + "'");
      }
      Vector3f pos{0, 0, 0};
      Vector3f rotDeg{0, 0, 0};
      Vector3f scale{1, 1, 1};
      if (const auto* v = item.find("position")) {
        auto r = ReadVec3(*v, "instance.position");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        pos = *r;
      }
      if (const auto* v = item.find("rotationDegrees")) {
        auto r = ReadVec3(*v, "instance.rotationDegrees");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        rotDeg = *r;
      }
      if (const auto* v = item.find("scale")) {
        auto r = ReadVec3(*v, "instance.scale");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        scale = *r;
      }
      MeshInstance inst;
      inst.mesh = it->second;
      inst.worldFromModel = Matrix4f::Translate(pos) * Matrix4f::RotateY(rotDeg.y * kDegToRad) *
                            Matrix4f::RotateX(rotDeg.x * kDegToRad) *
                            Matrix4f::RotateZ(rotDeg.z * kDegToRad) * Matrix4f::Scale(scale);
      if (const auto* v = item.find("tint")) {
        auto r = ReadColor(*v, "instance.tint");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        inst.tint = *r;
      }
      if (const auto* v = item.find("doubleSided")) {
        auto r = ReadBool(*v, "instance.doubleSided");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        inst.doubleSided = *r;
      }
      if (const auto* v = item.find("lit")) {
        auto r = ReadBool(*v, "instance.lit");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        inst.lit = *r;
      }
      if (const auto* v = item.find("castShadow")) {
        auto r = ReadBool(*v, "instance.castShadow");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        inst.castShadow = *r;
      }
      if (const auto* v = item.find("receiveShadow")) {
        auto r = ReadBool(*v, "instance.receiveShadow");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        inst.receiveShadow = *r;
      }
      if (const auto* v = item.find("outline")) {
        auto r = ReadBool(*v, "instance.outline");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        inst.outline = *r;
      }
      if (const auto* v = item.find("outlineGroup")) {
        auto r = ReadUint(*v, "instance.outlineGroup");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        inst.outlineGroup = *r;
      }
      if (const auto* v = item.find("receiveDecals")) {
        auto r = ReadBool(*v, "instance.receiveDecals");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        inst.receiveDecals = *r;
      }
      out.scene.instances.push_back(std::move(inst));
    }
  }

  // Cards.
  if (const json::JsonValue* cj = root.find("cards")) {
    const auto* arr = cj->asArray();
    if (!arr) {
      return MakeError(Render3DErrorCode::ParseError, "'cards' must be an array");
    }
    if (arr->size() > limits.maxCards) {
      return MakeError(Render3DErrorCode::LimitExceeded, "card count exceeds maxCards");
    }
    out.scene.cards.reserve(arr->size());
    for (const json::JsonValue& item : *arr) {
      if (!item.isObject()) {
        return MakeError(Render3DErrorCode::ParseError, "card entry must be an object");
      }
      auto svgRes = ParseSvgSource(item, baseDir);
      if (!svgRes.has_value()) {
        return Unexpected(svgRes.error());
      }
      SvgCard card;
      card.svg = std::move(*svgRes);
      if (const auto* v = item.find("basePosition")) {
        auto r = ReadVec3(*v, "card.basePosition");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        card.basePosition = *r;
      }
      if (const auto* v = item.find("width")) {
        auto r = ReadFloat(*v, "card.width");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        card.width = *r;
      }
      if (const auto* v = item.find("height")) {
        auto r = ReadFloat(*v, "card.height");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        card.height = *r;
      }
      if (const auto* v = item.find("yawDegrees")) {
        auto r = ReadFloat(*v, "card.yawDegrees");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        card.yawRadians = *r * kDegToRad;
      }
      if (const auto* v = item.find("faceCamera")) {
        auto r = ReadBool(*v, "card.faceCamera");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        card.faceCamera = *r;
      }
      if (const auto* v = item.find("tint")) {
        auto r = ReadColor(*v, "card.tint");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        card.tint = *r;
      }
      if (const auto* v = item.find("castShadow")) {
        auto r = ReadBool(*v, "card.castShadow");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        card.castShadow = *r;
      }
      if (const auto* v = item.find("receiveShadow")) {
        auto r = ReadBool(*v, "card.receiveShadow");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        card.receiveShadow = *r;
      }
      if (const auto* v = item.find("lit")) {
        auto r = ReadBool(*v, "card.lit");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        card.lit = *r;
      }
      if (const auto* v = item.find("explicitWidthPx")) {
        auto r = ReadUint(*v, "card.explicitWidthPx");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        card.explicitWidthPx = *r;
      }
      if (const auto* v = item.find("explicitHeightPx")) {
        auto r = ReadUint(*v, "card.explicitHeightPx");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        card.explicitHeightPx = *r;
      }
      out.scene.cards.push_back(std::move(card));
    }
  }

  // Decals.
  if (const json::JsonValue* dj = root.find("decals")) {
    const auto* arr = dj->asArray();
    if (!arr) {
      return MakeError(Render3DErrorCode::ParseError, "'decals' must be an array");
    }
    if (arr->size() > limits.maxDecals) {
      return MakeError(Render3DErrorCode::LimitExceeded, "decal count exceeds maxDecals");
    }
    out.scene.decals.reserve(arr->size());
    for (const json::JsonValue& item : *arr) {
      if (!item.isObject()) {
        return MakeError(Render3DErrorCode::ParseError, "decal entry must be an object");
      }
      auto svgRes = ParseSvgSource(item, baseDir);
      if (!svgRes.has_value()) {
        return Unexpected(svgRes.error());
      }
      SvgDecal decal;
      decal.svg = std::move(*svgRes);
      if (const auto* v = item.find("position")) {
        auto r = ReadVec3(*v, "decal.position");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        decal.position = *r;
      }
      if (const auto* v = item.find("size")) {
        auto r = ReadVec2(*v, "decal.size");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        decal.size = *r;
      }
      if (const auto* v = item.find("rotationDegrees")) {
        auto r = ReadFloat(*v, "decal.rotationDegrees");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        decal.rotationRadians = *r * kDegToRad;
      }
      if (const auto* v = item.find("elevationOffset")) {
        auto r = ReadFloat(*v, "decal.elevationOffset");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        decal.elevationOffset = *r;
      }
      if (const auto* v = item.find("tint")) {
        auto r = ReadColor(*v, "decal.tint");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        decal.tint = *r;
      }
      if (const auto* v = item.find("lit")) {
        auto r = ReadBool(*v, "decal.lit");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        decal.lit = *r;
      }
      if (const auto* v = item.find("receiveShadow")) {
        auto r = ReadBool(*v, "decal.receiveShadow");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        decal.receiveShadow = *r;
      }
      if (const auto* v = item.find("explicitWidthPx")) {
        auto r = ReadUint(*v, "decal.explicitWidthPx");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        decal.explicitWidthPx = *r;
      }
      if (const auto* v = item.find("explicitHeightPx")) {
        auto r = ReadUint(*v, "decal.explicitHeightPx");
        if (!r.has_value()) {
          return Unexpected(r.error());
        }
        decal.explicitHeightPx = *r;
      }
      out.scene.decals.push_back(std::move(decal));
    }
  }

  return out;
}

Expected<LoadedScene, Render3DError> LoadSceneJsonFile(const std::filesystem::path& path,
                                                       const Render3DLimits& limits) {
  auto fileRes = ReadFileBounded(path, kMaxSceneJsonBytes);
  const auto* text = std::get_if<std::string>(&fileRes);
  if (!text) {
    return MakeError(Render3DErrorCode::IoError,
                     "failed to read scene file '" + path.string() + "'");
  }
  return LoadSceneJson(*text, path.parent_path(), limits);
}

Expected<void, Render3DError> WriteRgbaPngFile(const std::filesystem::path& path,
                                               const RgbaImage& image) {
  if (image.width == 0 || image.height == 0 ||
      image.pixels.size() != static_cast<size_t>(image.width) * image.height * 4u) {
    return MakeError(Render3DErrorCode::InvalidArgument, "invalid RgbaImage dimensions or bytes");
  }
  const int ok =
      stbi_write_png(path.c_str(), static_cast<int>(image.width), static_cast<int>(image.height), 4,
                     image.pixels.data(), static_cast<int>(image.width * 4u));
  if (ok == 0) {
    return MakeError(Render3DErrorCode::IoError, "failed to write PNG '" + path.string() + "'");
  }
  return {};
}

}  // namespace donner::engine::render3d
