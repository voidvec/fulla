#include <fulla/identity/ScimFilter.h>
#include <fulla/identity/ScimSchema.h>

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace fulla::identity
{

namespace
{

std::string toLowerAscii(const std::string &s)
{
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s)
    {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

std::string trimAscii(const std::string &s)
{
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start])))
    {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1])))
    {
        --end;
    }
    return s.substr(start, end - start);
}

enum class TokenKind
{
    End,
    LParen,
    RParen,
    StringLit,
    BoolLit,
    NullLit,
    NumberLit,
    Word
};

struct Token
{
    TokenKind kind = TokenKind::End;
    std::string text;
};

bool tokenize(const std::string &expr, std::vector<Token> &out, std::string &err)
{
    out.clear();
    size_t i = 0;
    while (i < expr.size())
    {
        unsigned char c = static_cast<unsigned char>(expr[i]);
        if (std::isspace(c))
        {
            ++i;
            continue;
        }
        if (c == '(')
        {
            out.push_back({TokenKind::LParen, "("});
            ++i;
            continue;
        }
        if (c == ')')
        {
            out.push_back({TokenKind::RParen, ")"});
            ++i;
            continue;
        }
        if (c == '"')
        {
            ++i;
            std::string val;
            bool closed = false;
            while (i < expr.size())
            {
                char ch = expr[i++];
                if (ch == '\\')
                {
                    if (i >= expr.size())
                    {
                        err = "Unterminated escape sequence in SCIM filter string";
                        return false;
                    }
                    char esc = expr[i++];
                    switch (esc)
                    {
                        case '"':
                        case '\\':
                        case '/':
                            val.push_back(esc);
                            break;
                        case 'n':
                            val.push_back('\n');
                            break;
                        case 'r':
                            val.push_back('\r');
                            break;
                        case 't':
                            val.push_back('\t');
                            break;
                        default:
                            val.push_back(esc);
                            break;
                    }
                }
                else if (ch == '"')
                {
                    closed = true;
                    break;
                }
                else
                {
                    val.push_back(ch);
                }
            }
            if (!closed)
            {
                err = "Unterminated string literal in SCIM filter";
                return false;
            }
            out.push_back({TokenKind::StringLit, val});
            continue;
        }

        // Collect an attribute path (which may include a bracketed value filter
        // such as emails[type eq "work"].value), keyword, boolean, or number.
        size_t start = i;
        int bracketDepth = 0;
        bool inQuotes = false;
        while (i < expr.size())
        {
            char ch = expr[i];
            if (inQuotes)
            {
                if (ch == '\\' && i + 1 < expr.size())
                {
                    i += 2;
                    continue;
                }
                if (ch == '"')
                {
                    inQuotes = false;
                }
                ++i;
                continue;
            }
            if (ch == '[')
            {
                ++bracketDepth;
                ++i;
                continue;
            }
            if (ch == ']')
            {
                if (bracketDepth == 0)
                {
                    err = "Unexpected ']' in SCIM filter";
                    return false;
                }
                --bracketDepth;
                ++i;
                continue;
            }
            if (bracketDepth > 0)
            {
                if (ch == '"')
                {
                    inQuotes = true;
                }
                ++i;
                continue;
            }
            if (std::isspace(static_cast<unsigned char>(ch)) || ch == '(' || ch == ')')
            {
                break;
            }
            ++i;
        }
        if (bracketDepth != 0 || inQuotes)
        {
            err = "Unterminated bracket expression in SCIM filter";
            return false;
        }
        std::string raw = expr.substr(start, i - start);
        std::string lower = toLowerAscii(raw);
        if (lower == "true" || lower == "false")
        {
            out.push_back({TokenKind::BoolLit, lower});
        }
        else if (lower == "null")
        {
            out.push_back({TokenKind::NullLit, lower});
        }
        else if (!raw.empty() && (std::isdigit(static_cast<unsigned char>(raw[0])) ||
                                  (raw[0] == '-' && raw.size() > 1 &&
                                   std::isdigit(static_cast<unsigned char>(raw[1])))))
        {
            out.push_back({TokenKind::NumberLit, raw});
        }
        else
        {
            out.push_back({TokenKind::Word, raw});
        }
    }
    out.push_back({TokenKind::End, ""});
    return true;
}

// Normalize attribute path for comparison: strip schema URN prefix if present
// and simplify bracketed emails[type eq "work"].value to emails.value.
std::string normalizeAttrPath(const std::string &raw)
{
    std::string p = raw;
    // Strip optional schema prefix (e.g. urn:ietf:params:scim:schemas:core:2.0:User:userName)
    auto lastColon = p.rfind(':');
    if (lastColon != std::string::npos && p.rfind("urn:", 0) == 0)
    {
        p = p.substr(lastColon + 1);
    }
    // Strip bracketed value-path predicates (e.g. emails[type eq "work"].value -> emails.value)
    std::string cleaned;
    cleaned.reserve(p.size());
    int depth = 0;
    for (char ch : p)
    {
        if (ch == '[')
        {
            ++depth;
        }
        else if (ch == ']')
        {
            if (depth > 0)
            {
                --depth;
            }
        }
        else if (depth == 0)
        {
            cleaned.push_back(ch);
        }
    }
    return toLowerAscii(cleaned);
}

bool isComparisonOp(const std::string &lower)
{
    return lower == "eq" || lower == "ne" || lower == "co" || lower == "sw" || lower == "ew" ||
           lower == "gt" || lower == "ge" || lower == "lt" || lower == "le";
}

}  // namespace

struct ScimFilter::Node
{
    enum class Kind
    {
        And,
        Or,
        Not,
        Present,
        Compare
    };

    Kind kind = Kind::Present;
    std::shared_ptr<Node> left;
    std::shared_ptr<Node> right;
    std::string attrPath;  // normalized lowercase
    std::string op;        // eq, ne, co, sw, ew, gt, ge, lt, le
    std::string value;
    bool valueIsBool = false;
    bool boolVal = false;
    bool valueIsNull = false;
};

namespace
{

class Parser
{
  public:
    explicit Parser(const std::vector<Token> &tokens) : tokens_(tokens)
    {
    }

    std::shared_ptr<ScimFilter::Node> parse(std::string &err)
    {
        auto node = parseOr(err);
        if (!node)
        {
            return nullptr;
        }
        if (peek().kind != TokenKind::End)
        {
            err = "Unexpected token in SCIM filter: '" + peek().text + "'";
            return nullptr;
        }
        return node;
    }

  private:
    const Token &peek() const
    {
        return tokens_[pos_];
    }

    const Token &advance()
    {
        return tokens_[pos_++];
    }

    bool matchKeyword(const char *kw)
    {
        if (peek().kind == TokenKind::Word && toLowerAscii(peek().text) == kw)
        {
            advance();
            return true;
        }
        return false;
    }

    std::shared_ptr<ScimFilter::Node> parseOr(std::string &err)
    {
        auto lhs = parseAnd(err);
        if (!lhs)
        {
            return nullptr;
        }
        while (matchKeyword("or"))
        {
            auto rhs = parseAnd(err);
            if (!rhs)
            {
                return nullptr;
            }
            auto node = std::make_shared<ScimFilter::Node>();
            node->kind = ScimFilter::Node::Kind::Or;
            node->left = lhs;
            node->right = rhs;
            lhs = node;
        }
        return lhs;
    }

    std::shared_ptr<ScimFilter::Node> parseAnd(std::string &err)
    {
        auto lhs = parseNot(err);
        if (!lhs)
        {
            return nullptr;
        }
        while (matchKeyword("and"))
        {
            auto rhs = parseNot(err);
            if (!rhs)
            {
                return nullptr;
            }
            auto node = std::make_shared<ScimFilter::Node>();
            node->kind = ScimFilter::Node::Kind::And;
            node->left = lhs;
            node->right = rhs;
            lhs = node;
        }
        return lhs;
    }

    std::shared_ptr<ScimFilter::Node> parseNot(std::string &err)
    {
        if (matchKeyword("not"))
        {
            if (depth_ >= kMaxDepth)
            {
                err = "SCIM filter exceeds maximum nesting depth";
                return nullptr;
            }
            ++depth_;
            auto inner = parseNot(err);
            --depth_;
            if (!inner)
            {
                return nullptr;
            }
            auto node = std::make_shared<ScimFilter::Node>();
            node->kind = ScimFilter::Node::Kind::Not;
            node->left = inner;
            return node;
        }
        return parsePrimary(err);
    }

    std::shared_ptr<ScimFilter::Node> parsePrimary(std::string &err)
    {
        if (peek().kind == TokenKind::LParen)
        {
            if (depth_ >= kMaxDepth)
            {
                err = "SCIM filter exceeds maximum nesting depth";
                return nullptr;
            }
            advance();
            ++depth_;
            auto inner = parseOr(err);
            --depth_;
            if (!inner)
            {
                return nullptr;
            }
            if (peek().kind != TokenKind::RParen)
            {
                err = "Missing closing ')' in SCIM filter";
                return nullptr;
            }
            advance();
            return inner;
        }

        if (peek().kind != TokenKind::Word)
        {
            err = "Expected attribute name in SCIM filter";
            return nullptr;
        }
        std::string attr = normalizeAttrPath(advance().text);
        if (peek().kind != TokenKind::Word)
        {
            err = "Expected operator after attribute '" + attr + "' in SCIM filter";
            return nullptr;
        }
        std::string op = toLowerAscii(advance().text);
        if (op == "pr")
        {
            auto node = std::make_shared<ScimFilter::Node>();
            node->kind = ScimFilter::Node::Kind::Present;
            node->attrPath = attr;
            return node;
        }
        if (!isComparisonOp(op))
        {
            err = "Unsupported SCIM filter operator: '" + op + "'";
            return nullptr;
        }

        const Token &valTok = peek();
        if (valTok.kind != TokenKind::StringLit && valTok.kind != TokenKind::BoolLit &&
            valTok.kind != TokenKind::NullLit && valTok.kind != TokenKind::NumberLit)
        {
            err = "Expected literal value after operator '" + op + "' in SCIM filter";
            return nullptr;
        }
        advance();

        auto node = std::make_shared<ScimFilter::Node>();
        node->kind = ScimFilter::Node::Kind::Compare;
        node->attrPath = attr;
        node->op = op;
        node->value = valTok.text;
        if (valTok.kind == TokenKind::BoolLit)
        {
            node->valueIsBool = true;
            node->boolVal = (valTok.text == "true");
        }
        else if (valTok.kind == TokenKind::NullLit)
        {
            node->valueIsNull = true;
        }
        return node;
    }

    static constexpr int kMaxDepth = 32;
    const std::vector<Token> &tokens_;
    size_t pos_ = 0;
    int depth_ = 0;
};

struct AttrValues
{
    std::vector<std::string> strings;
    bool isBool = false;
    bool boolVal = false;
};

// #584 review: meta.location / *. $ref filters must compare against the SAME
// base URL form the serializer emits — ScimSchema::trimTrailingSlash strips
// one trailing '/' before building URLs, so an untrimmed caller-supplied
// baseUrl here would silently mismatch ("//scim/v2/..." vs "/scim/v2/...").
std::string normalizeBaseUrl(const std::string &baseUrl)
{
    if (!baseUrl.empty() && baseUrl.back() == '/')
    {
        return baseUrl.substr(0, baseUrl.size() - 1);
    }
    return baseUrl;
}

// #584: the attribute paths each resource type can actually evaluate.
// Anything outside the set answers 400 scimType: invalidPath instead of a
// silent empty match. Keys are NORMALIZED paths (lowercase; bracketed
// value-selection predicates already stripped).
bool userPathKnown(const std::string &attr)
{
    static const std::vector<std::string> kPaths{
      "id",
      "username",
      "externalid",
      "displayname",
      "active",
      "name",
      "name.formatted",
      "emails",
      "emails.value",
      "emails.type",
      "emails.primary",
      "groups",
      "groups.value",
      "groups.display",
      "groups.$ref",
      "meta",
      "meta.resourcetype",
      "meta.created",
      "meta.lastmodified",
      "meta.location",
      "meta.version",
      "schemas",
    };
    return std::find(kPaths.begin(), kPaths.end(), attr) != kPaths.end();
}

bool groupPathKnown(const std::string &attr)
{
    static const std::vector<std::string> kPaths{
      "id",
      "displayname",
      "externalid",
      "members",
      "members.value",
      "members.display",
      "members.$ref",
      "meta",
      "meta.resourcetype",
      "meta.created",
      "meta.lastmodified",
      "meta.location",
      "meta.version",
      "schemas",
    };
    return std::find(kPaths.begin(), kPaths.end(), attr) != kPaths.end();
}

// Walk the parsed tree; every Compare/Present node's attrPath must be known.
bool allPathsKnown(const std::shared_ptr<ScimFilter::Node> &node,
                   bool (*known)(const std::string &),
                   std::string &unknown)
{
    if (!node)
    {
        return true;
    }
    switch (node->kind)
    {
        case ScimFilter::Node::Kind::And:
        case ScimFilter::Node::Kind::Or:
            return allPathsKnown(node->left, known, unknown) &&
                   allPathsKnown(node->right, known, unknown);
        case ScimFilter::Node::Kind::Not:
            return allPathsKnown(node->left, known, unknown);
        case ScimFilter::Node::Kind::Present:
        case ScimFilter::Node::Kind::Compare:
            if (!known(node->attrPath))
            {
                unknown = node->attrPath;
                return false;
            }
            return true;
    }
    return true;
}

AttrValues extractUserAttr(const ScimUserRecord &user,
                           const std::string &attr,
                           const std::string &rawBaseUrl)
{
    const std::string baseUrl = normalizeBaseUrl(rawBaseUrl);
    AttrValues res;
    if (attr == "id")
    {
        if (!user.publicSub.empty())
            res.strings.push_back(user.publicSub);
    }
    else if (attr == "username")
    {
        if (!user.username.empty())
            res.strings.push_back(user.username);
    }
    else if (attr == "externalid")
    {
        if (!user.externalId.empty())
            res.strings.push_back(user.externalId);
    }
    else if (attr == "displayname" || attr == "name.formatted")
    {
        if (!user.displayName.empty())
            res.strings.push_back(user.displayName);
    }
    else if (attr == "name")
    {
        // Presence of the complex name block == a displayName to format it from.
        if (!user.displayName.empty())
            res.strings.push_back(user.displayName);
    }
    else if (attr == "emails" || attr == "emails.value")
    {
        if (!user.email.empty())
            res.strings.push_back(user.email);
    }
    else if (attr == "emails.type")
    {
        // The single email is serialized as type "work" (#584).
        if (!user.email.empty())
            res.strings.push_back("work");
    }
    else if (attr == "emails.primary")
    {
        if (!user.email.empty())
        {
            res.isBool = true;
            res.boolVal = true;
        }
    }
    else if (attr == "active")
    {
        res.isBool = true;
        res.boolVal = user.active;
    }
    else if (attr == "groups.value")
    {
        for (const auto &g : user.groups)
        {
            res.strings.push_back(g.publicId);
        }
    }
    else if (attr == "groups.display")
    {
        for (const auto &g : user.groups)
        {
            res.strings.push_back(g.displayName);
        }
    }
    else if (attr == "groups.$ref" || attr == "groups.ref")
    {
        // "$ref" normalizes unchanged; "ref" covers a caller stripping '$'.
        for (const auto &g : user.groups)
        {
            res.strings.push_back(baseUrl + "/scim/v2/Groups/" + g.publicId);
        }
    }
    else if (attr == "groups")
    {
        // #584 review P2: root complex attributes must evaluate for presence
        // filters (`groups pr`) — one entry per member, same value space as
        // groups.value.
        for (const auto &g : user.groups)
        {
            res.strings.push_back(g.publicId);
        }
    }
    else if (attr == "meta")
    {
        // The meta block is serialized unconditionally alongside the
        // resource; its resourceType is the representative scalar.
        if (!user.publicSub.empty())
            res.strings.push_back("User");
    }
    else if (attr == "schemas")
    {
        // Every serialized resource carries the non-empty schemas array
        // (#584 review): the core User URN is its only entry today.
        if (!user.publicSub.empty())
            res.strings.push_back(kScimSchemaUser);
    }
    else if (attr == "meta.resourcetype")
    {
        if (!user.publicSub.empty())
            res.strings.push_back("User");
    }
    else if (attr == "meta.created")
    {
        if (!user.createdAt.empty())
            res.strings.push_back(user.createdAt);
    }
    else if (attr == "meta.lastmodified")
    {
        if (!user.updatedAt.empty())
            res.strings.push_back(user.updatedAt);
    }
    else if (attr == "meta.location")
    {
        if (!user.publicSub.empty())
            res.strings.push_back(baseUrl + "/scim/v2/Users/" + user.publicSub);
    }
    // "meta.version": known but never emitted -- an absent attribute, so the
    // empty AttrValues below is the honest answer (eq -> no match, ne -> match).
    return res;
}

AttrValues extractGroupAttr(const ScimGroupRecord &group,
                            const std::string &attr,
                            const std::string &rawBaseUrl)
{
    const std::string baseUrl = normalizeBaseUrl(rawBaseUrl);
    AttrValues res;
    if (attr == "id")
    {
        if (!group.publicId.empty())
            res.strings.push_back(group.publicId);
    }
    else if (attr == "displayname")
    {
        if (!group.displayName.empty())
            res.strings.push_back(group.displayName);
    }
    else if (attr == "externalid")
    {
        if (!group.externalId.empty())
            res.strings.push_back(group.externalId);
    }
    else if (attr == "members.value")
    {
        for (const auto &m : group.members)
        {
            res.strings.push_back(m.userPublicSub);
        }
    }
    else if (attr == "members.display")
    {
        for (const auto &m : group.members)
        {
            res.strings.push_back(m.displayName.empty() ? m.username : m.displayName);
        }
    }
    else if (attr == "members.$ref" || attr == "members.ref")
    {
        for (const auto &m : group.members)
        {
            res.strings.push_back(baseUrl + "/scim/v2/Users/" + m.userPublicSub);
        }
    }
    else if (attr == "members")
    {
        // #584 review P2: root complex presence (`members pr`) — one entry
        // per member, same value space as members.value.
        for (const auto &m : group.members)
        {
            res.strings.push_back(m.userPublicSub);
        }
    }
    else if (attr == "meta")
    {
        if (!group.publicId.empty())
            res.strings.push_back("Group");
    }
    else if (attr == "schemas")
    {
        if (!group.publicId.empty())
            res.strings.push_back(kScimSchemaGroup);
    }
    else if (attr == "meta.resourcetype")
    {
        if (!group.publicId.empty())
            res.strings.push_back("Group");
    }
    else if (attr == "meta.created")
    {
        if (!group.createdAt.empty())
            res.strings.push_back(group.createdAt);
    }
    else if (attr == "meta.lastmodified")
    {
        if (!group.updatedAt.empty())
            res.strings.push_back(group.updatedAt);
    }
    else if (attr == "meta.location")
    {
        if (!group.publicId.empty())
            res.strings.push_back(baseUrl + "/scim/v2/Groups/" + group.publicId);
    }
    // "meta.version": known but never emitted (honest absence, see above).
    return res;
}

bool compareSingleString(const std::string &actual,
                         const std::string &op,
                         const std::string &expected)
{
    // RFC 7643/7644: string comparisons default to case-insensitive unless
    // explicitly caseExact; treating standard SCIM strings case-insensitively
    // matches Entra ID and Okta expectations.
    const std::string a = toLowerAscii(actual);
    const std::string b = toLowerAscii(expected);
    if (op == "eq")
        return a == b;
    if (op == "ne")
        return a != b;
    if (op == "co")
        return a.find(b) != std::string::npos;
    if (op == "sw")
        return a.size() >= b.size() && a.compare(0, b.size(), b) == 0;
    if (op == "ew")
        return a.size() >= b.size() && a.compare(a.size() - b.size(), b.size(), b) == 0;
    if (op == "gt")
        return a > b;
    if (op == "ge")
        return a >= b;
    if (op == "lt")
        return a < b;
    if (op == "le")
        return a <= b;
    return false;
}

template <typename Extractor>
bool evalNode(const std::shared_ptr<ScimFilter::Node> &node, const Extractor &extract)
{
    if (!node)
    {
        return true;
    }
    switch (node->kind)
    {
        case ScimFilter::Node::Kind::And:
            return evalNode(node->left, extract) && evalNode(node->right, extract);
        case ScimFilter::Node::Kind::Or:
            return evalNode(node->left, extract) || evalNode(node->right, extract);
        case ScimFilter::Node::Kind::Not:
            return !evalNode(node->left, extract);
        case ScimFilter::Node::Kind::Present:
        {
            auto vals = extract(node->attrPath);
            return vals.isBool || !vals.strings.empty();
        }
        case ScimFilter::Node::Kind::Compare:
        {
            auto vals = extract(node->attrPath);
            if (vals.isBool)
            {
                bool target = node->boolVal;
                if (!node->valueIsBool)
                {
                    const std::string lower = toLowerAscii(node->value);
                    if (lower == "true")
                        target = true;
                    else if (lower == "false")
                        target = false;
                    else
                        return node->op == "ne";
                }
                if (node->op == "eq")
                    return vals.boolVal == target;
                if (node->op == "ne")
                    return vals.boolVal != target;
                return false;
            }
            if (node->valueIsNull)
            {
                if (node->op == "eq")
                    return vals.strings.empty();
                if (node->op == "ne")
                    return !vals.strings.empty();
                return false;
            }
            if (vals.strings.empty())
            {
                return node->op == "ne";
            }
            if (node->op == "ne")
            {
                for (const auto &v : vals.strings)
                {
                    if (compareSingleString(v, "eq", node->value))
                        return false;
                }
                return true;
            }
            for (const auto &v : vals.strings)
            {
                if (compareSingleString(v, node->op, node->value))
                    return true;
            }
            return false;
        }
    }
    return false;
}

}  // namespace

bool ScimFilter::parse(const std::string &expression,
                       ScimFilter &outFilter,
                       std::string &errorOut)
{
    outFilter.root_.reset();
    errorOut.clear();
    const std::string trimmed = trimAscii(expression);
    if (trimmed.empty())
    {
        return true;
    }
    std::vector<Token> tokens;
    if (!tokenize(trimmed, tokens, errorOut))
    {
        return false;
    }
    Parser parser(tokens);
    auto root = parser.parse(errorOut);
    if (!root)
    {
        return false;
    }
    outFilter.root_ = std::move(root);
    return true;
}

bool ScimFilter::matchesUser(const ScimUserRecord &user) const
{
    return matchesUser(user, "");
}

bool ScimFilter::matchesUser(const ScimUserRecord &user, const std::string &baseUrl) const
{
    return evalNode(root_, [&user, &baseUrl](const std::string &attr) {
        return extractUserAttr(user, attr, baseUrl);
    });
}

bool ScimFilter::matchesGroup(const ScimGroupRecord &group) const
{
    return matchesGroup(group, "");
}

bool ScimFilter::matchesGroup(const ScimGroupRecord &group, const std::string &baseUrl) const
{
    return evalNode(root_, [&group, &baseUrl](const std::string &attr) {
        return extractGroupAttr(group, attr, baseUrl);
    });
}

bool ScimFilter::pathsValidForUser(std::string &errorOut) const
{
    errorOut.clear();
    std::string unknown;
    if (!allPathsKnown(root_, &userPathKnown, unknown))
    {
        errorOut = "Unsupported attribute path in SCIM filter: '" + unknown + "'";
        return false;
    }
    return true;
}

bool ScimFilter::pathsValidForGroup(std::string &errorOut) const
{
    errorOut.clear();
    std::string unknown;
    if (!allPathsKnown(root_, &groupPathKnown, unknown))
    {
        errorOut = "Unsupported attribute path in SCIM filter: '" + unknown + "'";
        return false;
    }
    return true;
}

}  // namespace fulla::identity
