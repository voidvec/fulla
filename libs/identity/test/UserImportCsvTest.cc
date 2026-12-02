// libs/identity/test/UserImportCsvTest.cc
//
// P2-5b: unit tests for the framework-free CSV parser behind the admin user
// bulk import (libs/identity/src/UserImportCsv.cc). Covers the RFC 4180
// dialect (quoting, line endings, BOM), header mapping, request-level fatal
// outcomes, per-row validation issues and the document limits.

#include <fulla/identity/UserImportCsv.h>

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace
{

namespace ui = fulla::identity::user_import;

ui::Limits smallLimits()
{
    ui::Limits limits;
    limits.maxBytes = 4096;
    limits.maxRows = 5;
    limits.maxFieldLength = 32;
    limits.passwordMinLength = 8;
    limits.passwordMaxLength = 64;
    limits.maxRolesPerRow = 3;
    return limits;
}

bool hasIssue(const ui::Parsed &parsed, std::size_t line, const char *code, const char *field)
{
    for (const auto &issue : parsed.issues)
    {
        if (issue.line == line && issue.code == code && issue.field == field)
            return true;
    }
    return false;
}

}  // namespace

TEST(UserImportCsv, MinimalHeaderAndRows)
{
    auto parsed = ui::parse("username\nalice\nbob\n", smallLimits());
    ASSERT_EQ(parsed.fatal, ui::Fatal::None);
    ASSERT_EQ(parsed.issues.size(), 0u);
    ASSERT_EQ(parsed.rows.size(), 2u);
    EXPECT_EQ(parsed.rows[0].username, "alice");
    EXPECT_EQ(parsed.rows[0].line, 2u);
    EXPECT_EQ(parsed.rows[0].password, "");
    EXPECT_FALSE(parsed.rows[0].mustChangePassword);
    EXPECT_TRUE(parsed.rows[0].roles.empty());
    EXPECT_EQ(parsed.rows[1].username, "bob");
    EXPECT_EQ(parsed.rows[1].line, 3u);
}

TEST(UserImportCsv, ColumnsAreCaseInsensitiveAndOrderFree)
{
    auto parsed = ui::parse(
      "Roles,Password,UserName,must_change_password,EMAIL\n"
      "auditor|user,Secret123!,carol,true,Carol@Example.COM\n",
      smallLimits()
    );
    ASSERT_EQ(parsed.fatal, ui::Fatal::None);
    ASSERT_EQ(parsed.issues.size(), 0u);
    ASSERT_EQ(parsed.rows.size(), 1u);
    const auto &row = parsed.rows[0];
    EXPECT_EQ(row.username, "carol");
    EXPECT_EQ(row.password, "Secret123!");
    // The address is canonicalised; the single-create endpoint stores it the
    // same way and duplicate detection relies on one spelling.
    EXPECT_EQ(row.email, "carol@example.com");
    EXPECT_TRUE(row.mustChangePassword);
    ASSERT_EQ(row.roles.size(), 2u);
    EXPECT_EQ(row.roles[0], "auditor");
    EXPECT_EQ(row.roles[1], "user");
}

TEST(UserImportCsv, LastRecordWithoutLineBreakAndBlankLinesAreHandled)
{
    auto parsed = ui::parse("username\n\n   \nalice\n\nbob", smallLimits());
    ASSERT_EQ(parsed.fatal, ui::Fatal::None);
    ASSERT_EQ(parsed.rows.size(), 2u);
    // Line numbers are physical: the blank lines count.
    EXPECT_EQ(parsed.rows[0].line, 4u);
    EXPECT_EQ(parsed.rows[1].line, 6u);
}

TEST(UserImportCsv, QuotingFollowsRfc4180)
{
    // A quoted field may hold the delimiter, an escaped quote and even a
    // line break (the password column is the one that accepts all three);
    // blanks around a quoted cell are tolerated.
    auto parsed = ui::parse(
      "username,email,password\n"
      "\"alice\",\"a,b@example.com\",\"pw-one-123\"\n"
      "\"bob\",\"b@example.com\",\"say \"\"hi\"\"\nline two\"\n"
      " carol , \"c@example.com\" , \"pw-three-123\"\n",
      smallLimits()
    );
    ASSERT_EQ(parsed.fatal, ui::Fatal::None);
    ASSERT_EQ(parsed.issues.size(), 0u);
    ASSERT_EQ(parsed.rows.size(), 3u);
    EXPECT_EQ(parsed.rows[0].email, "a,b@example.com");
    EXPECT_EQ(parsed.rows[1].username, "bob");
    EXPECT_EQ(parsed.rows[1].password, "say \"hi\"\nline two");
    // A quoted record spans two physical lines (3-4): the next one is line 5.
    EXPECT_EQ(parsed.rows[2].line, 5u);
    EXPECT_EQ(parsed.rows[2].username, "carol");
    EXPECT_EQ(parsed.rows[2].email, "c@example.com");
}

TEST(UserImportCsv, CrLfCrAndBomAreAccepted)
{
    auto parsed = ui::parse("\xEF\xBB\xBFusername,email\r\nalice,a@example.com\rbob,b@example.com\r\n", smallLimits());
    ASSERT_EQ(parsed.fatal, ui::Fatal::None);
    ASSERT_EQ(parsed.issues.size(), 0u);
    ASSERT_EQ(parsed.rows.size(), 2u);
    EXPECT_EQ(parsed.rows[0].email, "a@example.com");
    EXPECT_EQ(parsed.rows[1].email, "b@example.com");
}

TEST(UserImportCsv, EmptyDocumentIsFatal)
{
    auto parsed = ui::parse("\n\n  \n", smallLimits());
    EXPECT_EQ(parsed.fatal, ui::Fatal::Empty);
    EXPECT_FALSE(parsed.fatalMessage.empty());
    EXPECT_TRUE(parsed.rows.empty());
}

TEST(UserImportCsv, HeaderProblemsAreFatal)
{
    // username column required
    auto noUsername = ui::parse("email,password\na@example.com,Secret123!\n", smallLimits());
    EXPECT_EQ(noUsername.fatal, ui::Fatal::BadHeader);
    EXPECT_NE(noUsername.fatalMessage.find("username"), std::string::npos);
    EXPECT_TRUE(noUsername.rows.empty());

    // a typo must not silently import nobody with a password
    auto typo = ui::parse("username,passwrod\nalice,Secret123!\n", smallLimits());
    EXPECT_EQ(typo.fatal, ui::Fatal::BadHeader);
    EXPECT_NE(typo.fatalMessage.find("unknown column 'passwrod'"), std::string::npos);

    // duplicated column
    auto duplicate = ui::parse("username,email,EMAIL\nalice,a@example.com,b@example.com\n", smallLimits());
    EXPECT_EQ(duplicate.fatal, ui::Fatal::BadHeader);
    EXPECT_NE(duplicate.fatalMessage.find("duplicate column 'email'"), std::string::npos);

    // unnamed column
    auto unnamed = ui::parse("username,\nalice,x\n", smallLimits());
    EXPECT_EQ(unnamed.fatal, ui::Fatal::BadHeader);
    EXPECT_NE(unnamed.fatalMessage.find("has no name"), std::string::npos);

    // unreadable header
    auto broken = ui::parse("\"username,x\nalice\n", smallLimits());
    EXPECT_EQ(broken.fatal, ui::Fatal::BadHeader);
    EXPECT_NE(broken.fatalMessage.find("header record"), std::string::npos);
}

TEST(UserImportCsv, OversizedDocumentIsFatalWithoutParsing)
{
    ui::Limits limits = smallLimits();
    limits.maxBytes = 10;
    auto parsed = ui::parse("username\nalice\nbob\n", limits);
    EXPECT_EQ(parsed.fatal, ui::Fatal::TooLarge);
    EXPECT_NE(parsed.fatalMessage.find("10"), std::string::npos);
    EXPECT_TRUE(parsed.rows.empty());
    EXPECT_TRUE(parsed.issues.empty());
}

TEST(UserImportCsv, RowCapRefusesTheWholeDocument)
{
    ui::Limits limits = smallLimits();
    limits.maxRows = 2;
    // Exactly the cap is fine.
    auto atCap = ui::parse("username\nalice\nbob\n", limits);
    ASSERT_EQ(atCap.fatal, ui::Fatal::None);
    ASSERT_EQ(atCap.rows.size(), 2u);
    // One more row refuses everything: no silent prefix import.
    auto overCap = ui::parse("username\nalice\nbob\ncarol\n", limits);
    EXPECT_EQ(overCap.fatal, ui::Fatal::TooManyRows);
    EXPECT_TRUE(overCap.rows.empty());
    EXPECT_TRUE(overCap.issues.empty());
}

TEST(UserImportCsv, RowValidationIssues)
{
    // Five columns everywhere (the last cell of a line may be empty).
    ui::Limits limits = smallLimits();
    limits.maxRows = 20;
    auto parsed = ui::parse(
      "username,email,password,must_change_password,roles\n"
      ",a@example.com,Secret123!,false,\n"                 // 2: missing username
      "al ice,a2@example.com,Secret123!,false,\n"          // 3: space in username
      "alice@x,a3@example.com,Secret123!,false,\n"         // 4: '@' is never a username
      "dave,a4@example.com,short,false,\n"                 // 5: short password
      "erin,not-an-address,Secret123!,false,\n"            // 6: bad email
      "frank,a6@example.com,Secret123!,maybe,\n"           // 7: bad flag
      "grace\n"                                            // 8: too few columns
      "heidi,a8@example.com,Secret123!,false,user,extra\n" // 9: too many columns
      "ivan,a9@example.com,Secret123!,false,user\n"        // 10: fine
      "IVAN,a10@example.com,Secret123!,false,\n"           // 11: duplicate (case-insensitive)
      "judy,a9@example.com,Secret123!,false,\n"            // 12: duplicate email
      "mallory,a13@example.com,Secret123!,false,r1|r2|r3|r4\n"  // 13: too many roles
      "nancy,a14@example.com,0123456789012345678901234567890123456789012345678901234567890123456789,ture,\n"  // 14: too long, bad flag
      "oscar,a15@example.com,Secret123!,false,\n"          // 15: fine
      ,
      limits
    );
    ASSERT_EQ(parsed.fatal, ui::Fatal::None);
    ASSERT_EQ(parsed.rows.size(), 2u);
    EXPECT_EQ(parsed.rows[0].username, "ivan");
    ASSERT_EQ(parsed.rows[0].roles.size(), 1u);
    EXPECT_EQ(parsed.rows[0].roles[0], "user");
    EXPECT_EQ(parsed.rows[1].username, "oscar");

    EXPECT_TRUE(hasIssue(parsed, 2, ui::kCodeMissingField, "username"));
    EXPECT_TRUE(hasIssue(parsed, 3, ui::kCodeFormatError, "username"));
    EXPECT_TRUE(hasIssue(parsed, 4, ui::kCodeFormatError, "username"));
    EXPECT_TRUE(hasIssue(parsed, 5, ui::kCodePasswordTooShort, "password"));
    EXPECT_TRUE(hasIssue(parsed, 6, ui::kCodeFormatError, "email"));
    EXPECT_TRUE(hasIssue(parsed, 7, ui::kCodeInvalidInput, "must_change_password"));
    EXPECT_TRUE(hasIssue(parsed, 8, ui::kCodeFormatError, ""));
    EXPECT_TRUE(hasIssue(parsed, 9, ui::kCodeFormatError, ""));
    EXPECT_TRUE(hasIssue(parsed, 11, ui::kCodeConflict, "username"));
    EXPECT_TRUE(hasIssue(parsed, 12, ui::kCodeConflict, "email"));
    EXPECT_TRUE(hasIssue(parsed, 13, ui::kCodeFormatError, "roles"));
    EXPECT_TRUE(hasIssue(parsed, 14, ui::kCodeFormatError, "password"));
    // Line 14 also carries an invalid flag: a row reports every problem it has.
    EXPECT_TRUE(hasIssue(parsed, 14, ui::kCodeInvalidInput, "must_change_password"));
}

TEST(UserImportCsv, IssuesNeverCarryAPasswordValue)
{
    auto parsed = ui::parse("username,password\nalice,xyz\n", smallLimits());
    ASSERT_EQ(parsed.issues.size(), 1u);
    EXPECT_EQ(parsed.issues[0].code, ui::kCodePasswordTooShort);
    EXPECT_EQ(parsed.issues[0].message.find("xyz"), std::string::npos);
    // The refused row is named by its username cell (a report can point at
    // the line to fix); a bad username row still carries the typed value.
    EXPECT_EQ(parsed.issues[0].username, "alice");

    auto badName = ui::parse("username,password\nal ice,Secret123!\n", smallLimits());
    ASSERT_EQ(badName.issues.size(), 1u);
    EXPECT_EQ(badName.issues[0].username, "al ice");
}

TEST(UserImportCsv, PasswordIsStoredExactlyAsSupplied)
{
    auto parsed = ui::parse("username,password\nalice,  Secret123!  \n", smallLimits());
    ASSERT_EQ(parsed.fatal, ui::Fatal::None);
    ASSERT_EQ(parsed.issues.size(), 0u);
    ASSERT_EQ(parsed.rows.size(), 1u);
    EXPECT_EQ(parsed.rows[0].password, "  Secret123!  ");
}

TEST(UserImportCsv, BooleanSpellings)
{
    ui::Limits limits = smallLimits();
    limits.maxRows = 10;
    auto parsed = ui::parse(
      "username,must_change_password\nalice,true\nbob,1\ncarol,YES\ndave,false\nerin,0\nfrank,no\n",
      limits
    );
    ASSERT_EQ(parsed.issues.size(), 0u);
    ASSERT_EQ(parsed.rows.size(), 6u);
    EXPECT_TRUE(parsed.rows[0].mustChangePassword);
    EXPECT_TRUE(parsed.rows[1].mustChangePassword);
    EXPECT_TRUE(parsed.rows[2].mustChangePassword);
    EXPECT_FALSE(parsed.rows[3].mustChangePassword);
    EXPECT_FALSE(parsed.rows[4].mustChangePassword);
    EXPECT_FALSE(parsed.rows[5].mustChangePassword);
}

TEST(UserImportCsv, MalformedQuotingOnlyCostsItsOwnRecord)
{
    // An unterminated quote swallows text up to the NEXT quote character, so
    // that case has to sit at the end of the document to be recoverable at
    // all; it then costs exactly one record.
    auto parsed = ui::parse(
      "username\n"
      "al\"ice\n"        // 2: quote inside an unquoted field
      "\"carol\"x\n"     // 3: text after a closing quote
      "dave\n"           // 4: fine
      "\"bob\n"          // 5: unterminated quote (runs to end of input)
      ,
      smallLimits()
    );
    ASSERT_EQ(parsed.fatal, ui::Fatal::None);
    ASSERT_EQ(parsed.rows.size(), 1u);
    EXPECT_EQ(parsed.rows[0].username, "dave");
    ASSERT_EQ(parsed.issues.size(), 3u);
    EXPECT_TRUE(hasIssue(parsed, 2, ui::kCodeFormatError, ""));
    EXPECT_TRUE(hasIssue(parsed, 3, ui::kCodeFormatError, ""));
    EXPECT_TRUE(hasIssue(parsed, 5, ui::kCodeFormatError, ""));
}

TEST(UserImportCsv, SplitRolesTrimsDeduplicatesAndAcceptsBothSeparators)
{
    auto roles = ui::splitRoles(" user | auditor;user;; admin ");
    ASSERT_EQ(roles.size(), 3u);
    EXPECT_EQ(roles[0], "user");
    EXPECT_EQ(roles[1], "auditor");
    EXPECT_EQ(roles[2], "admin");
    EXPECT_TRUE(ui::splitRoles("").empty());
    EXPECT_TRUE(ui::splitRoles(" | ; ").empty());
}

TEST(UserImportCsv, UsernameRuleMatchesSelfRegistration)
{
    EXPECT_TRUE(ui::isValidUsername("a"));
    EXPECT_TRUE(ui::isValidUsername("Alice_01"));
    EXPECT_FALSE(ui::isValidUsername(""));
    EXPECT_FALSE(ui::isValidUsername("al ice"));
    EXPECT_FALSE(ui::isValidUsername("alice@x"));
    EXPECT_FALSE(ui::isValidUsername(std::string(101, 'a')));
    EXPECT_TRUE(ui::isValidUsername(std::string(100, 'a')));
}

TEST(UserImportCsv, EmailsAreNormalizedLikeRegistration)
{
    // The stored unique index and the login dispatch operate on
    // EmailNormalizer-folded addresses: an alias spelling of an existing
    // account must dedupe against it, and two alias spellings in one file
    // are one address -- not two accounts.
    auto parsed = ui::parse(
      "username,email\n"
      "alice,U.X+tag@Gmail.com\n"
      "bob,ux@gmail.com\n"  // same folded address as alice -> duplicate
      "carol,Carol@Example.COM\n",
      smallLimits()
    );
    ASSERT_EQ(parsed.fatal, ui::Fatal::None);
    ASSERT_EQ(parsed.rows.size(), 2u);
    EXPECT_EQ(parsed.rows[0].email, "ux@gmail.com");  // folded, lower-cased
    EXPECT_EQ(parsed.rows[1].email, "carol@example.com");
    ASSERT_EQ(parsed.issues.size(), 1u);
    EXPECT_TRUE(hasIssue(parsed, 3, ui::kCodeConflict, "email"));
}

TEST(UserImportCsv, FieldLengthLimitIsReportedPerColumn)
{
    ui::Limits limits = smallLimits();
    limits.maxFieldLength = 8;
    auto parsed = ui::parse("username,email\nalice,name@example.com\n", limits);
    ASSERT_EQ(parsed.fatal, ui::Fatal::None);
    ASSERT_EQ(parsed.issues.size(), 1u);
    EXPECT_TRUE(hasIssue(parsed, 2, ui::kCodeFormatError, "email"));
    EXPECT_EQ(parsed.issues[0].message.find("name@example.com"), std::string::npos);
}
