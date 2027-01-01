#pragma once
/// @file

#include <cstdint>

#include "donner/script/DomCall.h"
#include "donner/script/QuickJsSymbols.h"
#include "quickjs.h"

namespace donner::script {

namespace details {

/**
 * Get a property of a list whose name is an index.
 *
 * @param context Context of the engine.
 * @param[out] descriptor The property, or null if only its existence matters.
 * @param object The list.
 * @param property Name of the property.
 * @param itemAt See \ref IndexProperties.
 * @return 1 if there is such a property, 0 if not, or -1 after throwing.
 */
int GetIndexProperty(JSContext* context, JSPropertyDescriptor* descriptor, JSValueConst object,
                     JSAtom property, JSCFunction* itemAt);

/**
 * List the properties whose names are indexes.
 *
 * @param context Context of the engine.
 * @param[out] names The names. The engine frees them.
 * @param[out] count Number of names.
 * @param object The list.
 * @param itemCount See \ref IndexProperties.
 * @return 0, or -1 after throwing.
 */
int ListIndexProperties(JSContext* context, JSPropertyEnum** names, std::uint32_t* count,
                        JSValueConst object, JSCFunction* itemCount);

/// Delete a property that is not an ordinary one. Returns 0 if it is an item of the list, which
/// stays, 1 if there is no such property, or -1 after throwing.
int DeleteIndexProperty(JSContext* context, JSValueConst object, JSAtom property,
                        JSCFunction* itemAt);

/// Define a property, unless its name is an index. Assigning to a property that does not exist
/// calls this too. The parameters are those of `JS_DefineProperty`. Returns 1 if the property is
/// defined, 0 if not, or -1 after throwing.
int DefineUnlessIndex(JSContext* context, JSValueConst object, JSAtom property, JSValueConst value,
                      JSValueConst getter, JSValueConst setter, int flags);

}  // namespace details

/**
 * Get the functions that give the objects of a class a read-only property for each index.
 *
 * @tparam kItemAt Gets the item at the index in the first argument, or `null` if there is none.
 * @tparam kItemCount Gets the number of items.
 */
template <DomCall::Function kItemAt, DomCall::Function kItemCount>
JSClassExoticMethods& IndexProperties() {
  static JSClassExoticMethods methods = {
      .get_own_property =
          [](JSContext* context, JSPropertyDescriptor* descriptor, JSValueConst object,
             JSAtom property) {
            return details::GetIndexProperty(context, descriptor, object, property,
                                             &DomCall::Invoke<kItemAt>);
          },
      .get_own_property_names =
          [](JSContext* context, JSPropertyEnum** names, std::uint32_t* count,
             JSValueConst object) {
            return details::ListIndexProperties(context, names, count, object,
                                                &DomCall::Invoke<kItemCount>);
          },
      .delete_property =
          [](JSContext* context, JSValueConst object, JSAtom property) {
            return details::DeleteIndexProperty(context, object, property,
                                                &DomCall::Invoke<kItemAt>);
          },
      .define_own_property = &details::DefineUnlessIndex,
  };
  return methods;
}

}  // namespace donner::script
