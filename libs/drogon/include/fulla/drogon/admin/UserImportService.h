#pragma once

// P2-5b: application service behind POST /api/admin/users/import.
//
// Contract (see UserAdminController::initApiDocs and apps/server/openapi.yaml):
//   body  { "csv": string (required), "mode": "partial" | "strict" (default
//          "partial"), "default_roles": [string] (default ["user"]),
//          "email_verified": bool (default false) }
//   400   request-level problem: unreadable JSON, missing `csv`, a document
//         over the size / row cap, a bad header. Standard error envelope.
//   200   the import report. Rows carry one of three statuses:
//           created  the user exists (with its subject mapping and roles);
//           skipped  the username or the address already exists -- a re-run
//                    of the same file never duplicates anybody;
//           failed   the row is invalid, names an unknown role, or its write
//                    failed.
//         `mode` decides what a problem costs:
//           partial  every importable row is written (autocommit per row);
//           strict   any skipped or failed row refuses the whole import
//                    BEFORE anything is written, and the writes themselves
//                    run in ONE transaction (a mid-way failure rolls back
//                    every row).
//
// Parsing and row validation live in the Domain layer
// (fulla::identity::user_import); this service adds the database-facing
// steps: existing usernames / addresses, role ids, password hashing off the
// IO loop, the writes, and the audit trail.

#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>
#include <drogon/orm/DbClient.h>

#include <functional>
#include <memory>
#include <string>

namespace fulla::drogon::admin
{

class UserImportService
{
  public:
    using ResponseCallback =
      std::shared_ptr<std::function<void(const ::drogon::HttpResponsePtr &)>>;

    static void importUsers(const ::drogon::HttpRequestPtr &req, ResponseCallback cb);
};

}  // namespace fulla::drogon::admin
