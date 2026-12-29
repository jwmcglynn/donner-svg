#include "donner/svg/properties/PropertySerialization.h"

#include "donner/css/Serialize.h"

namespace donner::svg {

std::string SerializePropertyValue(const css::Declaration& declaration) {
  return css::SerializeComponentValues(declaration.values);
}

}  // namespace donner::svg
