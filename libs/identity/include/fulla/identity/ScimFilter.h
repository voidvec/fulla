#pragma once

// P2-6: RFC 7644 Section 3.4.2.2 SCIM 2.0 filter expression parser and
// evaluator. Supports eq, ne, co, sw, ew, pr, gt, ge, lt, le, and, or, not,
// grouping parentheses, dotted attribute paths, and value-path filters such as
// emails[type eq "work"].value.

#include <fulla/identity/IScimRepository.h>

#include <memory>
#include <string>
#include <vector>

namespace fulla::identity
{

class ScimFilter
{
  public:
    struct Node;

    ScimFilter() = default;

    static bool parse(const std::string &expression,
                      ScimFilter &outFilter,
                      std::string &errorOut);

    bool empty() const
    {
        return !root_;
    }

    bool matchesUser(const ScimUserRecord &user) const;
    bool matchesGroup(const ScimGroupRecord &group) const;

  private:
    std::shared_ptr<Node> root_;
};

}  // namespace fulla::identity
