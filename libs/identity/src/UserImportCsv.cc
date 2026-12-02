#include <fulla/identity/UserImportCsv.h>

#include <fulla/common/utils/EmailNormalizer.h>

#include <map>
#include <unordered_set>
#include <utility>

namespace fulla::identity::user_import
{

namespace
{

constexpr std::size_t kUsernameMaxLength = 100;  // validation::USERNAME_PATTERN
constexpr std::size_t kRoleNameMaxLength = 64;
constexpr std::size_t kEmailMaxLength = 254;  // RFC 5321

struct Record
{
    std::size_t line = 0;  // physical line where the record starts
    std::vector<std::string> fields;
    std::string error;     // non-empty: the record is malformed
};

bool isBlank(char c)
{
    return c == ' ' || c == '\t';
}

bool isAllBlank(const std::string &s)
{
    for (char c : s)
    {
        if (!isBlank(c))
            return false;
    }
    return true;
}

std::string trimmed(const std::string &s)
{
    std::size_t begin = 0;
    std::size_t end = s.size();
    while (begin < end && isBlank(s[begin]))
        ++begin;
    while (end > begin && isBlank(s[end - 1]))
        --end;
    return s.substr(begin, end - begin);
}

std::string asciiLower(std::string s)
{
    for (char &c : s)
    {
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::string withoutBom(const std::string &csv)
{
    const unsigned char ef = 0xEF;
    const unsigned char bb = 0xBB;
    const unsigned char bf = 0xBF;
    if (csv.size() >= 3 && static_cast<unsigned char>(csv[0]) == ef &&
        static_cast<unsigned char>(csv[1]) == bb && static_cast<unsigned char>(csv[2]) == bf)
    {
        return csv.substr(3);
    }
    return csv;
}

bool isBlankRecord(const Record &record)
{
    return record.error.empty() && record.fields.size() == 1 &&
           trimmed(record.fields[0]).empty();
}

// Splits the document into records. A quoting error does not abort the
// scan: the broken record is marked and the scanner resumes at the next
// line break, so every later row still gets its own verdict.
std::vector<Record> tokenize(const std::string &text)
{
    std::vector<Record> records;
    Record current;
    current.line = 1;
    std::string field;
    bool inQuotes = false;
    // A quoted field is closed; only blanks may follow before the delimiter.
    bool quoteClosed = false;
    std::size_t line = 1;
    std::size_t i = 0;
    const std::size_t n = text.size();

    auto endRecord = [&] {
        current.fields.push_back(std::move(field));
        field.clear();
        records.push_back(std::move(current));
        current = Record{};
        current.line = line + 1;
        inQuotes = false;
        quoteClosed = false;
    };
    auto skipToLineEnd = [&] {
        while (i < n && text[i] != '\n' && text[i] != '\r')
            ++i;
    };

    while (i < n)
    {
        const char c = text[i];
        if (inQuotes)
        {
            if (c == '"')
            {
                if (i + 1 < n && text[i + 1] == '"')
                {
                    field.push_back('"');
                    i += 2;
                    continue;
                }
                inQuotes = false;
                quoteClosed = true;
                ++i;
                continue;
            }
            if (c == '\r' || c == '\n')
            {
                // CRLF (or a lone CR) inside quotes is one line break.
                field.push_back('\n');
                ++line;
                ++i;
                if (c == '\r' && i < n && text[i] == '\n')
                    ++i;
                continue;
            }
            field.push_back(c);
            ++i;
            continue;
        }

        switch (c)
        {
            case '"':
                // Lenient about hand-edited files: blanks before an opening
                // quote (` "x"`) are dropped. Spreadsheet writers never emit
                // them, people do.
                if (!quoteClosed && isAllBlank(field))
                {
                    field.clear();
                    inQuotes = true;
                    ++i;
                }
                else
                {
                    current.error = "unexpected quote character";
                    skipToLineEnd();
                }
                break;
            case ',':
                current.fields.push_back(std::move(field));
                field.clear();
                quoteClosed = false;
                ++i;
                break;
            case '\n':
            case '\r':
                if (c == '\r' && i + 1 < n && text[i + 1] == '\n')
                    ++i;
                ++i;
                endRecord();
                ++line;
                break;
            default:
                if (quoteClosed && isBlank(c))
                {
                    ++i;
                }
                else if (quoteClosed)
                {
                    current.error = "unexpected text after a closing quote";
                    skipToLineEnd();
                }
                else
                {
                    field.push_back(c);
                    ++i;
                }
                break;
        }
    }
    if (inQuotes)
    {
        current.error = "unterminated quoted field";
        endRecord();
    }
    else if (!field.empty() || !current.fields.empty() || quoteClosed)
    {
        // A last record without a trailing line break.
        endRecord();
    }
    return records;
}

const char *columnName(std::size_t index)
{
    const char *names[] = {
      kColUsername, kColEmail, kColPassword, kColMustChangePassword, kColRoles};
    return index < 5 ? names[index] : "";
}

// Position of a known column name in the canonical list, or -1.
int columnId(const std::string &lowerName)
{
    for (int id = 0; id < 5; ++id)
    {
        if (lowerName == columnName(static_cast<std::size_t>(id)))
            return id;
    }
    return -1;
}

bool isValidEmail(const std::string &email)
{
    if (email.empty() || email.size() > kEmailMaxLength)
        return false;
    const std::size_t at = email.find('@');
    if (at == std::string::npos || at == 0 || at + 1 >= email.size())
        return false;
    if (email.find('@', at + 1) != std::string::npos)
        return false;
    for (char c : email)
    {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f || c == ' ')
            return false;
    }
    const std::string domain = email.substr(at + 1);
    const std::size_t dot = domain.find('.');
    return dot != std::string::npos && dot > 0 && dot + 1 < domain.size();
}

}  // namespace

std::vector<std::string> splitRoles(const std::string &cell)
{
    std::vector<std::string> out;
    std::string token;
    auto flush = [&] {
        std::string role = trimmed(token);
        token.clear();
        if (role.empty())
            return;
        for (const auto &existing : out)
        {
            if (existing == role)
                return;
        }
        out.push_back(std::move(role));
    };
    for (char c : cell)
    {
        if (c == '|' || c == ';')
            flush();
        else
            token.push_back(c);
    }
    flush();
    return out;
}

bool isValidUsername(const std::string &username)
{
    if (username.empty() || username.size() > kUsernameMaxLength)
        return false;
    for (char c : username)
    {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_';
        if (!ok)
            return false;
    }
    return true;
}

Parsed parse(const std::string &csv, const Limits &limits)
{
    Parsed out;
    if (csv.size() > limits.maxBytes)
    {
        out.fatal = Fatal::TooLarge;
        out.fatalMessage =
          "the CSV is larger than the " + std::to_string(limits.maxBytes) + "-byte limit";
        return out;
    }

    const std::vector<Record> records = tokenize(withoutBom(csv));

    // ---- header -----------------------------------------------------------
    std::size_t header = 0;
    while (header < records.size() && isBlankRecord(records[header]))
        ++header;
    if (header == records.size())
    {
        out.fatal = Fatal::Empty;
        out.fatalMessage = "the CSV has no header record";
        return out;
    }
    if (!records[header].error.empty())
    {
        out.fatal = Fatal::BadHeader;
        out.fatalMessage = "header record: " + records[header].error;
        return out;
    }

    // canonical column id -> position in the record
    std::map<std::size_t, std::size_t> positionOf;
    std::vector<std::string> headerProblems;
    const std::vector<std::string> &names = records[header].fields;
    for (std::size_t idx = 0; idx < names.size(); ++idx)
    {
        const std::string lower = asciiLower(trimmed(names[idx]));
        if (lower.empty())
        {
            headerProblems.push_back("column " + std::to_string(idx + 1) + " has no name");
            continue;
        }
        const int id = columnId(lower);
        if (id < 0)
        {
            headerProblems.push_back("unknown column '" + lower + "'");
            continue;
        }
        if (positionOf.count(static_cast<std::size_t>(id)) != 0)
        {
            headerProblems.push_back("duplicate column '" + lower + "'");
            continue;
        }
        positionOf[static_cast<std::size_t>(id)] = idx;
    }
    if (positionOf.find(0) == positionOf.end())
    {
        headerProblems.insert(headerProblems.begin(), std::string("the 'username' column is required"));
    }
    if (!headerProblems.empty())
    {
        out.fatal = Fatal::BadHeader;
        out.fatalMessage = "invalid header: ";
        for (std::size_t i = 0; i < headerProblems.size(); ++i)
        {
            if (i != 0)
                out.fatalMessage += "; ";
            out.fatalMessage += headerProblems[i];
        }
        return out;
    }

    // ---- data records -----------------------------------------------------
    std::unordered_set<std::string> seenUsernames;
    std::unordered_set<std::string> seenEmails;
    std::size_t dataRecords = 0;
    const std::size_t width = names.size();

    for (std::size_t r = header + 1; r < records.size(); ++r)
    {
        const Record &record = records[r];
        if (isBlankRecord(record))
            continue;
        ++dataRecords;
        if (dataRecords > limits.maxRows)
        {
            // The whole document is refused: a silent prefix would make the
            // caller believe everything was imported.
            out.fatal = Fatal::TooManyRows;
            out.fatalMessage = "the CSV has more than " + std::to_string(limits.maxRows) +
                               " data rows; split it into smaller files";
            out.rows.clear();
            out.issues.clear();
            return out;
        }

        std::vector<Issue> rowIssues;
        if (!record.error.empty())
        {
            out.issues.push_back(Issue{record.line, std::string(), kCodeFormatError, record.error});
            continue;
        }
        if (record.fields.size() != width)
        {
            out.issues.push_back(Issue{record.line,
                                       std::string(),
                                       kCodeFormatError,
                                       "expected " + std::to_string(width) + " columns but found " +
                                         std::to_string(record.fields.size())});
            continue;
        }

        for (std::size_t idx = 0; idx < width; ++idx)
        {
            if (record.fields[idx].size() > limits.maxFieldLength)
            {
                rowIssues.push_back(Issue{record.line,
                                          columnName(static_cast<std::size_t>(columnId(
                                            asciiLower(trimmed(names[idx]))))),
                                          kCodeFormatError,
                                          "column '" + names[idx] + "' is longer than " +
                                            std::to_string(limits.maxFieldLength) + " bytes"});
            }
        }

        // Trimmed text of a column present in the header (username always is).
        auto text = [&](std::size_t columnIdValue) -> std::string {
            return trimmed(record.fields[positionOf[columnIdValue]]);
        };

        Row row;
        row.line = record.line;

        const std::string username = text(0);
        if (username.empty())
        {
            rowIssues.push_back(
              Issue{record.line, kColUsername, kCodeMissingField, "username is required"});
        }
        else if (!isValidUsername(username))
        {
            rowIssues.push_back(Issue{record.line,
                                      kColUsername,
                                      kCodeFormatError,
                                      "username must be 1-100 characters out of letters, digits "
                                      "and '_'"});
        }
        else if (!seenUsernames.insert(asciiLower(username)).second)
        {
            rowIssues.push_back(Issue{record.line,
                                      kColUsername,
                                      kCodeConflict,
                                      "username appears more than once in this file"});
        }
        else
        {
            row.username = username;
        }

        if (positionOf.count(1) != 0)
        {
            // Same canonicalization the registration / single-create path
            // stores (trim + lowercase + Gmail alias folding, see
            // EmailNormalizer): the DB unique index and the login identifier
            // dispatch operate on folded addresses, so an alias spelling of
            // an existing account must resolve to skipped, and two alias
            // spellings inside one file are a duplicate -- not two accounts.
            const std::string email = ::fulla::common::utils::normalizeEmail(text(1));
            if (!email.empty())
            {
                if (!isValidEmail(email))
                {
                    rowIssues.push_back(Issue{record.line,
                                              kColEmail,
                                              kCodeFormatError,
                                              "email is not a valid address"});
                }
                else if (!seenEmails.insert(email).second)
                {
                    rowIssues.push_back(Issue{record.line,
                                              kColEmail,
                                              kCodeConflict,
                                              "email appears more than once in this file"});
                }
                else
                {
                    row.email = email;
                }
            }
        }

        if (positionOf.count(2) != 0)
        {
            // Never trimmed: the password is stored exactly as supplied.
            std::string password = record.fields[positionOf[2]];
            if (!password.empty())
            {
                if (password.size() < limits.passwordMinLength)
                {
                    rowIssues.push_back(Issue{
                      record.line,
                      kColPassword,
                      kCodePasswordTooShort,
                      "password must be at least " + std::to_string(limits.passwordMinLength) +
                        " characters"});
                }
                else if (password.size() > limits.passwordMaxLength)
                {
                    rowIssues.push_back(
                      Issue{record.line,
                            kColPassword,
                            kCodeFormatError,
                            "password is longer than " + std::to_string(limits.passwordMaxLength) +
                              " characters"});
                }
                else
                {
                    row.password = std::move(password);
                }
            }
        }

        if (positionOf.count(3) != 0)
        {
            const std::string flag = asciiLower(text(3));
            if (flag == "true" || flag == "1" || flag == "yes")
                row.mustChangePassword = true;
            else if (flag != "false" && flag != "0" && flag != "no" && !flag.empty())
            {
                rowIssues.push_back(Issue{record.line,
                                          kColMustChangePassword,
                                          kCodeInvalidInput,
                                          "must_change_password must be true or false"});
            }
        }

        if (positionOf.count(4) != 0)
        {
            row.roles = splitRoles(text(4));
            for (const auto &role : row.roles)
            {
                if (role.size() > kRoleNameMaxLength)
                {
                    rowIssues.push_back(Issue{record.line,
                                              kColRoles,
                                              kCodeFormatError,
                                              "a role name is longer than " +
                                                std::to_string(kRoleNameMaxLength) + " characters"});
                }
            }
            if (row.roles.size() > limits.maxRolesPerRow)
            {
                rowIssues.push_back(Issue{record.line,
                                          kColRoles,
                                          kCodeFormatError,
                                          "a row may name at most " +
                                            std::to_string(limits.maxRolesPerRow) + " roles"});
            }
        }

        if (rowIssues.empty())
            out.rows.push_back(std::move(row));
        else
        {
            // Name the refused row: the username cell as typed (never a
            // password) is what lets a report point at the line to fix.
            for (auto &issue : rowIssues)
            {
                issue.username = username;
                out.issues.push_back(std::move(issue));
            }
        }
    }
    return out;
}

}  // namespace fulla::identity::user_import
