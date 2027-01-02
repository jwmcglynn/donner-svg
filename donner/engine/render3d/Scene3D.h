#pragma once
/// @file
/// Scene description consumed by \ref donner::engine::render3d::Renderer3D.

#include <cstdint>
#include <memory>
#include <vector>

#include "donner/engine/render3d/Math3d.h"
#include "donner/engine/render3d/Mesh.h"
#include "donner/engine/render3d/SvgTextureCache.h"
#include "donner/engine/render3d/Texture.h"

namespace donner::engine::render3d {

/// Camera projection kind.
enum class Projection : uint8_t {
  Perspective,   //!< Perspective projection with a vertical field of view.
  Orthographic,  //!< Parallel projection with a fixed view height in world units.
};

/// Camera placed with a look-at target.
struct Camera {
  Projection projection = Projection::Perspective;  //!< Projection kind.
  Vector3f position = {0, 5, 12};                   //!< Eye position.
  Vector3f target = {0, 0, 0};                      //!< Point looked at.
  Vector3f up = {0, 1, 0};                          //!< Approximate up direction.
  float fovYDegrees = 40.0f;  //!< Vertical field of view (perspective), in (1, 170).
  float orthoHeight = 10.0f;  //!< Visible height in world units (orthographic).
  float nearZ = 0.1f;         //!< Near plane distance, greater than zero.
  float farZ = 200.0f;        //!< Far plane distance, greater than the near distance.
};

/// One directional light with banded ("toon") shading.
struct ToonLight {
  Vector3f direction = {-0.45f, -1.0f, -0.35f};  //!< Direction the light travels; normalized.
  Vector3f lightColor = {1.0f, 0.98f, 0.94f};    //!< Multiplier of the lit band.
  /// Multiplier of the shadow band. A tinted color instead of black keeps shadows drawn-looking.
  Vector3f shadowColor = {0.60f, 0.66f, 0.86f};
  uint32_t steps = 3;  //!< Number of bands: 2 (shadow, lit) or 3 (shadow, middle, lit).
  /// Lambert value (cosine of the surface to light angle) where the shadow band ends.
  float shadowThreshold = 0.05f;
  float midThreshold = 0.55f;     //!< Lambert value where the middle band ends (3 steps only).
  float midWeight = 0.55f;        //!< Middle band color: 0 = shadow color, 1 = light color.
  bool castShadows = true;        //!< Render a shadow map.
  uint32_t shadowMapSize = 2048;  //!< Shadow map edge length in texels.
};

/// Stepped rim light on surfaces seen at a grazing angle.
struct RimLight {
  bool enabled = true;                  //!< Whether rim light is drawn.
  Vector3f color = {1.0f, 1.0f, 1.0f};  //!< Rim color.
  float threshold = 0.72f;  //!< `1 - dot(normal, view)` above which the rim shows, in (0, 1).
  float strength = 0.35f;   //!< Mix towards the rim color, in [0, 1].
};

/// Silhouette and crease lines of even screen width.
struct OutlineStyle {
  bool enabled = true;                     //!< Whether lines are drawn.
  float widthPx = 2.0f;                    //!< Line width in output pixels.
  Vector3f color = {0.16f, 0.17f, 0.24f};  //!< Line color.
  float creaseAngleDegrees = 40.0f;        //!< Normal angle that counts as a crease.
  float depthJump = 0.03f;  //!< Relative depth jump inside one outline group that draws a line.
};

/// Distance fog drawn in flat bands.
struct FogStyle {
  bool enabled = true;                     //!< Whether fog is applied.
  Vector3f color = {0.86f, 0.90f, 0.97f};  //!< Fog color.
  float start = 18.0f;                     //!< Distance where fog begins.
  float end = 60.0f;                       //!< Distance of full fog.
  uint32_t bands = 4;                      //!< Number of flat bands, at least 1.
  float maxAmount = 0.75f;                 //!< Fog mix at full distance, in [0, 1].
};

/// Sky gradient in flat bands, from the horizon up.
struct SkyStyle {
  Vector3f horizonColor = {0.86f, 0.91f, 0.98f};  //!< Color at the horizon.
  Vector3f zenithColor = {0.47f, 0.66f, 0.90f};   //!< Color at the top.
  uint32_t bands = 5;                             //!< Number of flat bands, at least 1.
  float topElevation = 0.6f;  //!< Sine of the view elevation that reaches the top color.
};

/// One placed mesh.
struct MeshInstance {
  std::shared_ptr<const Mesh> mesh;              //!< Mesh; required.
  Matrix4f worldFromModel;                       //!< Model to world transform.
  Vector4f tint = {1.0f, 1.0f, 1.0f, 1.0f};      //!< Multiplies the vertex colors.
  std::shared_ptr<const Texture> texture;        //!< Optional texture multiplied with the color.
  TextureWrap textureWrap = TextureWrap::Clamp;  //!< Texture coordinate treatment.
  bool alphaCutout = false;   //!< Discard samples with texture alpha below one half.
  bool doubleSided = false;   //!< Draw back faces too; otherwise they are culled.
  bool lit = true;            //!< Apply banded lighting and rim; false shows the color as is.
  bool castShadow = true;     //!< Drawn into the shadow map.
  bool receiveShadow = true;  //!< Darkened where the shadow map says it is hidden.
  bool outline = true;        //!< Draws outlines where it is in front.
  /// Instances with the same nonzero group draw no silhouette between each other, e.g. the
  /// tiles of one floor. Zero gives the instance a group of its own.
  uint32_t outlineGroup = 0;
  bool receiveDecals = false;  //!< SVG decals may be drawn onto it.
};

/// An SVG picture standing upright in the play plane with correct 3D depth.
struct SvgCard {
  SvgSource svg;                             //!< SVG document to rasterize with Donner.
  Vector3f basePosition = {0, 0, 0};         //!< World position of the bottom-center of the card.
  float width = 1.5f;                        //!< Width in world units.
  float height = 2.0f;                       //!< Height in world units.
  float yawRadians = 0.0f;                   //!< Rotation around Y (used when faceCamera is false).
  bool faceCamera = true;                    //!< Cylindrical billboard facing the camera around Y.
  Vector4f tint = {1.0f, 1.0f, 1.0f, 1.0f};  //!< Optional RGBA tint.
  bool castShadow = true;                    //!< Casts an alpha-cutout silhouette shadow.
  bool receiveShadow = false;                //!< Darkened by the shadow map.
  bool lit = false;                          //!< Apply toon lighting (false keeps vector colors).
  uint32_t explicitWidthPx = 0;   //!< Optional fixed pixel width; 0 derives from projected size.
  uint32_t explicitHeightPx = 0;  //!< Optional fixed pixel height; 0 derives from projected size.
};

/// An SVG picture laid flat as a decal on tiles/ground surfaces.
struct SvgDecal {
  SvgSource svg;                             //!< SVG document to rasterize with Donner.
  Vector3f position = {0, 0, 0};             //!< World center on the tile surface.
  Vector2f size = {2.0f, 2.0f};              //!< World width (X) and depth (Z).
  float rotationRadians = 0.0f;              //!< Rotation around Y.
  float elevationOffset = 0.008f;            //!< Small offset along +Y to avoid z-fighting.
  Vector4f tint = {1.0f, 1.0f, 1.0f, 1.0f};  //!< Optional RGBA tint / opacity.
  bool lit = true;                           //!< Apply toon lighting from the scene light.
  bool receiveShadow = true;                 //!< Receive the flat shadow map.
  uint32_t explicitWidthPx = 0;   //!< Optional fixed pixel width; 0 derives from projected size.
  uint32_t explicitHeightPx = 0;  //!< Optional fixed pixel height; 0 derives from projected size.
};

/// Everything one frame shows.
struct Scene3D {
  Camera camera;                        //!< Camera.
  ToonLight light;                      //!< Light and shadow.
  RimLight rim;                         //!< Rim light.
  OutlineStyle outline;                 //!< Lines.
  FogStyle fog;                         //!< Fog.
  SkyStyle sky;                         //!< Background.
  std::vector<MeshInstance> instances;  //!< Placed meshes.
  std::vector<SvgCard> cards;           //!< Upright SVG cards in the play plane.
  std::vector<SvgDecal> decals;         //!< SVG decals laid onto ground/tile surfaces.
};

/// Output size and sampling of one frame.
struct FrameSettings {
  uint32_t width = 640;   //!< Output width in pixels.
  uint32_t height = 360;  //!< Output height in pixels.
  /// Samples along each axis of a pixel; the frame renders at `samplesPerAxis`x resolution and
  /// resolves `samplesPerAxis^2` samples per pixel, antialiasing edges, lines and shadow borders.
  uint32_t samplesPerAxis = 2;
};

/// Counters of the last rendered frame.
struct FrameStats {
  uint64_t trianglesSubmitted = 0;  //!< Triangles handed to the GPU (all passes).
  uint32_t instancesDrawn = 0;      //!< Mesh instances drawn.
  uint32_t cardsDrawn = 0;          //!< SVG cards drawn.
  uint32_t decalsDrawn = 0;         //!< SVG decals drawn.
  uint32_t shadowMapSize = 0;       //!< Shadow map edge length, 0 when no shadow map was drawn.
};

}  // namespace donner::engine::render3d
