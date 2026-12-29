#include "donner/svg/components/accessibility/AccessibilitySystem.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "donner/base/StringUtils.h"
#include "donner/base/Utils.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/components/ConditionalProcessingComponent.h"
#include "donner/svg/components/DocumentResourceFamilyBudget.h"
#include "donner/svg/components/ElementTypeComponent.h"
#include "donner/svg/components/IdComponent.h"
#include "donner/svg/components/RenderingInstanceComponent.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/accessibility/ElementSemantics.h"
#include "donner/svg/components/shadow/ComputedShadowTreeComponent.h"
#include "donner/svg/components/shadow/ShadowEntityComponent.h"
#include "donner/svg/components/shape/ShapeSystem.h"
#include "donner/svg/components/style/ComputedStyleComponent.h"
#include "donner/svg/components/text/ComputedTextComponent.h"
#include "donner/svg/components/text/TextContentProjection.h"
#include "donner/svg/components/text/TextPathComponent.h"
#include "donner/svg/components/text/TextSystem.h"
#include "donner/svg/core/WritingMode.h"
#include "donner/svg/properties/PropertyRegistry.h"

namespace donner::svg::components {

namespace {

using donner::components::TreeComponent;

/// Index of an \ref Occurrence.
using Index = std::uint32_t;

constexpr Index kNoIndex = std::numeric_limits<Index>::max();

/// Most work spent on assembling names and descriptions, in bytes of text. Visiting an element
/// counts as \ref kVisitWork bytes.
constexpr std::size_t kMaximumTextWork = std::size_t{4} << 20;
constexpr std::size_t kVisitWork = 16;

/// Most work spent on resolving references: the bytes of each ID list whenever it is read, and
/// \ref kVisitWork and the bytes of the ID for each tree in which an ID is looked up.
constexpr std::size_t kMaximumReferenceWork = std::size_t{8} << 20;

/// Most work spent on the bounds of the parts of `text` elements: one for each ancestor of a part
/// in the same `text`.
constexpr std::size_t kMaximumTextBoundsWork = std::size_t{1} << 18;

/// Most work spent on the bounds of instances, in units of \ref CircleClipGeometryBudget.
constexpr std::size_t kMaximumInstanceBoundsWork = 4 * CircleClipGeometryBudget::kMaximumWork;

/// Most work spent on laying out text again for each of its instances: \ref kSpanLayoutWork for
/// each span, whose style and font are resolved again, and one for each byte of text. This is
/// enough for \ref ShadowTreeResourceBudget::kMaximumInstances labels of one span and 32 bytes.
/// Such a unit takes far longer than one of \ref CircleClipGeometryBudget.
constexpr std::size_t kMaximumInstanceLayoutWork = std::size_t{1} << 18;
constexpr std::size_t kSpanLayoutWork = 32;

/// Most child nodes that instances of `text` elements read from their sources. The limits of the
/// shadow trees do not cover them, because an instance has no text nodes of its own.
constexpr std::size_t kMaximumInstanceTextChildren = std::size_t{1} << 18;

/// Deepest nesting of elements that names and descriptions are collected from.
constexpr std::size_t kMaximumNameDepth = 256;

/// How the SVG Accessibility API Mappings treat an element without a `role` attribute.
enum class Mapping : std::uint8_t {
  NoObject,    //!< It has no accessible object, whatever its attributes are.
  IfSemantic,  //!< It has one if the author gives it semantics.
  Always,      //!< It has one if it is rendered.
};

/// Default semantics of an element.
struct DefaultMapping {
  Mapping mapping = Mapping::NoObject;
  AccessibilityRole role = AccessibilityRole::Generic;
};

/// Elements that can have an accessible object, except for links.
constexpr auto kDefaultMappings = std::to_array<std::pair<ElementType, DefaultMapping>>({
    {ElementType::SVG, {Mapping::Always, AccessibilityRole::GraphicsDocument}},
    {ElementType::Text, {Mapping::Always, AccessibilityRole::Group}},
    {ElementType::A, {Mapping::IfSemantic, AccessibilityRole::Group}},
    {ElementType::ForeignObject, {Mapping::IfSemantic, AccessibilityRole::Group}},
    {ElementType::G, {Mapping::IfSemantic, AccessibilityRole::Group}},
    {ElementType::TextPath, {Mapping::IfSemantic, AccessibilityRole::Group}},
    {ElementType::TSpan, {Mapping::IfSemantic, AccessibilityRole::Group}},
    {ElementType::Image, {Mapping::IfSemantic, AccessibilityRole::Img}},
    {ElementType::Circle, {Mapping::IfSemantic, AccessibilityRole::GraphicsSymbol}},
    {ElementType::Ellipse, {Mapping::IfSemantic, AccessibilityRole::GraphicsSymbol}},
    {ElementType::Line, {Mapping::IfSemantic, AccessibilityRole::GraphicsSymbol}},
    {ElementType::Path, {Mapping::IfSemantic, AccessibilityRole::GraphicsSymbol}},
    {ElementType::Polygon, {Mapping::IfSemantic, AccessibilityRole::GraphicsSymbol}},
    {ElementType::Polyline, {Mapping::IfSemantic, AccessibilityRole::GraphicsSymbol}},
    {ElementType::Rect, {Mapping::IfSemantic, AccessibilityRole::GraphicsSymbol}},
    {ElementType::Symbol, {Mapping::IfSemantic, AccessibilityRole::GraphicsObject}},
    {ElementType::Use, {Mapping::IfSemantic, AccessibilityRole::GraphicsObject}},
});

/// See https://www.w3.org/TR/svg-aam-1.0/#mapping_role_table
DefaultMapping DefaultMappingOf(ElementType type, bool isLink) {
  if (type == ElementType::A && isLink) {
    return {Mapping::Always, AccessibilityRole::Link};
  }
  const auto it =
      std::ranges::find(kDefaultMappings, type, &std::pair<ElementType, DefaultMapping>::first);
  return it != kDefaultMappings.end() ? it->second : DefaultMapping();
}

bool IsShape(ElementType type) {
  return DefaultMappingOf(type, false).role == AccessibilityRole::GraphicsSymbol;
}

/// Whether a node with a role lists an attribute.
bool IsSupported(AriaAttribute attribute, AccessibilityRole role, bool isFocusable) {
  constexpr AriaAttributeSet kReflectedElsewhere = {AriaAttribute::Description,
                                                    AriaAttribute::Hidden, AriaAttribute::Label};
  constexpr AriaAttributeSet kFocusableSeparatorOnly = {
      AriaAttribute::Valuemax, AriaAttribute::Valuemin, AriaAttribute::Valuenow,
      AriaAttribute::Valuetext};
  const RoleTraits& traits = TraitsOf(role);
  if (kReflectedElsewhere.contains(attribute)) {
    return false;
  }
  if (attribute == AriaAttribute::Labelledby) {
    return traits.nameFrom != NameFrom::Prohibited;
  }
  if (attribute == AriaAttribute::Roledescription) {
    return role != AccessibilityRole::Generic;
  }
  if (role == AccessibilityRole::Separator && !isFocusable &&
      kFocusableSeparatorOnly.contains(attribute)) {
    return false;
  }
  return kGlobalAriaAttributes.contains(attribute) ||
         traits.supportedNonGlobalAttributes.contains(attribute);
}

/// Whether a role is a kind of https://www.w3.org/TR/wai-aria-1.2/#range
bool IsRange(AccessibilityRole role) {
  return role == AccessibilityRole::Meter || role == AccessibilityRole::Progressbar ||
         role == AccessibilityRole::Scrollbar || role == AccessibilityRole::Slider ||
         role == AccessibilityRole::Spinbutton;
}

/// Whether a role is one of those that https://www.w3.org/TR/wai-aria-1.2/#combobox allows for the
/// popup of a combo box, or a kind of one.
bool IsComboBoxPopup(AccessibilityRole role) {
  return role == AccessibilityRole::Listbox || role == AccessibilityRole::Tree ||
         role == AccessibilityRole::Grid || role == AccessibilityRole::Treegrid ||
         role == AccessibilityRole::Dialog || role == AccessibilityRole::Alertdialog;
}

/// Whether the element has bounds of its own, rather than those of its children.
bool HasOwnBounds(ElementType type) {
  return IsShape(type) || type == ElementType::Text || type == ElementType::Image ||
         type == ElementType::ForeignObject;
}

/// One element, instance of an element in a shadow tree, or text node, in tree order.
struct Occurrence {
  Entity entity = entt::null;   ///< Has the computed style and the rendering instance.
  Entity source = entt::null;   ///< Has the attributes. Equals \ref entity except in instances.
  Index parent = kNoIndex;      ///< Parent, or the `use` element for the root of its instance.
  Index end = 0;                ///< Index after the last descendant.
  std::uint32_t scope = 0;      ///< Tree whose IDs it can refer to first.
  std::uint32_t semantics = 0;  ///< Index of the \ref ElementSemantics; unused for text.
  std::uint32_t textDepth = 0;  ///< Number of ancestors in the same `text` element.
  ElementType type = ElementType::Unknown;  ///< Element type; that of the parent for text.
  bool isText = false;                      ///< Whether this is a text node.
  bool inText = false;        ///< Whether this is a `text` element or part of its content.
  bool verticalText = false;  ///< Whether this is in a `text` with a vertical writing mode.
  bool rendered = false;      ///< Whether this is part of the rendering tree.
  bool ariaHidden = false;    ///< Whether this or an ancestor has `aria-hidden="true"`.
  bool styleVisible = false;  ///< Whether this is visible or interactive by itself.
  bool perceivable = false;   ///< Whether this or a descendant is \ref styleVisible.
  bool referenced = false;    ///< Whether an element refers to this.
};

/// The document, or the instance tree of one `use` element.
struct Scope {
  std::uint32_t parent = 0;                 ///< Scope that contains the `use` element.
  std::unordered_map<RcString, Index> ids;  ///< First element with each ID.
};

/// Makes all text on paths that is measured during its lifetime share one work limit, as when a
/// document is drawn.
class ScopedTextPathWorkEpoch {
public:
  explicit ScopedTextPathWorkEpoch(Registry& registry)
      : family_(registry.ctx().get<DocumentResourceFamilyContext>().budget) {
    family_->beginTextPathMeasurementWorkEpoch();
  }
  ~ScopedTextPathWorkEpoch() { family_->endTextPathMeasurementWorkEpoch(); }

  ScopedTextPathWorkEpoch(const ScopedTextPathWorkEpoch&) = delete;
  ScopedTextPathWorkEpoch& operator=(const ScopedTextPathWorkEpoch&) = delete;

  /// Whether the limit was reached.
  bool isExceeded() const { return family_->securityStats().textPathMeasurementWorkRejected; }

private:
  std::shared_ptr<DocumentResourceFamilyBudget> family_;
};

/// Computes one tree. Every pass over the occurrences is linear. What can take more than constant
/// time for each of them has a budget, and stops when that is spent.
class TreeBuilder {
public:
  explicit TreeBuilder(Registry& registry)
      : registry_(registry),
        documentContext_(registry.ctx().get<SVGDocumentContext>()),
        semanticsReader_(documentContext_.userLanguages) {}

  AccessibilityTree build() {
    collectFailedTextPaths();
    collectOccurrences();
    measure();
    markReferencedElements();
    createNodes();
    resolveNodeReferences();
    tree_.complete = tree_.complete && semanticsReader_.isComplete() && remainingTextWork_ > 0;
    return std::move(tree_);
  }

private:
  /// What an exposed ancestor implies for the content of an element.
  struct Context {
    std::optional<std::size_t> node;      ///< Nearest exposed ancestor.
    bool childrenPresentational = false;  ///< Whether a role removes the semantics of descendants.
    bool textInName = false;              ///< Whether the name of \ref node has all of its text.
  };

  /// How an element was reached while collecting a name or description.
  struct Traversal {
    Index root = kNoIndex;       ///< Element that gets the name or description.
    bool inReference = false;    ///< An ID list names the element or an ancestor.
    bool includeHidden = false;  ///< The element that the ID list names is hidden.
    bool inComboBox = false;     ///< The element is part of the content of a combo box.
    std::size_t depth = 0;

    /// The traversal of the content of an element that was reached with this one.
    Traversal inside() const {
      return Traversal{.root = root,
                       .inReference = inReference,
                       .includeHidden = includeHidden,
                       .inComboBox = inComboBox,
                       .depth = depth + 1};
    }
  };

  enum class NameSource : std::uint8_t { None, Attribute, Title, LinkTitle, Content };

  struct Name {
    std::string text;
    NameSource source = NameSource::None;
    bool usesTitle = false;  ///< Whether the own `title` element contributed.
  };

  struct RoleAndName {
    AccessibilityRole role = AccessibilityRole::Generic;
    Name name;
  };

  /// Finds the content of each `textPath` in error, which is not rendered, see
  /// https://www.w3.org/TR/SVG2/text.html#TextPathElementHrefAttribute
  void collectFailedTextPaths() {
    for (const Entity text : registry_.view<ComputedTextComponent>()) {
      for (const auto& span : registry_.get<ComputedTextComponent>(text).spans) {
        Entity element = span.textPathFailed ? span.sourceEntity : Entity(entt::null);
        while (element != entt::null && failedTextPathContent_.insert(element).second &&
               !registry_.all_of<TextPathComponent>(element)) {
          element = registry_.get<TreeComponent>(element).parent();
        }
      }
    }
  }

  void collectOccurrences() {
    scopes_.emplace_back();
    std::vector<Occurrence> stack;
    const Entity root = documentContext_.rootEntity;
    if (root != entt::null) {
      stack.push_back(Occurrence{.entity = root, .source = root});
    }
    std::vector<Occurrence> children;
    while (!stack.empty()) {
      const Index index = static_cast<Index>(occurrences_.size());
      occurrences_.push_back(stack.back());
      stack.pop_back();
      occurrences_.back().end = index + 1;
      if (occurrences_.back().isText) {
        continue;
      }
      initializeElement(index);
      children.clear();
      appendChildren(index, children);
      stack.insert(stack.end(), children.rbegin(), children.rend());
    }
    for (Index i = static_cast<Index>(occurrences_.size()); i-- > 1;) {
      Occurrence& parent = occurrences_[occurrences_[i].parent];
      parent.end = std::max(parent.end, occurrences_[i].end);
    }
  }

  void initializeElement(Index index) {
    Occurrence& self = occurrences_[index];
    const EntityHandle source(registry_, self.source);
    self.type = source.get<ElementTypeComponent>().type();
    self.semantics = semanticsIndexOf(source);
    enterScope(index);

    const bool isTextChild = isTextContentChild(self);
    self.inText = self.type == ElementType::Text || isTextChild;
    self.textDepth = isTextChild ? occurrences_[self.parent].textDepth + 1 : 0;
    self.verticalText = isTextChild ? occurrences_[self.parent].verticalText : isVerticalText(self);
    self.rendered = isTextChild ? occurrences_[self.parent].rendered && !isTextContentHidden(self)
                                : isRendered(self);
    const RcString* hidden = semanticsOf(self).find(AriaAttribute::Hidden);
    self.ariaHidden = self.ariaHidden || (hidden != nullptr && *hidden == "true");
  }

  /// Registers the ID of an element, in a new scope if it is the root of an instance.
  void enterScope(Index index) {
    Occurrence& self = occurrences_[index];
    if (registry_.all_of<ShadowTreeRootComponent>(self.entity)) {
      scopes_.push_back(Scope{.parent = self.scope, .ids = {}});
      self.scope = static_cast<std::uint32_t>(scopes_.size() - 1);
    }
    const auto* id = registry_.try_get<IdComponent>(self.source);
    if (id == nullptr || id->id().empty()) {
      return;
    }
    // INVARIANT: Charge the IDs of instances. `use` can repeat an ID more often than the size of
    // the document suggests.
    if (self.scope == 0 || Spend(remainingReferenceWork_, id->id().size(), tree_.complete)) {
      scopes_[self.scope].ids.emplace(id->id(), index);
    }
  }

  bool isTextContentChild(const Occurrence& element) const {
    return element.parent != kNoIndex && occurrences_[element.parent].inText &&
           (element.type == ElementType::TSpan || element.type == ElementType::TextPath ||
            element.type == ElementType::A);
  }

  std::uint32_t semanticsIndexOf(EntityHandle source) {
    const auto [it, inserted] =
        semanticsIndex_.try_emplace(source.entity(), static_cast<std::uint32_t>(semantics_.size()));
    if (inserted) {
      semantics_.push_back(semanticsReader_.read(source));
      hiddenInText_.push_back(
          failedTextPathContent_.contains(source.entity()) ||
          IsTextHidden(source, /*parentHidden=*/false,
                       ConditionalProcessingContext{
                           .userLanguages = documentContext_.userLanguages,
                           .supportedExtensions = documentContext_.supportedExtensions}));
    }
    return it->second;
  }

  const ElementSemantics& semanticsOf(const Occurrence& element) const {
    return semantics_[element.semantics];
  }

  /// Whether an element that is not part of the content of a `text` element is rendered. The render
  /// tree already reflects `display`, conditional processing, `switch` and never-rendered elements.
  bool isRendered(const Occurrence& element) const {
    if (element.type == ElementType::TSpan || element.type == ElementType::TextPath) {
      return false;
    }
    if (element.type == ElementType::Symbol &&
        !registry_.all_of<ShadowTreeRootComponent>(element.entity)) {
      return false;
    }
    return registry_.all_of<RenderingInstanceComponent>(element.entity);
  }

  bool isVerticalText(const Occurrence& element) const {
    const PropertyRegistry* style = styleOf(element);
    return element.type == ElementType::Text && style != nullptr &&
           isVertical(style->writingMode.get().value());
  }

  bool isTextContentHidden(const Occurrence& element) const {
    const PropertyRegistry* style = styleOf(element);
    return hiddenInText_[element.semantics] ||
           (style != nullptr && style->display.get().value() == Display::None);
  }

  const PropertyRegistry* styleOf(const Occurrence& element) const {
    const auto* style = registry_.try_get<ComputedStyleComponent>(element.entity);
    return style != nullptr ? style->properties() : nullptr;
  }

  /**
   * Append the child elements and, in text content, the text nodes of an element. An instance does
   * not have its own text nodes, so those of its source are placed between its child elements.
   */
  void appendChildren(Index index, std::vector<Occurrence>& children) {
    const Occurrence& self = occurrences_[index];
    const std::vector<Entity> instances = instancesIn(self.entity);
    auto instance = instances.begin();
    if (self.entity == self.source) {
      appendSourceChildren(index, children);
    } else if (self.inText) {
      for (Entity child = registry_.get<TreeComponent>(self.source).firstChild();
           child != entt::null && Spend(remainingInstanceTextChildren_, 1, tree_.complete);
           child = registry_.get<TreeComponent>(child).nextSibling()) {
        if (isTextNodeIn(self, child)) {
          children.push_back(makeChild(index, child, child, true));
        } else if (instance != instances.end() && sourceOf(*instance) == child) {
          children.push_back(makeChild(index, *instance, child, false));
          ++instance;
        }
      }
    }
    for (; instance != instances.end(); ++instance) {
      children.push_back(makeChild(index, *instance, sourceOf(*instance), false));
    }
  }

  /// Appends the children of an element that is not an instance, except for its instances.
  void appendSourceChildren(Index index, std::vector<Occurrence>& children) const {
    const Occurrence& self = occurrences_[index];
    for (Entity child = registry_.get<TreeComponent>(self.entity).firstChild(); child != entt::null;
         child = registry_.get<TreeComponent>(child).nextSibling()) {
      const bool isText = isTextNodeIn(self, child);
      if (isText || isSourceElement(child)) {
        children.push_back(makeChild(index, child, child, isText));
      }
    }
  }

  Occurrence makeChild(Index parent, Entity entity, Entity source, bool isText) const {
    const Occurrence& self = occurrences_[parent];
    return Occurrence{.entity = entity,
                      .source = source,
                      .parent = parent,
                      .scope = self.scope,
                      .type = self.type,
                      .isText = isText,
                      .inText = isText,
                      .rendered = isText && self.rendered,
                      .ariaHidden = self.ariaHidden};
  }

  /// Get the children of an element that are instances of other elements.
  std::vector<Entity> instancesIn(Entity parent) const {
    std::vector<Entity> result;
    for (Entity child = registry_.get<TreeComponent>(parent).firstChild(); child != entt::null;
         child = registry_.get<TreeComponent>(child).nextSibling()) {
      if (registry_.all_of<ShadowEntityComponent>(child)) {
        result.push_back(child);
      }
    }
    return result;
  }

  bool isTextNodeIn(const Occurrence& parent, Entity child) const {
    return parent.inText && TextNodeValue(EntityHandle(registry_, child)).has_value();
  }

  bool isSourceElement(Entity entity) const {
    return registry_.all_of<ElementTypeComponent>(entity) &&
           !registry_.all_of<ShadowEntityComponent>(entity);
  }

  Entity sourceOf(Entity instance) const {
    return registry_.get<ShadowEntityComponent>(instance).lightEntity;
  }

  void measure() {
    const ScopedTextPathWorkEpoch textPathWorkEpoch(registry_);
    computeVisibilityAndBounds();
    if (textPathWorkEpoch.isExceeded()) {
      tree_.complete = false;
    }
  }

  void computeVisibilityAndBounds() {
    bounds_.resize(occurrences_.size());
    for (Index i = static_cast<Index>(occurrences_.size()); i-- > 0;) {
      Occurrence& self = occurrences_[i];
      if (self.isText || !self.rendered) {
        continue;
      }
      self.styleVisible = isVisibleOrInteractive(self);
      self.perceivable = self.perceivable || self.styleVisible ||
                         (IsShape(self.type) && hasPerceivableMarker(self));
      // INVARIANT: A measured element keeps only its own result, even if that is empty. The
      // bounds that its children added cover only the parts of a text that could be measured.
      if (HasOwnBounds(self.type) || self.inText) {
        bounds_[i] = measureElement(self);
      }
      if (self.parent != kNoIndex) {
        occurrences_[self.parent].perceivable |= self.perceivable;
        addBounds(bounds_[self.parent], bounds_[i]);
      }
    }
  }

  /// Get the bounds of an element with geometry or of a part of a text, without a stroke. Text in a
  /// vertical writing mode has none, because the text engine has only horizontal glyph cells.
  std::optional<Box2d> measureElement(const Occurrence& element) {
    if (element.verticalText || !(HasOwnBounds(element.type) || canMeasureTextPart(element))) {
      return std::nullopt;
    }
    if (element.entity != element.source) {
      return measureInstance(element);
    }
    return ShapeSystem().getShapeWorldBounds(EntityHandle(registry_, element.entity));
  }

  /**
   * Get the bounds of an instance of an element with geometry. One instance can take as much work
   * as one query elsewhere. When it is rejected, that whole share counts as spent, because the
   * budget does not tell how much was. An instance with an infinite box is rejected as well, so the
   * tree is then not complete although no limit was reached.
   */
  std::optional<Box2d> measureInstance(const Occurrence& instance) {
    if (instance.type == ElementType::Text && !canLayOutAgain(instance.source)) {
      return std::nullopt;
    }
    const std::size_t share =
        std::min(remainingInstanceBoundsWork_, CircleClipGeometryBudget::kMaximumWork);
    CircleClipGeometryBudget budget{.remainingWork = share};
    const std::optional<Box2d> bounds = ShapeSystem().getShapeWorldBounds(
        EntityHandle(registry_, instance.entity), /*includeStroke=*/false, &budget);
    remainingInstanceBoundsWork_ -= budget.rejected ? share : share - budget.remainingWork;
    tree_.complete = tree_.complete && !budget.rejected;
    return bounds;
  }

  /// Takes the work to lay out a text once more from the budget. A text that needs more than is
  /// left takes nothing, so that shorter ones can still be measured.
  bool canLayOutAgain(Entity text) {
    const std::size_t work = layoutWorkOf(text);
    if (work > remainingInstanceLayoutWork_) {
      tree_.complete = false;
      return false;
    }
    remainingInstanceLayoutWork_ -= work;
    return true;
  }

  /// The work to lay out a text, which is added up once for all of its instances.
  std::size_t layoutWorkOf(Entity text) {
    const auto [it, inserted] = layoutWork_.try_emplace(text, 0);
    if (inserted) {
      if (const auto* computed = registry_.try_get<ComputedTextComponent>(text)) {
        for (const auto& span : computed->spans) {
          it->second += kSpanLayoutWork + span.text.size();
        }
      }
    }
    return it->second;
  }

  static void addBounds(std::optional<Box2d>& total, const std::optional<Box2d>& bounds) {
    if (bounds) {
      total = total ? Box2d::Union(*total, *bounds) : bounds;
    }
  }

  /// Whether an element is a part of a `text` element whose bounds are available. Finding its text
  /// takes a step for each ancestor.
  bool canMeasureTextPart(const Occurrence& element) {
    return element.textDepth > 0 && element.entity == element.source &&
           Spend(remainingTextBoundsWork_, element.textDepth, tree_.complete);
  }

  /// See https://www.w3.org/TR/svg-aam-1.0/#exclude_elements
  bool isVisibleOrInteractive(const Occurrence& element) const {
    const PropertyRegistry* style = styleOf(element);
    if (style == nullptr || style->visibility.get().value() == Visibility::Visible) {
      return true;
    }
    const PointerEvents pointerEvents = style->pointerEvents.get().value();
    if (pointerEvents == PointerEvents::Painted) {
      return isPainted(element, *style);
    }
    return pointerEvents == PointerEvents::BoundingBox || pointerEvents == PointerEvents::Fill ||
           pointerEvents == PointerEvents::Stroke || pointerEvents == PointerEvents::All;
  }

  /// Whether an element has a fill or stroke, or is of a type that needs neither.
  static bool isPainted(const Occurrence& element, const PropertyRegistry& style) {
    return !(IsShape(element.type) || element.inText) ||
           !style.fill.get().value().is<PaintServer::None>() ||
           !style.stroke.get().value().is<PaintServer::None>();
  }

  /// Whether a marker of a shape has visible content.
  bool hasPerceivableMarker(const Occurrence& shape) const {
    const auto* shadowTrees = registry_.try_get<ComputedShadowTreeComponent>(shape.entity);
    if (shadowTrees == nullptr) {
      return false;
    }
    return std::ranges::any_of(shadowTrees->branches, [&](const auto& branch) {
      return (branch.branchType == ShadowBranchType::OffscreenMarkerStart ||
              branch.branchType == ShadowBranchType::OffscreenMarkerMid ||
              branch.branchType == ShadowBranchType::OffscreenMarkerEnd) &&
             std::ranges::any_of(branch.shadowEntities, [&](Entity entity) {
               const auto* instance = registry_.try_get<RenderingInstanceComponent>(entity);
               const auto& source = registry_.get<ShadowEntityComponent>(entity);
               const auto* type = registry_.try_get<ElementTypeComponent>(source.lightEntity);
               return instance != nullptr && instance->visible && type != nullptr &&
                      HasOwnBounds(type->type());
             });
    });
  }

  /// Whether an element is not rendered, or is excluded from the accessibility tree nevertheless.
  bool isHidden(const Occurrence& element) const {
    if (!element.rendered || element.ariaHidden) {
      return true;
    }
    const RcString* hidden = semanticsOf(element).find(AriaAttribute::Hidden);
    return !element.perceivable && !(hidden != nullptr && *hidden == "false");
  }

  static bool Spend(std::size_t& budget, std::size_t work, bool& complete) {
    if (work > budget) {
      budget = 0;
      complete = false;
      return false;
    }
    budget -= work;
    return true;
  }

  /**
   * Call \p visit with the element that each ID in a list refers to. IDs without an element are
   * skipped.
   *
   * @param from Element with the list. In a `use` instance, IDs refer to elements in the same
   *   instance before those in the trees around it.
   * @param idList Value of the attribute.
   * @param visit Function that takes an \ref Index and returns whether to continue.
   */
  template <typename Visitor>
  void forEachReference(Index from, std::string_view idList, const Visitor& visit) {
    if (!Spend(remainingReferenceWork_, idList.size(), tree_.complete)) {
      return;
    }
    for (const std::string_view id : StringUtils::SplitAsciiWhitespace(idList)) {
      const Index target = resolveId(occurrences_[from].scope, RcString(id));
      if (target != kNoIndex && !visit(target)) {
        return;
      }
    }
  }

  Index resolveId(std::uint32_t scope, const RcString& id) {
    while (Spend(remainingReferenceWork_, kVisitWork + id.size(), tree_.complete)) {
      const auto& ids = scopes_[scope].ids;
      if (const auto it = ids.find(id); it != ids.end()) {
        return it->second;
      }
      if (scope == 0) {
        break;
      }
      scope = scopes_[scope].parent;
    }
    return kNoIndex;
  }

  bool hasValidReference(Index index, AriaAttribute attribute) {
    bool found = false;
    if (const RcString* idList = semanticsOf(occurrences_[index]).find(attribute)) {
      forEachReference(index, *idList, [&](Index) {
        found = true;
        return false;
      });
    }
    return found;
  }

  /// See https://www.w3.org/TR/wai-aria-1.2/#tree_inclusion
  void markReferencedElements() {
    for (Index i = 0; i < occurrences_.size(); ++i) {
      if (occurrences_[i].isText) {
        continue;
      }
      for (const auto& [attribute, value] : semanticsOf(occurrences_[i]).aria) {
        if (kIdReferenceAriaAttributes.contains(attribute)) {
          forEachReference(i, value, [&](Index target) {
            occurrences_[target].referenced = true;
            return true;
          });
        }
      }
    }
  }

  void createNodes() {
    contexts_.resize(occurrences_.size());
    visitedIn_.resize(occurrences_.size(), 0);
    nodeOf_.resize(occurrences_.size());
    for (Index i = 0; i < occurrences_.size(); ++i) {
      const Occurrence& self = occurrences_[i];
      contexts_[i] = self.parent != kNoIndex ? contexts_[self.parent] : Context();
      if (!self.rendered) {
        continue;
      }
      if (self.isText) {
        createTextNode(i);
      } else {
        createElementNode(i);
      }
    }
  }

  std::size_t addNode(Index index, AccessibilityNode node) {
    const std::size_t nodeIndex = tree_.nodes.size();
    node.parent = contexts_[index].node;
    if (node.parent) {
      tree_.nodes[*node.parent].children.push_back(nodeIndex);
    }
    tree_.nodes.push_back(std::move(node));
    nodeSources_.push_back(index);
    return nodeIndex;
  }

  /// Exposes text whose nearest exposed ancestor does not have it as part of its name.
  void createTextNode(Index index) {
    const Occurrence& self = occurrences_[index];
    const Context& context = contexts_[index];
    if (context.childrenPresentational || context.textInName || !isTextPerceivable(self)) {
      return;
    }
    const RcString value = TextNodeValue(EntityHandle(registry_, self.source)).value_or(RcString());
    if (!Spend(remainingTextWork_, value.size(), tree_.complete)) {
      return;
    }
    std::string text = FlatString(value);
    if (text.empty()) {
      return;
    }
    AccessibilityNode node;
    node.role = AccessibilityRole::StaticText;
    node.name = std::move(text);
    node.worldBounds = bounds_[self.parent];
    addNode(index, std::move(node));
  }

  /// Whether a text node is visible, given the element that contains it.
  bool isTextPerceivable(const Occurrence& text) const {
    const Occurrence& parent = occurrences_[text.parent];
    return !isHidden(parent) && (parent.styleVisible || !parent.perceivable);
  }

  void createElementNode(Index index) {
    if (isExcluded(index)) {
      return;
    }
    std::optional<RoleAndName> exposed = computeRoleAndName(index);
    if (!exposed) {
      return;
    }

    const Occurrence& self = occurrences_[index];
    const ElementSemantics& semantics = semanticsOf(self);
    AccessibilityNode node;
    node.role = exposed->role;
    node.description = computeDescription(index, exposed->name);
    node.name = std::move(exposed->name.text);
    node.attributes = supportedAttributes(semantics, node.role);
    if (const auto* id = registry_.try_get<IdComponent>(self.source)) {
      node.elementId = id->id();
    }
    node.focusable = semantics.isFocusable();
    node.worldBounds = bounds_[index];

    const std::size_t nodeIndex = addNode(index, std::move(node));
    nodeOf_[index] = nodeIndex;
    Context& context = contexts_[index];
    context.node = nodeIndex;
    context.childrenPresentational |= TraitsOf(exposed->role).childrenPresentational;
    context.textInName = exposed->name.source == NameSource::Content;
  }

  /// Whether an element has no node, whatever its role is.
  bool isExcluded(Index index) const {
    const Occurrence& self = occurrences_[index];
    const ElementSemantics& semantics = semanticsOf(self);
    return DefaultMappingOf(self.type, semantics.link).mapping == Mapping::NoObject ||
           (isHidden(self) && !semantics.isKeyboardFocusable()) ||
           (contexts_[index].childrenPresentational && !semantics.overridesPresentationalRole());
  }

  /// Computes the role and the name, which can depend on each other.
  /// @return \c std::nullopt if the element has no node, because it has no role.
  std::optional<RoleAndName> computeRoleAndName(Index index) {
    const Occurrence& self = occurrences_[index];
    const ElementSemantics& semantics = semanticsOf(self);
    if (semantics.roleIfNamed) {
      Name name = computeName(index, *semantics.roleIfNamed, /*isDefaultRole=*/false);
      if (!name.text.empty()) {
        return RoleAndName{*semantics.roleIfNamed, std::move(name)};
      }
    }
    if (semantics.role) {
      return RoleAndName{*semantics.role,
                         computeName(index, *semantics.role, /*isDefaultRole=*/false)};
    }

    const DefaultMapping defaults = DefaultMappingOf(self.type, semantics.link);
    const bool isExposed = semantics.presentational
                               ? semantics.overridesPresentationalRole()
                               : defaults.mapping == Mapping::Always || hasAuthoredSemantics(index);
    if (!isExposed) {
      return std::nullopt;
    }
    return RoleAndName{defaults.role, computeName(index, defaults.role, /*isDefaultRole=*/true)};
  }

  /// Whether an element that is exposed only on demand is, see
  /// https://www.w3.org/TR/svg-aam-1.0/#include_elements
  bool hasAuthoredSemantics(Index index) {
    const Occurrence& self = occurrences_[index];
    const ElementSemantics& semantics = semanticsOf(self);
    if (!semantics.title.empty() || !semantics.description.empty() || self.referenced ||
        semantics.tabIndex != TabIndex::None) {
      return true;
    }
    const bool hasGlobalAttribute = std::ranges::any_of(semantics.aria, [](const auto& entry) {
      return kGlobalAriaAttributes.contains(entry.first) &&
             entry.first != AriaAttribute::Labelledby && entry.first != AriaAttribute::Describedby;
    });
    return hasGlobalAttribute || hasValidReference(index, AriaAttribute::Labelledby) ||
           hasValidReference(index, AriaAttribute::Describedby);
  }

  static std::vector<AccessibilityAttribute> supportedAttributes(const ElementSemantics& semantics,
                                                                 AccessibilityRole role) {
    std::vector<AccessibilityAttribute> result;
    for (const auto& [attribute, value] : semantics.aria) {
      if (IsSupported(attribute, role, semantics.isFocusable())) {
        result.push_back({.name = RcString(NameOf(attribute)), .value = value, .targets = {}});
      }
    }
    return result;
  }

  void resolveNodeReferences() {
    for (std::size_t i = 0; i < tree_.nodes.size(); ++i) {
      for (AccessibilityAttribute& attribute : tree_.nodes[i].attributes) {
        const std::optional<AriaAttribute> parsed = ParseAriaAttribute(attribute.name);
        if (parsed && kIdReferenceAriaAttributes.contains(*parsed)) {
          forEachReference(nodeSources_[i], attribute.value, [&](Index target) {
            if (nodeOf_[target]) {
              attribute.targets.push_back(*nodeOf_[target]);
            }
            return true;
          });
        }
      }
    }
  }

  /// See https://www.w3.org/TR/svg-aam-1.0/#mapping_additional_nd
  Name computeName(Index index, AccessibilityRole role, bool isDefaultRole) {
    const Occurrence& self = occurrences_[index];
    const ElementSemantics& semantics = semanticsOf(self);
    Name result;
    if (TraitsOf(role).nameFrom == NameFrom::Prohibited) {
      return result;
    }

    if (const RcString* idList = semantics.find(AriaAttribute::Labelledby)) {
      result.usesTitle = collectReferences(index, *idList, result.text).usesTitle;
      if (!result.text.empty()) {
        result.source = NameSource::Attribute;
        return result;
      }
    }
    if (const RcString* label = semantics.find(AriaAttribute::Label)) {
      return {.text = flatText(*label), .source = NameSource::Attribute};
    }
    if (!semantics.title.empty()) {
      return {.text = flatText(semantics.title), .source = NameSource::Title, .usesTitle = true};
    }
    if (!semantics.linkTitle.empty()) {
      return {.text = flatText(semantics.linkTitle), .source = NameSource::LinkTitle};
    }
    if (TraitsOf(role).nameFrom == NameFrom::Contents || (isDefaultRole && self.inText)) {
      result.text = contentText(index);
      result.source = NameSource::Content;
    }
    return result;
  }

  std::string computeDescription(Index index, const Name& name) {
    const Occurrence& self = occurrences_[index];
    const ElementSemantics& semantics = semanticsOf(self);
    if (const RcString* idList = semantics.find(AriaAttribute::Describedby)) {
      std::string text;
      if (collectReferences(index, *idList, text).found) {
        return text;
      }
    }
    if (const RcString* description = semantics.find(AriaAttribute::Description)) {
      return flatText(*description);
    }
    if (!semantics.description.empty()) {
      return flatText(semantics.description);
    }
    if (self.inText && name.source != NameSource::Content) {
      if (std::string text = contentText(index); !text.empty()) {
        return text;
      }
    }
    if (!semantics.title.empty() && !name.usesTitle) {
      return flatText(semantics.title);
    }
    if (name.source != NameSource::LinkTitle) {
      return flatText(semantics.linkTitle);
    }
    return std::string();
  }

  std::string flatText(std::string_view text) {
    return Spend(remainingTextWork_, text.size(), tree_.complete) ? FlatString(text)
                                                                  : std::string();
  }

  std::string contentText(Index index) {
    ++currentVisit_;
    visitedIn_[index] = currentVisit_;
    std::string text;
    appendContent(index, Traversal{.root = index, .includeHidden = isHidden(occurrences_[index])},
                  text);
    trimEnd(text);
    return text;
  }

  struct ReferenceResult {
    bool found = false;      ///< Whether any ID has an element.
    bool usesTitle = false;  ///< Whether the `title` child of the referring element contributed.
  };

  /// Collects the text alternatives of the elements in an ID list, separated by spaces. Each
  /// element contributes once, so cycles end.
  ReferenceResult collectReferences(Index index, std::string_view idList, std::string& text) {
    ++currentVisit_;
    ReferenceResult result;
    const Entity ownTitle = semanticsOf(occurrences_[index]).titleElement;
    forEachReference(index, idList, [&](Index target) {
      result.found = true;
      AppendCollapsed(text, " ");
      appendAlternative(
          target,
          Traversal{
              .root = index, .inReference = true, .includeHidden = isHidden(occurrences_[target])},
          text);
      const Occurrence& element = occurrences_[target];
      result.usesTitle |= ownTitle != entt::null &&
                          (element.source == ownTitle ||
                           (target == index && !semanticsOf(element).find(AriaAttribute::Label)));
      return remainingTextWork_ > 0;
    });
    trimEnd(text);
    return result;
  }

  static void trimEnd(std::string& text) {
    if (text.ends_with(' ')) {
      text.pop_back();
    }
  }

  void appendText(std::string_view text, std::string& out) {
    if (Spend(remainingTextWork_, text.size(), tree_.complete)) {
      AppendCollapsed(out, text);
    }
  }

  /**
   * Append the text alternative of an element that contributes to the name or description of
   * another one, see https://www.w3.org/TR/accname-1.2/#computation-steps
   */
  void appendAlternative(Index index, const Traversal& traversal, std::string& out) {
    const Occurrence& self = occurrences_[index];
    if (remainingTextWork_ == 0 || visitedIn_[index] == currentVisit_ ||
        (!traversal.includeHidden && isHidden(self))) {
      return;
    }
    if (traversal.depth > kMaximumNameDepth) {
      tree_.complete = false;
      return;
    }
    visitedIn_[index] = currentVisit_;

    if (self.type == ElementType::Title || self.type == ElementType::Desc ||
        self.type == ElementType::Metadata) {
      AppendCollapsed(out,
                      ReadTextContent(EntityHandle(registry_, self.source), &remainingTextWork_));
    } else if (!appendInsteadOfContent(index, traversal, out)) {
      appendContent(index, traversal, out);
    }
  }

  /// Appends what an element contributes instead of its content.
  /// @return Whether its content does not contribute. That of a list box in the label of another
  ///   element never does, because it has all options and not only the chosen ones.
  bool appendInsteadOfContent(Index index, const Traversal& traversal, std::string& out) {
    if (appendReferencedText(index, traversal, out)) {
      return true;
    }
    const Occurrence& self = occurrences_[index];
    const bool isEmbedded = index != traversal.root;
    return (isEmbedded && appendControlValue(index, traversal, out)) ||
           appendLabel(semanticsOf(self), out) ||
           (isEmbedded && hasRole(self, AccessibilityRole::Listbox));
  }

  /// Appends the text of the elements in `aria-labelledby`, unless a reference led here.
  /// @return Whether there was any.
  bool appendReferencedText(Index index, const Traversal& traversal, std::string& out) {
    const RcString* idList = semanticsOf(occurrences_[index]).find(AriaAttribute::Labelledby);
    if (idList == nullptr || traversal.inReference) {
      return false;
    }
    const std::size_t lengthBefore = out.size();
    forEachReference(index, *idList, [&](Index target) {
      AppendCollapsed(out, " ");
      appendAlternative(target,
                        Traversal{.root = traversal.root,
                                  .inReference = true,
                                  .includeHidden = isHidden(occurrences_[target]),
                                  .depth = traversal.depth + 1},
                        out);
      return remainingTextWork_ > 0;
    });
    return out.find_first_not_of(' ', lengthBefore) != std::string::npos;
  }

  /// Appends the label or title that an element has instead of its content.
  /// @return Whether there was any.
  bool appendLabel(const ElementSemantics& semantics, std::string& out) {
    if (const RcString* label = semantics.find(AriaAttribute::Label)) {
      appendText(*label, out);
      return true;
    }
    if (semantics.presentational && !semantics.overridesPresentationalRole()) {
      return false;
    }
    const RcString& title = semantics.title.empty() ? semantics.linkTitle : semantics.title;
    appendText(title, out);
    return !title.empty();
  }

  /**
   * Append the value of a control in the label of another element, see
   * https://www.w3.org/TR/accname-1.2/#comp_embedded_control
   *
   * The value of a text box is its content, and that of a list box its chosen options. A combo box
   * has the chosen option inside of it, or else its content without popups, or else the chosen
   * option of a list box that it owns or controls.
   *
   * @return Whether the element is a control with a value. Without one, its label contributes.
   */
  bool appendControlValue(Index index, const Traversal& traversal, std::string& out) {
    const ElementSemantics& semantics = semanticsOf(occurrences_[index]);
    switch (semantics.role.value_or(AccessibilityRole::Generic)) {
      case AccessibilityRole::Textbox:
      case AccessibilityRole::Searchbox: return appendContentValue(index, traversal, out);
      case AccessibilityRole::Listbox: {
        const bool found = appendChosenOptions(index, traversal, out);
        return appendChosenOptionsOf(index, AriaAttribute::Owns, traversal, out) || found;
      }
      case AccessibilityRole::Combobox:
        return appendChosenOptions(index, traversal, out) ||
               appendContentValue(index, traversal, out) ||
               appendChosenOptionsOf(index, AriaAttribute::Owns, traversal, out) ||
               appendChosenOptionsOf(index, AriaAttribute::Controls, traversal, out);
      default: return appendRangeValue(semantics, out);
    }
  }

  /// Appends the content of an element.
  /// @return Whether it has any text.
  bool appendContentValue(Index index, const Traversal& traversal, std::string& out) {
    const std::size_t lengthBefore = out.size();
    appendContent(index, traversal, out);
    return out.find_first_not_of(' ', lengthBefore) != std::string::npos;
  }

  /// Appends the text alternatives of the options with `aria-selected="true"` among an element and
  /// its descendants, separated by spaces.
  /// @return Whether there is such an option, even if it has no text or contributed before.
  bool appendChosenOptions(Index index, const Traversal& traversal, std::string& out) {
    bool found = false;
    const Index end = occurrences_[index].end;
    Index i = index;
    while (i < end && Spend(remainingTextWork_, kVisitWork, tree_.complete)) {
      const Occurrence& element = occurrences_[i];
      if (!hasRole(element, AccessibilityRole::Option)) {
        ++i;
        continue;
      }
      const RcString* selected = semanticsOf(element).find(AriaAttribute::Selected);
      if (selected != nullptr && *selected == "true" &&
          (traversal.includeHidden || !isHidden(element))) {
        AppendCollapsed(out, found ? " " : "");
        appendAlternative(i, traversal.inside(), out);
        found = true;
      }
      i = element.end;
    }
    return found;
  }

  /// Appends the chosen options among the elements that an ID list of a control names.
  /// @return Whether there are any.
  bool appendChosenOptionsOf(Index control, AriaAttribute idListAttribute,
                             const Traversal& traversal, std::string& out) {
    bool found = false;
    if (const RcString* idList = semanticsOf(occurrences_[control]).find(idListAttribute)) {
      forEachReference(control, *idList, [&](Index target) {
        AppendCollapsed(out, " ");
        found |= appendChosenOptions(target, traversal, out);
        return remainingTextWork_ > 0;
      });
    }
    return found;
  }

  bool hasRole(const Occurrence& element, AccessibilityRole role) const {
    return !element.isText && semanticsOf(element).role == role;
  }

  /// Appends the value of a control with a range role.
  /// @return Whether it has any.
  bool appendRangeValue(const ElementSemantics& semantics, std::string& out) {
    if (!semantics.role || !IsRange(*semantics.role)) {
      return false;
    }
    const RcString* value = semantics.find(AriaAttribute::Valuetext);
    if (value == nullptr) {
      value = semantics.find(AriaAttribute::Valuenow);
    }
    if (value == nullptr) {
      return false;
    }
    appendText(*value, out);
    return true;
  }

  /// Whether the text alternative of a child element is part of the content of its parent. The
  /// popup of a combo box is not, at any depth.
  bool isPartOfContent(const Occurrence& element, const Traversal& traversal) const {
    const std::optional<AccessibilityRole> role = semanticsOf(element).role;
    if (traversal.inComboBox && role && IsComboBoxPopup(*role)) {
      return false;
    }
    return element.type == ElementType::Switch ||
           DefaultMappingOf(element.type, false).mapping != Mapping::NoObject;
  }

  /// Appends the text and the text alternatives of the child elements of an element.
  void appendContent(Index index, const Traversal& traversal, std::string& out) {
    Traversal childTraversal = traversal.inside();
    childTraversal.inComboBox |= hasRole(occurrences_[index], AccessibilityRole::Combobox);
    const Index end = occurrences_[index].end;
    for (Index child = index + 1; child < end; child = occurrences_[child].end) {
      if (!Spend(remainingTextWork_, kVisitWork, tree_.complete)) {
        return;
      }
      const Occurrence& element = occurrences_[child];
      if (element.isText) {
        if (traversal.includeHidden || isTextPerceivable(element)) {
          appendText(TextNodeValue(EntityHandle(registry_, element.source)).value_or(RcString()),
                     out);
        }
        continue;
      }
      if (!isPartOfContent(element, childTraversal)) {
        continue;
      }
      if (element.inText && element.type != ElementType::Text) {
        appendAlternative(child, childTraversal, out);
      } else {
        AppendCollapsed(out, " ");
        appendAlternative(child, childTraversal, out);
        AppendCollapsed(out, " ");
      }
    }
  }

  Registry& registry_;
  const SVGDocumentContext& documentContext_;
  std::vector<Occurrence> occurrences_;
  std::vector<Scope> scopes_;
  ElementSemanticsReader semanticsReader_;
  std::vector<ElementSemantics> semantics_;
  std::unordered_set<Entity> failedTextPathContent_;  ///< Sources up to the `textPath` in error.
  std::vector<bool> hiddenInText_;  ///< Whether each source is hidden as a part of a `text`.
  std::unordered_map<Entity, std::uint32_t> semanticsIndex_;
  std::vector<std::optional<Box2d>> bounds_;
  /// Work to lay out each reused text once.
  std::unordered_map<Entity, std::size_t> layoutWork_;
  std::vector<Context> contexts_;
  std::vector<std::optional<std::size_t>> nodeOf_;  ///< Node of each occurrence.
  std::vector<Index> nodeSources_;                  ///< Occurrence of each node.
  /// Computation in which each occurrence last contributed; compared to \ref currentVisit_.
  std::vector<std::uint32_t> visitedIn_;
  std::uint32_t currentVisit_ = 0;
  std::size_t remainingTextWork_ = kMaximumTextWork;
  std::size_t remainingReferenceWork_ = kMaximumReferenceWork;
  std::size_t remainingTextBoundsWork_ = kMaximumTextBoundsWork;
  std::size_t remainingInstanceBoundsWork_ = kMaximumInstanceBoundsWork;
  std::size_t remainingInstanceLayoutWork_ = kMaximumInstanceLayoutWork;
  std::size_t remainingInstanceTextChildren_ = kMaximumInstanceTextChildren;
  AccessibilityTree tree_;
};

}  // namespace

bool AccessibilitySystem::isFocusable(EntityHandle element) const {
  return IsFocusable(element);
}

AccessibilityTree AccessibilitySystem::createTree(Registry& registry) const {
  return TreeBuilder(registry).build();
}

}  // namespace donner::svg::components
