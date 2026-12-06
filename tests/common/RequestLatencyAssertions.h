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

namespace fulla::test::metrics
{
inline constexpr std::array<std::string_view, 5> kRequestLatencyOperations{
  "authorize", "login", "token", "introspect", "revoke"
};

struct RequestLatencySeries
{
    double count{0};
    double sum{0};
    std::map<std::string, double> buckets;
};

struct RequestLatencySnapshot
{
    bool valid{true};
    std::map<std::string, RequestLatencySeries> series;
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
        for (const auto &label : group.metric->labels())
        {
            if (label.first == "operation")
                operation = label.second;
            else if (label.first == "storage")
                storage = label.second;
        }
        if (storage != wantedStorage)
            continue;
        bool knownOperation = false;
        for (const auto allowed : kRequestLatencyOperations)
            knownOperation = knownOperation || operation == allowed;
        if (!knownOperation || group.metric->labels().size() != 2 || group.samples.size() != 15)
            result.valid = false;
        auto &series = result.series[operation];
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
        const auto old = before.series.find(std::string(name));
        const auto now = after.series.find(std::string(name));
        const double oldCount = old == before.series.end() ? 0 : old->second.count;
        const double newCount = now == after.series.end() ? 0 : now->second.count;
        const double oldSum = old == before.series.end() ? 0 : old->second.sum;
        const double newSum = now == after.series.end() ? 0 : now->second.sum;
        const double delta = name == operation ? wanted : 0;
        if (newCount - oldCount != delta || newSum < oldSum || (delta == 0 && newSum != oldSum))
            return false;
        if (now == after.series.end())
            continue;
        for (const auto &bucket : now->second.buckets)
        {
            const double previous = old == before.series.end() ? 0 : old->second.buckets.at(bucket.first);
            if (bucket.second - previous < 0 || bucket.second - previous > delta)
                return false;
        }
    }
    return true;
}

inline std::string requestLatencySummary(const RequestLatencySnapshot &snapshot)
{
    std::ostringstream out;
    out << "valid=" << snapshot.valid;
    for (const auto &entry : snapshot.series)
        out << ' ' << entry.first << "{count=" << entry.second.count << ",sum=" << entry.second.sum << '}';
    return out.str();
}

inline bool matchesRequestLatencyScrape(
  const std::string &body,
  const std::string &wantedStorage,
  const RequestLatencySnapshot &expected
)
{
    if (!expected.valid || body.find("# TYPE oauth2_latency_seconds histogram") == std::string::npos)
        return false;
    auto labelValue = [](const std::string &line, const std::string &key) {
        const auto start = line.find(key + "=\"");
        if (start == std::string::npos)
            return std::string{};
        const auto valueStart = start + key.size() + 2;
        const auto end = line.find('"', valueStart);
        return end == std::string::npos ? std::string{} : line.substr(valueStart, end - valueStart);
    };
    RequestLatencySnapshot actual;
    std::set<std::string> seen;
    std::istringstream lines(body);
    std::string line;
    while (std::getline(lines, line))
    {
        if (line.rfind("oauth2_latency_seconds_", 0) != 0 || labelValue(line, "storage") != wantedStorage)
            continue;
        const auto operation = labelValue(line, "operation");
        const auto open = line.find('{');
        const auto close = line.find('}');
        if (operation.empty() || open == std::string::npos || close == std::string::npos)
            return false;
        const std::string name = line.substr(0, open);
        const auto le = labelValue(line, "le");
        double value = 0;
        std::istringstream valueStream(line.substr(close + 1));
        if (!(valueStream >> value) || !std::isfinite(value) ||
            !seen.insert(operation + "|" + name + "|" + le).second)
            return false;
        auto &series = actual.series[operation];
        if (name == "oauth2_latency_seconds_count" && le.empty())
            series.count = value;
        else if (name == "oauth2_latency_seconds_sum" && le.empty())
            series.sum = value;
        else if (name == "oauth2_latency_seconds_bucket" && !le.empty())
            series.buckets.emplace(le, value);
        else
            return false;
    }
    if (actual.series.size() != expected.series.size())
        return false;
    for (const auto &entry : expected.series)
    {
        const auto found = actual.series.find(entry.first);
        if (found == actual.series.end() || !validRequestLatencySeries(found->second) ||
            seen.count(entry.first + "|oauth2_latency_seconds_count|") != 1 ||
            seen.count(entry.first + "|oauth2_latency_seconds_sum|") != 1 ||
            found->second.count != entry.second.count || found->second.buckets != entry.second.buckets)
            return false;
        // Drogon 1.9.13 exports doubles with std::to_string (six decimals).
        // Match that exact representation without relaxing count/bucket deltas.
        if (found->second.sum != std::stod(std::to_string(entry.second.sum)))
            return false;
    }
    return true;
}
}  // namespace fulla::test::metrics
