#include "donner/svg/internal/DocumentUrl.h"

#include "donner/base/RcString.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/layout/LayoutSystem.h"
#include "donner/svg/components/resources/ImageComponent.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/components/shadow/ShadowTreeComponent.h"
#include "donner/svg/renderer/RenderingContext.h"
#include "donner/svg/resources/UrlReference.h"

namespace donner::svg::internal {

bool SetDocumentUrl(SVGDocument& document, std::string_view documentUrl) {
  DocumentWriteAccess access = document.writeAccess();
  Registry& registry = access.registry();
  auto& context = registry.ctx().get<components::SVGDocumentContext>();
  const RcString resolved(ResolveDocumentUrl("", documentUrl));
  if (context.documentUrl == resolved) {
    return false;
  }
  context.documentUrl = resolved;
  if (auto* resources = registry.ctx().find<components::ResourceManagerContext>()) {
    resources->invalidateStylesheetImports();
  }

  // INVARIANT: A rebuild adds external instances but does not remove them. One that stays on a
  // `use` that now names this document would be drawn together with its shadow tree.
  registry.clear<components::ExternalUseComponent, components::RefusedExternalUseComponent>();
  for (const Entity entity : registry.view<components::ShadowTreeComponent>()) {
    components::LayoutSystem().invalidate(EntityHandle(registry, entity));
  }
  components::RenderingContext(registry).invalidateRenderTree();
  access.bumpMutationRevision();
  return true;
}

}  // namespace donner::svg::internal
