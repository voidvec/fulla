#pragma once

// P2-5b: CSV parsing and row validation for the admin user bulk import.
//
// Framework-free on purpose (no Drogon, no trantor, no database): the
// adapter layer hands the CSV text of one request in and gets validated
// rows plus a per-line issue list back. Every decision that needs the
// database (existing usernames / addresses, role ids, writes) stays with
// the caller, so this header is also the unit-test surface for the parser.
//
// Document shape (RFC 4180 dialect):
//   * first non-blank record is the header; column names are
//     case-insensitive and may appear in any order;
//   * `username` is mandatory, `email`, `password`, `must_change_password`
//     and `roles` are optional; any other column is a fatal header error
//     (a typo such as `passwrod` must not silently import nobody with a
//     password);
//   * fields may be quoted with `"`; `""` inside quotes is a literal quote;
//     line endings may be LF, CRLF or CR and a quoted field may span lines;
//     a leading UTF-8 BOM is ignored; blank lines are skipped.

#include <cstddef>
#include <string>
#include <vector>

namespace fulla::identity::user_import
{

// Request-level rejection: nothing is returned in Parsed::rows.
enum class Fatal
{
    None,
    TooLarge,     // the text is longer than Limits::maxBytes
    TooManyRows,  // more data records than Limits::maxRows
    Empty,        // no header record at all
    BadHeader     // unreadable header, missing `username`, duplicate or unknown column
};

struct Limits
{
    std::size_t maxBytes = 2 * 1024 * 1024;
    std::size_t maxRows = 2000;
    // One cell. Bounds what a single field can cost before validation runs.
    std::size_t maxFieldLength = 256;
    // The password policy (auth.min_password_length) and the storage bound
    // the registration endpoint applies.
    std::size_t passwordMinLength = 8;
    std::size_t passwordMaxLength = 200;
    std::size_t maxRolesPerRow = 16;
};

struct Row
{
    std::size_t line = 0;  // 1-based physical line where the record starts
    std::string username;
    std::string email;     // canonical per EmailNormalizer (trimmed, lower-cased, Gmail alias folding); empty = no address
    std::string password;  // empty = the caller issues a temporary one
    bool mustChangePassword = false;
    std::vector<std::string> roles;  // trimmed, de-duplicated, file order; may be empty
};

// Error_Catalog names, reused without new catalog entries: the import has no
// error codes of its own, rows point at the code a single-row request would
// have answered.
inline constexpr char kCodeMissingField[] = "VALIDATION_MISSING_REQUIRED_FIELD";
inline constexpr char kCodeInvalidInput[] = "VALIDATION_INVALID_INPUT";
inline constexpr char kCodeFormatError[] = "VALIDATION_FORMAT_ERROR";
inline constexpr char kCodePasswordTooShort[] = "VALIDATION_PASSWORD_TOO_SHORT";
inline constexpr char kCodeConflict[] = "VALIDATION_RESOURCE_CONFLICT";

struct Issue
{
    std::size_t line = 0;  // 0 = the whole document, 1 = the header record
    std::string field;     // column name, or "" when the record itself is broken
    std::string code;
    std::string message;   // never carries a password value
    std::string username;  // the row's username cell as typed ("" when the row has none); lets a report name the row it refused
};

struct Parsed
{
    Fatal fatal = Fatal::None;
    std::string fatalMessage;          // set iff fatal != Fatal::None
    std::vector<Row> rows;             // rows that carry no issue at all
    std::vector<Issue> issues;         // file order; a row with an issue is absent from rows
};

inline constexpr char kColUsername[] = "username";
inline constexpr char kColEmail[] = "email";
inline constexpr char kColPassword[] = "password";
inline constexpr char kColMustChangePassword[] = "must_change_password";
inline constexpr char kColRoles[] = "roles";

/// Parses and validates one CSV document. Never throws for bad input: every
/// problem is reported through Parsed. Deterministic and allocation-bounded
/// by `limits`.
Parsed parse(const std::string &csv, const Limits &limits);

/// Splits a roles cell on `|` or `;`: trims, drops empty tokens,
/// de-duplicates (first occurrence wins), keeps file order.
std::vector<std::string> splitRoles(const std::string &cell);

/// Same rule as self-registration (validation::USERNAME_PATTERN): 1..100
/// characters out of [A-Za-z0-9_]. An address is never a username, so the
/// login dispatch (which routes on '@') cannot be confused.
bool isValidUsername(const std::string &username);

}  // namespace fulla::identity::user_import
