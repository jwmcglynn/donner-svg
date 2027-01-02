#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/Expected.h"
#include "donner/base/Vector2.h"
#include "donner/css/Color.h"
#include "donner/engine/particles/ParticleLimits.h"

namespace donner::engine {

/// Error returned when parsing, validating, or rendering a particle effect fails.
struct ParticleError {
  /// Machine-readable error category.
  enum class Code : std::uint8_t {
    InvalidSyntax,       ///< Malformed JSON, color, or attribute syntax.
    InvalidValue,        ///< Semantically invalid or non-finite parameter value.
    LimitExceeded,       ///< Input or configuration exceeds \ref ParticleLimits.
    UnsupportedFeature,  ///< Feature is not available in the requested mode.
    IoError,             ///< File read or write failed.
  };

  Code code = Code::InvalidValue;  ///< Error category.
  std::string message;             ///< Human-readable diagnostic.
  std::size_t offset = 0;          ///< Optional byte offset into the source text.

  /// Equality comparison.
  bool operator==(const ParticleError& other) const = default;
};

/// Stream formatter for \ref ParticleError::Code.
std::ostream& operator<<(std::ostream& os, ParticleError::Code code);

/// Stream formatter for \ref ParticleError.
std::ostream& operator<<(std::ostream& os, const ParticleError& error);

/// Linear-range RGBA color with components in `[0, 1]`.
struct ParticleColor {
  float r = 1.0f;  ///< Red channel in `[0, 1]`.
  float g = 1.0f;  ///< Green channel in `[0, 1]`.
  float b = 1.0f;  ///< Blue channel in `[0, 1]`.
  float a = 1.0f;  ///< Alpha channel in `[0, 1]`.

  /// Construct opaque white.
  constexpr ParticleColor() = default;

  /// Construct from normalized float channels.
  constexpr ParticleColor(float red, float green, float blue, float alpha = 1.0f)
      : r(red), g(green), b(blue), a(alpha) {}

  /// Convert from 8-bit \ref css::RGBA.
  static constexpr ParticleColor FromRgba(css::RGBA rgba) {
    return ParticleColor(static_cast<float>(rgba.r) / 255.0f, static_cast<float>(rgba.g) / 255.0f,
                         static_cast<float>(rgba.b) / 255.0f, static_cast<float>(rgba.a) / 255.0f);
  }

  /// Parse `#rgb`, `#rgba`, `#rrggbb`, or `#rrggbbaa`.
  [[nodiscard]] static Expected<ParticleColor, ParticleError> FromHex(std::string_view hex);

  /// Convert to 8-bit \ref css::RGBA with clamping and rounding.
  [[nodiscard]] css::RGBA toRgba() const;

  /// Component-wise linear interpolation between \p a and \p b at \p t in `[0, 1]`.
  [[nodiscard]] static ParticleColor Lerp(const ParticleColor& a, const ParticleColor& b, double t);

  /// Component-wise modulation.
  [[nodiscard]] static ParticleColor Multiply(const ParticleColor& a, const ParticleColor& b);

  /// Exact channel equality.
  bool operator==(const ParticleColor& other) const = default;
};

/// Stream formatter for \ref ParticleColor.
std::ostream& operator<<(std::ostream& os, const ParticleColor& color);

/// One keyframe in an \ref AnimationCurve.
struct CurveKeyframe {
  double time = 0.0;        ///< Normalized time in `[0, 1]`.
  double value = 0.0;       ///< Value at \ref time.
  double inTangent = 0.0;   ///< Incoming Hermite slope (dValue/dTime).
  double outTangent = 0.0;  ///< Outgoing Hermite slope (dValue/dTime).
  bool linear = true;       ///< When true, interpolate linearly to the next key.

  /// Equality comparison.
  bool operator==(const CurveKeyframe& other) const = default;
};

/// Piecewise linear or cubic Hermite curve evaluated over `[0, 1]`.
struct AnimationCurve {
  std::vector<CurveKeyframe> keys;  ///< Keyframes sorted by non-decreasing \ref CurveKeyframe::time.

  /// Build a flat constant curve.
  static AnimationCurve Constant(double value);

  /// Build a linear ramp from \p startValue at t=0 to \p endValue at t=1.
  static AnimationCurve Linear(double startValue, double endValue);

  /// Evaluate the curve at normalized time \p t (clamped to `[0, 1]`).
  [[nodiscard]] double evaluate(double t) const;

  /// Validate finite values, key count limits, and non-decreasing key times.
  [[nodiscard]] Expected<void, ParticleError> validate() const;

  /// Equality comparison.
  bool operator==(const AnimationCurve& other) const = default;
};

/// Scalar value or curve with optional random interpolation between two bounds.
struct MinMaxCurve {
  /// Evaluation mode.
  enum class Mode : std::uint8_t {
    Constant,      ///< Single constant (\ref constantMax).
    Curve,         ///< Single curve (\ref curveMax * \ref curveMultiplier).
    TwoConstants,  ///< Random blend between \ref constantMin and \ref constantMax.
    TwoCurves,     ///< Random blend between \ref curveMin and \ref curveMax.
  };

  Mode mode = Mode::Constant;    ///< Active evaluation mode.
  double constantMin = 0.0;      ///< Lower constant bound.
  double constantMax = 0.0;      ///< Constant value or upper constant bound.
  AnimationCurve curveMin;       ///< Lower curve bound.
  AnimationCurve curveMax;       ///< Curve or upper curve bound.
  double curveMultiplier = 1.0;  ///< Multiplier applied to curve evaluations.

  /// Constant scalar curve.
  static MinMaxCurve Constant(double value);

  /// Random scalar between \p minValue and \p maxValue.
  static MinMaxCurve Between(double minValue, double maxValue);

  /// Single curve scaled by \p multiplier.
  static MinMaxCurve FromCurve(AnimationCurve curve, double multiplier = 1.0);

  /// Random blend between two curves scaled by \p multiplier.
  static MinMaxCurve BetweenCurves(AnimationCurve minCurve, AnimationCurve maxCurve,
                                   double multiplier = 1.0);

  /// Evaluate at \p normalizedTime in `[0, 1]` using per-particle random \p lerpFactor in `[0, 1]`.
  [[nodiscard]] double evaluate(double normalizedTime, double lerpFactor) const;

  /// Validate finite bounds and sub-curves.
  [[nodiscard]] Expected<void, ParticleError> validate() const;

  /// Equality comparison.
  bool operator==(const MinMaxCurve& other) const = default;
};

/// Stream formatter for \ref MinMaxCurve::Mode.
std::ostream& operator<<(std::ostream& os, MinMaxCurve::Mode mode);

/// RGB color stop in a \ref ColorGradient.
struct ColorKey {
  double time = 0.0;  ///< Normalized time in `[0, 1]`.
  float r = 1.0f;     ///< Red channel in `[0, 1]`.
  float g = 1.0f;     ///< Green channel in `[0, 1]`.
  float b = 1.0f;     ///< Blue channel in `[0, 1]`.

  /// Equality comparison.
  bool operator==(const ColorKey& other) const = default;
};

/// Alpha stop in a \ref ColorGradient.
struct AlphaKey {
  double time = 0.0;    ///< Normalized time in `[0, 1]`.
  float alpha = 1.0f;   ///< Alpha channel in `[0, 1]`.

  /// Equality comparison.
  bool operator==(const AlphaKey& other) const = default;
};

/// Color gradient with independent RGB and alpha stop lists.
struct ColorGradient {
  std::vector<ColorKey> colorKeys;  ///< RGB stops sorted by time.
  std::vector<AlphaKey> alphaKeys;  ///< Alpha stops sorted by time.

  /// Solid single-color gradient.
  static ColorGradient Solid(const ParticleColor& color);

  /// Linear fade from \p startColor at t=0 to \p endColor at t=1.
  static ColorGradient Linear(const ParticleColor& startColor, const ParticleColor& endColor);

  /// Evaluate the gradient at normalized time \p t in `[0, 1]`.
  [[nodiscard]] ParticleColor evaluate(double t) const;

  /// Validate key counts, finite channels, and non-decreasing times.
  [[nodiscard]] Expected<void, ParticleError> validate() const;

  /// Equality comparison.
  bool operator==(const ColorGradient& other) const = default;
};

/// Color or gradient with optional random interpolation between two bounds.
struct MinMaxGradient {
  /// Evaluation mode.
  enum class Mode : std::uint8_t {
    Color,         ///< Single color (\ref colorMax).
    Gradient,      ///< Single gradient (\ref gradientMax).
    TwoColors,     ///< Random blend between \ref colorMin and \ref colorMax.
    TwoGradients,  ///< Random blend between \ref gradientMin and \ref gradientMax.
  };

  Mode mode = Mode::Color;     ///< Active evaluation mode.
  ParticleColor colorMin;      ///< Lower constant color bound.
  ParticleColor colorMax;      ///< Constant color or upper bound.
  ColorGradient gradientMin;   ///< Lower gradient bound.
  ColorGradient gradientMax;   ///< Gradient or upper bound.

  /// Constant solid color.
  static MinMaxGradient Solid(const ParticleColor& color);

  /// Random blend between \p minColor and \p maxColor.
  static MinMaxGradient Between(const ParticleColor& minColor, const ParticleColor& maxColor);

  /// Single gradient.
  static MinMaxGradient FromGradient(ColorGradient gradient);

  /// Random blend between two gradients.
  static MinMaxGradient BetweenGradients(ColorGradient minGradient, ColorGradient maxGradient);

  /// Evaluate at \p normalizedTime in `[0, 1]` using per-particle random \p lerpFactor in `[0, 1]`.
  [[nodiscard]] ParticleColor evaluate(double normalizedTime, double lerpFactor) const;

  /// Validate colors and sub-gradients.
  [[nodiscard]] Expected<void, ParticleError> validate() const;

  /// Equality comparison.
  bool operator==(const MinMaxGradient& other) const = default;
};

/// Stream formatter for \ref MinMaxGradient::Mode.
std::ostream& operator<<(std::ostream& os, MinMaxGradient::Mode mode);

/// Coordinate space in which simulated particles move.
enum class SimulationSpace : std::uint8_t {
  World,  ///< Particles detach into world space on spawn.
  Local,  ///< Particles remain in emitter-local coordinates and move with the emitter.
};

/// Stream formatter for \ref SimulationSpace.
std::ostream& operator<<(std::ostream& os, SimulationSpace space);

/// How emitter scale transforms affect spawned particles.
enum class ScalingMode : std::uint8_t {
  Hierarchy,  ///< Scale position, velocity, and size by emitter transform scale.
  Local,      ///< Scale by local emitter scale.
  Shape,      ///< Scale only the emission shape, not particle size.
};

/// Stream formatter for \ref ScalingMode.
std::ostream& operator<<(std::ostream& os, ScalingMode mode);

/// Geometric region from which particles are emitted.
enum class ShapeType : std::uint8_t {
  Point,       ///< Single point at the emitter origin.
  Circle,      ///< Filled disk of \ref ShapeModule::radius and \ref ShapeModule::arcDegrees.
  CircleEdge,  ///< Circumference of \ref ShapeModule::radius and \ref ShapeModule::arcDegrees.
  Cone,        ///< 2D cone with base \ref ShapeModule::radius and opening \ref ShapeModule::angleDegrees.
  Edge,        ///< Line segment of half-length \ref ShapeModule::radius along local X.
  Box,         ///< Axis-aligned rectangle of \ref ShapeModule::boxSize centered at origin.
};

/// Stream formatter for \ref ShapeType.
std::ostream& operator<<(std::ostream& os, ShapeType type);

/// Compositing blend mode for particle visuals.
enum class BlendMode : std::uint8_t {
  Normal,    ///< Standard alpha blending (source-over).
  Additive,  ///< Additive blending (maps to SVG `plus-lighter`).
};

/// Stream formatter for \ref BlendMode.
std::ostream& operator<<(std::ostream& os, BlendMode mode);

/// Particle quad/shape orientation mode.
enum class RenderMode : std::uint8_t {
  Billboard,           ///< Standard oriented shape/sprite.
  StretchedBillboard,  ///< Stretched along particle velocity vector.
};

/// Stream formatter for \ref RenderMode.
std::ostream& operator<<(std::ostream& os, RenderMode mode);

/// Draw ordering for live particles.
enum class SortMode : std::uint8_t {
  None,           ///< Insertion/pool order.
  OldestFirst,    ///< Oldest particles drawn first (youngest on top).
  YoungestFirst,  ///< Youngest particles drawn first (oldest on top).
};

/// Stream formatter for \ref SortMode.
std::ostream& operator<<(std::ostream& os, SortMode mode);

/// Event that activates a sub-emitter.
enum class SubEmitterTrigger : std::uint8_t {
  Birth,   ///< Trigger when a parent particle spawns.
  Death,   ///< Trigger when a parent particle's lifetime expires.
  Manual,  ///< Triggered explicitly via API.
};

/// Stream formatter for \ref SubEmitterTrigger.
std::ostream& operator<<(std::ostream& os, SubEmitterTrigger trigger);

/// Built-in vector shape for particles without an external SVG element or sprite.
enum class BuiltinShapeKind : std::uint8_t {
  Circle,   ///< Unit circle of radius \ref VisualDescription::baseRadius.
  Square,   ///< Centered square of half-extent \ref VisualDescription::baseRadius.
  Diamond,  ///< Rotated 4-point diamond of radius \ref VisualDescription::baseRadius.
  Star,     ///< 5-point star of outer radius \ref VisualDescription::baseRadius.
};

/// Stream formatter for \ref BuiltinShapeKind.
std::ostream& operator<<(std::ostream& os, BuiltinShapeKind kind);

/// Kind of visual asset drawn for each particle.
enum class VisualKind : std::uint8_t {
  BuiltinShape,   ///< Built-in procedural SVG path shape.
  SvgElementRef,  ///< Reference to an SVG element `#id` in the target document.
  SvgPath,        ///< Custom SVG path `d` string.
  Sprite,         ///< Raster sprite / texture sheet image.
};

/// Stream formatter for \ref VisualKind.
std::ostream& operator<<(std::ostream& os, VisualKind kind);

/// Scheduled burst of particles within an emitter's duration.
struct Burst {
  double time = 0.0;              ///< Trigger time in seconds within the emitter cycle.
  std::uint32_t minCount = 0;     ///< Minimum particles to emit.
  std::uint32_t maxCount = 0;     ///< Maximum particles to emit.
  std::uint32_t cycles = 1;       ///< Number of times to repeat (`0` means infinite while playing).
  double interval = 0.01;         ///< Seconds between repeated cycles.
  double probability = 1.0;       ///< Probability in `[0, 1]` that each cycle fires.

  /// Equality comparison.
  bool operator==(const Burst& other) const = default;
};

/// Continuous and burst emission settings.
struct EmissionModule {
  bool enabled = true;                                         ///< Whether emission is active.
  MinMaxCurve rateOverTime = MinMaxCurve::Constant(10.0);      ///< Particles per second.
  MinMaxCurve rateOverDistance = MinMaxCurve::Constant(0.0);   ///< Particles per unit traveled.
  std::vector<Burst> bursts;                                   ///< Timed burst table.

  /// Equality comparison.
  bool operator==(const EmissionModule& other) const = default;
};

/// Emission shape geometry and direction settings.
struct ShapeModule {
  bool enabled = true;                     ///< When false, emits from origin along +Y.
  ShapeType type = ShapeType::Point;       ///< Emitter geometry.
  double radius = 0.0;                     ///< Disk/ring/cone-base radius or edge half-width.
  double angleDegrees = 25.0;              ///< Cone half-opening angle in degrees.
  double arcDegrees = 360.0;               ///< Angular sector in degrees for circle/edge shapes.
  double length = 0.0;                     ///< Cone length along emission axis.
  Vector2d boxSize = Vector2d(1.0, 1.0);   ///< Width and height for \ref ShapeType::Box.
  double randomDirectionAmount = 0.0;      ///< Blend factor in `[0, 1]` toward random direction.
  bool alignToDirection = false;           ///< Orient initial rotation to velocity direction.

  /// Equality comparison.
  bool operator==(const ShapeModule& other) const = default;
};

/// Additional velocity applied over each particle's normalized lifetime.
struct VelocityOverLifetimeModule {
  bool enabled = false;                                 ///< Whether module is active.
  SimulationSpace space = SimulationSpace::Local;       ///< Space of x/y components.
  MinMaxCurve x = MinMaxCurve::Constant(0.0);           ///< X velocity offset (units/s).
  MinMaxCurve y = MinMaxCurve::Constant(0.0);           ///< Y velocity offset (units/s).
  MinMaxCurve radial = MinMaxCurve::Constant(0.0);      ///< Outward radial speed from emitter center.

  /// Equality comparison.
  bool operator==(const VelocityOverLifetimeModule& other) const = default;
};

/// Speed cap and damping applied over particle lifetime.
struct LimitVelocityOverLifetimeModule {
  bool enabled = false;                            ///< Whether module is active.
  MinMaxCurve limit = MinMaxCurve::Constant(1.0);  ///< Target maximum speed (units/s).
  double dampen = 0.0;                             ///< Fraction in `[0, 1]` of excess speed damped.

  /// Equality comparison.
  bool operator==(const LimitVelocityOverLifetimeModule& other) const = default;
};

/// Size multiplier evaluated over particle lifetime.
struct SizeOverLifetimeModule {
  bool enabled = false;                            ///< Whether module is active.
  MinMaxCurve curve = MinMaxCurve::Constant(1.0);  ///< Scale multiplier over normalized lifetime.

  /// Equality comparison.
  bool operator==(const SizeOverLifetimeModule& other) const = default;
};

/// Angular velocity evaluated over particle lifetime.
struct RotationOverLifetimeModule {
  bool enabled = false;                                      ///< Whether module is active.
  MinMaxCurve angularVelocity = MinMaxCurve::Constant(0.0);  ///< Radians per second.

  /// Equality comparison.
  bool operator==(const RotationOverLifetimeModule& other) const = default;
};

/// Color multiplier gradient evaluated over particle lifetime.
struct ColorOverLifetimeModule {
  bool enabled = false;                                                    ///< Whether module is active.
  MinMaxGradient gradient = MinMaxGradient::Solid(ParticleColor());        ///< Color multiplier.

  /// Equality comparison.
  bool operator==(const ColorOverLifetimeModule& other) const = default;
};

/// Seeded multi-octave 2D noise turbulence.
struct NoiseModule {
  bool enabled = false;                               ///< Whether module is active.
  MinMaxCurve strength = MinMaxCurve::Constant(0.0);  ///< Turbulence amplitude.
  double frequency = 1.0;                             ///< Spatial frequency.
  double scrollSpeed = 0.0;                           ///< Temporal scroll rate.
  std::uint32_t octaves = 1;                          ///< Fractal octave count in `[1, kMaxNoiseOctaves]`.
  double positionAmount = 1.0;                        ///< Position perturbation weight.
  double rotationAmount = 0.0;                        ///< Rotation perturbation weight (rad).
  double sizeAmount = 0.0;                            ///< Size perturbation weight.

  /// Equality comparison.
  bool operator==(const NoiseModule& other) const = default;
};

/// Flipbook sprite sheet animation over particle lifetime.
struct TextureSheetModule {
  bool enabled = false;                                                          ///< Whether module is active.
  std::uint32_t tilesX = 1;                                                      ///< Columns in sprite grid.
  std::uint32_t tilesY = 1;                                                      ///< Rows in sprite grid.
  MinMaxCurve frameOverTime = MinMaxCurve::FromCurve(AnimationCurve::Linear(0.0, 1.0));  ///< Normalized frame progression.
  MinMaxCurve startFrame = MinMaxCurve::Constant(0.0);                           ///< Initial frame offset in `[0, 1]`.
  double cycles = 1.0;                                                           ///< Number of animation cycles per lifetime.

  /// Equality comparison.
  bool operator==(const TextureSheetModule& other) const = default;
};

/// Sub-emitter binding triggered by parent particle events.
struct SubEmitterEntry {
  SubEmitterTrigger trigger = SubEmitterTrigger::Death;  ///< Trigger event.
  std::string emitterName;                               ///< Target emitter name in \ref ParticleEffectDescription::subEmitters.
  std::optional<std::size_t> emitterIndex;               ///< Optional direct index into subEmitters.
  double emitProbability = 1.0;                          ///< Probability in `[0, 1]` to trigger.
  bool inheritPosition = true;                           ///< Spawn at parent particle position.
  bool inheritColor = false;                             ///< Multiply child color by parent color.
  bool inheritSize = false;                              ///< Multiply child size by parent size.
  std::uint32_t emitCount = 1;                           ///< Particles to emit per trigger.

  /// Equality comparison.
  bool operator==(const SubEmitterEntry& other) const = default;
};

/// Ribbon trail settings recorded behind live particles.
struct TrailsModule {
  bool enabled = false;                                                     ///< Whether trails are active.
  double ratio = 1.0;                                                       ///< Fraction in `[0, 1]` of particles receiving trails.
  MinMaxCurve lifetime = MinMaxCurve::Constant(0.5);                        ///< Trail point lifetime as fraction of particle lifetime.
  double minVertexDistance = 2.0;                                           ///< Minimum distance before recording a new vertex.
  MinMaxCurve widthOverTrail = MinMaxCurve::Constant(1.0);                  ///< Width multiplier along trail `[0=head, 1=tail]`.
  MinMaxGradient colorOverLifetime = MinMaxGradient::Solid(ParticleColor());///< Color over particle lifetime.
  MinMaxGradient colorOverTrail = MinMaxGradient::Solid(ParticleColor());   ///< Color along trail `[0=head, 1=tail]`.
  bool inheritParticleColor = true;                                         ///< Multiply trail color by particle color.
  bool dieWithParticles = true;                                             ///< Clear trail when its owning particle dies.
  std::uint32_t maxPointsPerParticle = 32;                                  ///< Max vertices per trail.

  /// Equality comparison.
  bool operator==(const TrailsModule& other) const = default;
};

/// Visual representation for particles produced by an emitter.
struct VisualDescription {
  VisualKind kind = VisualKind::BuiltinShape;            ///< Visual source kind.
  BuiltinShapeKind builtinShape = BuiltinShapeKind::Circle;  ///< Shape used when \ref kind is \ref VisualKind::BuiltinShape.
  std::string svgHref;                                   ///< `#id` reference for \ref VisualKind::SvgElementRef.
  std::string svgPathData;                               ///< SVG path `d` string for \ref VisualKind::SvgPath.
  std::string spritePath;                                ///< Optional image path for \ref VisualKind::Sprite.
  double baseRadius = 4.0;                               ///< Base visual radius in SVG user units at size 1.0.

  /// Equality comparison.
  bool operator==(const VisualDescription& other) const = default;
};

/// Full configuration of a single particle emitter.
struct EmitterDescription {
  std::string name;                                              ///< Optional emitter identifier.
  double duration = 5.0;                                         ///< Emitter cycle length in seconds.
  bool loop = true;                                              ///< Restart cycle automatically after \ref duration.
  bool prewarm = false;                                          ///< Simulate one full cycle on start when \ref loop is true.
  bool playOnAwake = true;                                       ///< Start playing automatically when created.
  double simulationSpeed = 1.0;                                  ///< Time multiplier for simulation.
  MinMaxCurve startDelay = MinMaxCurve::Constant(0.0);           ///< Start delay in seconds.
  MinMaxCurve startLifetime = MinMaxCurve::Constant(1.0);        ///< Initial particle lifetime in seconds.
  MinMaxCurve startSpeed = MinMaxCurve::Constant(50.0);          ///< Initial particle speed in units/s.
  MinMaxCurve startSize = MinMaxCurve::Constant(1.0);            ///< Initial particle scale multiplier.
  MinMaxCurve startRotation = MinMaxCurve::Constant(0.0);        ///< Initial particle rotation in radians.
  MinMaxGradient startColor = MinMaxGradient::Solid(ParticleColor());  ///< Initial particle color.
  Vector2d gravity = Vector2d(0.0, 0.0);                         ///< Gravity acceleration vector (units/s^2).
  MinMaxCurve gravityModifier = MinMaxCurve::Constant(1.0);      ///< Multiplier on \ref gravity.
  SimulationSpace space = SimulationSpace::World;                ///< World or local simulation space.
  ScalingMode scalingMode = ScalingMode::Hierarchy;              ///< Emitter transform scaling policy.
  std::uint32_t maxParticles = 1000;                             ///< Maximum live particles for this emitter.
  std::uint64_t seed = 1;                                        ///< Deterministic PRNG seed.

  EmissionModule emission;                                       ///< Rate and burst emission settings.
  ShapeModule shape;                                             ///< Emission region settings.
  VelocityOverLifetimeModule velocityOverLifetime;               ///< Velocity modulation over lifetime.
  LimitVelocityOverLifetimeModule limitVelocityOverLifetime;     ///< Speed cap and damping over lifetime.
  SizeOverLifetimeModule sizeOverLifetime;                       ///< Size curve over lifetime.
  RotationOverLifetimeModule rotationOverLifetime;               ///< Angular velocity over lifetime.
  ColorOverLifetimeModule colorOverLifetime;                     ///< Color gradient over lifetime.
  NoiseModule noise;                                             ///< Procedural turbulence settings.
  TextureSheetModule textureSheet;                               ///< Flipbook texture sheet settings.
  std::vector<SubEmitterEntry> subEmitters;                      ///< Sub-emitter bindings.
  TrailsModule trails;                                           ///< Ribbon trail settings.

  RenderMode renderMode = RenderMode::Billboard;                 ///< Billboard or stretched billboard.
  double velocityScale = 0.0;                                    ///< Velocity stretch factor for stretched billboards.
  double lengthScale = 1.0;                                      ///< Base length multiplier for stretched billboards.
  BlendMode blendMode = BlendMode::Normal;                       ///< Normal or additive blending.
  SortMode sortMode = SortMode::None;                            ///< Particle draw sort order.
  VisualDescription visual;                                      ///< Visual shape or sprite description.

  /// Validate every field and module against \ref ParticleLimits and finiteness rules.
  [[nodiscard]] Expected<void, ParticleError> validate() const;

  /// Equality comparison.
  bool operator==(const EmitterDescription& other) const = default;
};

/// Complete particle effect composed of one or more root emitters and optional sub-emitters.
struct ParticleEffectDescription {
  std::vector<EmitterDescription> emitters;     ///< Root emitters played together.
  std::vector<EmitterDescription> subEmitters;  ///< Sub-emitter definitions referenced by name or index.

  /// Convenience builder for a single-emitter effect.
  static ParticleEffectDescription FromEmitter(EmitterDescription emitter);

  /// Validate every emitter, sub-emitter reference, and total resource bounds.
  [[nodiscard]] Expected<void, ParticleError> validate() const;

  /// Equality comparison.
  bool operator==(const ParticleEffectDescription& other) const = default;
};

}  // namespace donner::engine
