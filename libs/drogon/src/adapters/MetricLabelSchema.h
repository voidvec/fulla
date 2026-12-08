#pragma once

#include <algorithm>
#include <string>
#include <vector>

namespace fulla::drogon::adapters::detail
{

// Caller names come from the sorted unique keys of MetricLabels. Registered
// names may have a different order: values must follow that original order.
inline bool metricLabelSchemaMatches(
  const std::vector<std::string> &registeredNames,
  const std::vector<std::string> &sortedCallerNames
)
{
    if (registeredNames.size() != sortedCallerNames.size() ||
        !std::is_sorted(sortedCallerNames.begin(), sortedCallerNames.end()) ||
        std::adjacent_find(sortedCallerNames.begin(), sortedCallerNames.end()) != sortedCallerNames.end())
        return false;
    if (registeredNames == sortedCallerNames)
        return true;
    auto canonical = registeredNames;
    std::sort(canonical.begin(), canonical.end());
    return canonical == sortedCallerNames;
}

}  // namespace fulla::drogon::adapters::detail
