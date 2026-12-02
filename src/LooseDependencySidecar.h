#pragma once

#include "AYResource/IConverter.h"

namespace ayt::resource::detail {

bool matchesDependencyOwner(const std::string& assetPath, const std::string& reference);
std::vector<ConversionResult::Dependency> readDependencySidecar(const std::string& assetPath);

} // namespace ayt::resource::detail
