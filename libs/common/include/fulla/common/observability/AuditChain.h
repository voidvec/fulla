#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace fulla::common::observability
{

/// Genesis previous-hash anchor for sequence 1 of any audit stream (64 zero hex chars).
inline constexpr char kAuditChainGenesisHash[] =
  "0000000000000000000000000000000000000000000000000000000000000000";

/// Single tamper-evident audit entry belonging to a per-replica/logical stream (P3-8 C3).
struct AuditChainEntry
{
    std::string streamId;
    uint64_t sequence = 0;
    std::string eventId;
    std::string timestampIso;
    std::string actorId;
    std::string action;
    std::string targetType;
    std::string targetId;
    std::string outcome;
    std::string detailsCanonicalJson;
    std::string prevHash;
    std::string eventHash;
};

/// Signed external anchor checkpoint for detecting tail truncation and offline tampering.
struct AuditChainCheckpoint
{
    std::string streamId;
    uint64_t upToSequence = 0;
    std::string headHash;
    std::string createdAtIso;
    std::string keyId;
    std::string signatureB64Url;
};

/// Result of offline chain verification.
struct AuditChainVerificationResult
{
    bool ok = false;
    size_t verifiedCount = 0;
    size_t failedIndex = 0;
    std::string reason;
};

/// Computes the canonical SHA-256 hash (64-char lowercase hex) of an audit chain entry.
/// Uses length-prefixed framing over all immutable fields + prevHash to prevent
/// delimiter-collision ambiguity.
std::string computeAuditEventHash(const AuditChainEntry &entry);

/// Stamps streamId, sequence (prevSequence + 1), prevHash, and eventHash onto a draft entry.
AuditChainEntry appendToAuditChain(
  std::string streamId,
  uint64_t prevSequence,
  std::string prevHash,
  AuditChainEntry draft
);

/// Verifies hash linkage and stream consistency of an ordered audit stream (sequence 1..N)
/// without an external signed checkpoint anchor.
AuditChainVerificationResult verifyAuditChainLinkage(
  const std::vector<AuditChainEntry> &entries
);

/// Verifies an ordered audit stream (sequence 1..N) against hash linkage,
/// stream consistency, and (when anchor is provided) an RS256-signed external
/// checkpoint verified with `rsaPublicKeyPem` (fail-closed on bad/missing signature).
AuditChainVerificationResult verifyAuditChain(
  const std::vector<AuditChainEntry> &entries,
  const std::optional<AuditChainCheckpoint> &anchor = std::nullopt,
  std::string_view rsaPublicKeyPem = {}
);

/// Signs a checkpoint over headEntry using RS256 (RSA PKCS#1 v1.5 + SHA-256).
std::optional<AuditChainCheckpoint> signAuditCheckpoint(
  const AuditChainEntry &headEntry,
  std::string_view createdAtIso,
  std::string_view keyId,
  std::string_view rsaPrivateKeyPem
);

/// Verifies an RS256 checkpoint signature against an RSA public key PEM.
bool verifyAuditCheckpointSignature(
  const AuditChainCheckpoint &checkpoint,
  std::string_view rsaPublicKeyPem
);

}  // namespace fulla::common::observability
