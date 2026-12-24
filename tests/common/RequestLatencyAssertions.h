#pragma once

#include <drogon/plugins/PromExporter.h>

#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace fulla::test::metrics
{
inline constexpr std::array<std::string_view, 5> kRequestLatencyOperations{
  "authorize", "login", "token", "introspect", "revoke"
};
inline constexpr std::array<std::string_view, 5> kRequestLatencyStatusClasses{
  "2xx", "3xx", "4xx", "5xx", "na"
};

using RequestLatencyKey = std::pair<std::string, std::string>;  // {operation, status_class}

struct RequestLatencySeries
{
    double count{0};
    double sum{0};
    std::map<std::string, double> buckets;
};

struct RequestLatencySnapshot
{
    bool valid{true};
    std::map<RequestLatencyKey, RequestLatencySeries> series;
};

inline bool validRequestLatencySeries(const RequestLatencySeries &series)
{
    if (!std::isfinite(series.count) || !std::isfinite(series.sum) ||
        series.count < 0 || series.sum < 0 || series.buckets.size() != 13)
        return false;
    constexpr std::array<double, 12> boundaries{
      0.001, 0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1, 2.5, 5, 10
    };
    double previous = 0;
    for (const double boundary : boundaries)
    {
        const auto bucket = series.buckets.find(std::to_string(boundary));
        if (bucket == series.buckets.end() || !std::isfinite(bucket->second) ||
            bucket->second < previous || bucket->second > series.count)
            return false;
        previous = bucket->second;
    }
    const auto infinity = series.buckets.find("+Inf");
    return infinity != series.buckets.end() && infinity->second == series.count;
}

inline bool isKnownRequestLatencyStatusClass(std::string_view value)
{
    for (const auto allowed : kRequestLatencyStatusClasses)
        if (allowed == value)
            return true;
    return false;
}

inline RequestLatencySnapshot captureRequestLatency(
  ::drogon::plugin::PromExporter &exporter,
  const std::string &wantedStorage
)
{
    RequestLatencySnapshot result;
    std::shared_ptr<::drogon::monitoring::CollectorBase> collector;
    try
    {
        collector = exporter.getCollector("oauth2_latency_seconds");
    }
    catch (...)
    {
        // A collector need not exist before the first measured request.
        return result;
    }
    if (!collector || collector->type() != "histogram")
    {
        result.valid = false;
        return result;
    }
    for (const auto &group : collector->collect())
    {
        std::string operation;
        std::string storage;
        std::string statusClass;
        for (const auto &label : group.metric->labels())
        {
            if (label.first == "operation")
                operation = label.second;
            else if (label.first == "storage")
                storage = label.second;
            else if (label.first == "status_class")
                statusClass = label.second;
        }
        if (storage != wantedStorage)
            continue;
        bool knownOperation = false;
        for (const auto allowed : kRequestLatencyOperations)
            knownOperation = knownOperation || operation == allowed;
        if (!knownOperation || !isKnownRequestLatencyStatusClass(statusClass) ||
            group.metric->labels().size() != 3 || group.samples.size() != 15)
            result.valid = false;
        auto &series = result.series[{operation, statusClass}];
        bool count = false;
        bool sum = false;
        for (const auto &sample : group.samples)
        {
            if (sample.name == "oauth2_latency_seconds_count" && !count && sample.exLabels.empty())
            {
                series.count = sample.value;
                count = true;
            }
            else if (sample.name == "oauth2_latency_seconds_sum" && !sum && sample.exLabels.empty())
            {
                series.sum = sample.value;
                sum = true;
            }
            else if (sample.name == "oauth2_latency_seconds_bucket" && sample.exLabels.size() == 1 &&
                     sample.exLabels.front().first == "le")
            {
                if (!series.buckets.emplace(sample.exLabels.front().second, sample.value).second)
                    result.valid = false;
            }
            else
                result.valid = false;
        }
        result.valid = result.valid && count && sum && validRequestLatencySeries(series);
    }
    return result;
}

inline bool hasExactRequestLatencyDelta(
  const RequestLatencySnapshot &before,
  const RequestLatencySnapshot &after,
  std::string_view operation,
  double wanted = 1
)
{
    if (!before.valid || !after.valid)
        return false;
    bool knownOperation = false;
    for (const auto name : kRequestLatencyOperations)
        knownOperation = knownOperation || operation == name;
    if (!knownOperation)
        return false;
    for (const auto name : kRequestLatencyOperations)
    {
        double opDeltaCount = 0;
        double opOldSum = 0;
        double opNewSum = 0;
        for (const auto sc : kRequestLatencyStatusClasses)
        {
            const RequestLatencyKey key{std::string(name), std::string(sc)};
            const auto old = before.series.find(key);
            const auto now = after.series.find(key);
            const double oldCount = old == before.series.end() ? 0 : old->second.count;
            const double newCount = now == after.series.end() ? 0 : now->second.count;
            const double oldSum = old == before.series.end() ? 0 : old->second.sum;
            const double newSum = now == after.series.end() ? 0 : now->second.sum;
            const double tupleDelta = newCount - oldCount;
            if (tupleDelta < 0 || newSum < oldSum || (tupleDelta == 0 && newSum != oldSum))
                return false;
            if (now != after.series.end())
            {
                for (const auto &bucket : now->second.buckets)
                {
                    const double previous =
                      old == before.series.end() ? 0 : old->second.buckets.at(bucket.first);
                    if (bucket.second - previous < 0 || bucket.second - previous > tupleDelta)
                        return false;
                }
            }
            opDeltaCount += tupleDelta;
            opOldSum += oldSum;
            opNewSum += newSum;
        }
        const double delta = name == operation ? wanted : 0;
        if (opDeltaCount != delta || opNewSum < opOldSum || (delta == 0 && opNewSum != opOldSum))
            return false;
    }
    return true;
}

inline std::string requestLatencySummary(const RequestLatencySnapshot &snapshot)
{
    std::ostringstream out;
    out << "valid=" << snapshot.valid;
    for (const auto &entry : snapshot.series)
        out << ' ' << entry.first.first << '/' << entry.first.second
            << "{count=" << entry.second.count << ",sum=" << entry.second.sum << '}';
    return out.str();
}

inline bool matchesRequestLatencyScrape(
  const std::string &body,
  const std::string &wantedStorage,
  const RequestLatencySnapshot &expected
)
{
    if (!expected.valid)
        return false;
    // Match only this bounded, untimestamped family, not arbitrary PromQL
    // labels or escaped user values. Native labels use these exact keys.
    auto parseLabels = [](std::string_view text, bool bucket,
                          std::map<std::string, std::string> &labels) {
        while (!text.empty())
        {
            const auto equals = text.find('=');
            if (equals == std::string_view::npos || equals + 1 >= text.size() || text[equals + 1] != '"')
                return false;
            const auto key = text.substr(0, equals);
            if (key != "operation" && key != "storage" && key != "status_class" &&
                !(bucket && key == "le"))
                return false;
            const auto end = text.find('"', equals + 2);
            if (end == std::string_view::npos ||
                !labels.emplace(std::string(key), std::string(text.substr(equals + 2, end - equals - 2))).second)
                return false;
            text.remove_prefix(end + 1);
            if (text.empty())
                break;
            if (text.front() != ',')
                return false;
            text.remove_prefix(1);
            if (text.empty())
                return false;
        }
        return labels.size() == (bucket ? 4u : 3u) && labels.count("operation") == 1 &&
               labels.count("storage") == 1 && labels.count("status_class") == 1 &&
               (!bucket || labels.count("le") == 1);
    };
    RequestLatencySnapshot actual;
    std::set<std::string> seen;
    bool typeSeen = false;
    std::istringstream lines(body);
    std::string line;
    while (std::getline(lines, line))
    {
        if (line.rfind("# TYPE oauth2_latency_seconds ", 0) == 0)
        {
            if (typeSeen || line != "# TYPE oauth2_latency_seconds histogram")
                return false;
            typeSeen = true;
            continue;
        }
        const std::string name = line.substr(0, line.find_first_of("{ \t"));
        if (name != "oauth2_latency_seconds_count" && name != "oauth2_latency_seconds_sum" &&
            name != "oauth2_latency_seconds_bucket")
            continue;
        const auto open = line.find('{');
        const auto close = line.find('}');
        if (open != name.size() || close == std::string::npos || close + 1 >= line.size() ||
            (line[close + 1] != ' ' && line[close + 1] != '\t'))
            return false;
        std::map<std::string, std::string> labels;
        if (!parseLabels(std::string_view(line).substr(open + 1, close - open - 1),
              name == "oauth2_latency_seconds_bucket", labels))
            return false;
        const auto &operation = labels.at("operation");
        bool knownOperation = false;
        for (const auto allowed : kRequestLatencyOperations)
            knownOperation = knownOperation || operation == allowed;
        const auto &storage = labels.at("storage");
        const auto &statusClass = labels.at("status_class");
        if (!knownOperation || !isKnownRequestLatencyStatusClass(statusClass) ||
            (storage != "memory" && storage != "postgres" &&
             storage != "redis" && storage != "unknown"))
            return false;
        const auto le = labels.count("le") == 1 ? labels.at("le") : "";
        double value = 0;
        std::istringstream valueStream(line.substr(close + 1));
        if (!(valueStream >> value) || !std::isfinite(value))
            return false;
        valueStream >> std::ws;
        if (!valueStream.eof())
            return false;
        if (storage != wantedStorage)
            continue;
        const std::string seenKey = operation + "|" + statusClass + "|" + name + "|" + le;
        if (!seen.insert(seenKey).second)
            return false;
        auto &series = actual.series[{operation, statusClass}];
        if (name == "oauth2_latency_seconds_count" && le.empty())
            series.count = value;
        else if (name == "oauth2_latency_seconds_sum" && le.empty())
            series.sum = value;
        else if (name == "oauth2_latency_seconds_bucket" && !le.empty())
            series.buckets.emplace(le, value);
        else
            return false;
    }
    if (!typeSeen || actual.series.size() != expected.series.size())
        return false;
    for (const auto &entry : expected.series)
    {
        const auto found = actual.series.find(entry.first);
        const std::string prefix = entry.first.first + "|" + entry.first.second + "|";
        if (found == actual.series.end() || !validRequestLatencySeries(found->second) ||
            seen.count(prefix + "oauth2_latency_seconds_count|") != 1 ||
            seen.count(prefix + "oauth2_latency_seconds_sum|") != 1 ||
            found->second.count != entry.second.count || found->second.buckets != entry.second.buckets)
            return false;
        // Drogon <= 1.9.14 exports doubles with std::to_string (six decimals).
        // Match that exact representation without relaxing count/bucket deltas.
        if (found->second.sum != std::stod(std::to_string(entry.second.sum)))
            return false;
    }
    return true;
}
}  // namespace fulla::test::metrics
