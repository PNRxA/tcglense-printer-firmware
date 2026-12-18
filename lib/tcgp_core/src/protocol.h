// The TCGLense thermal-printer device protocol: request bodies, response
// parsing and validation. Pure C++ (ArduinoJson only), unit-tested on the host.
//
// Authoritative spec: docs/api-contracts.md in the TCGLense repository, section
// on the thermal-printer device protocol.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <string>

namespace tcgp {

constexpr const char* kModel = "atom-printer";
constexpr uint32_t kRasterWidth = 384;
constexpr uint32_t kRowBytes = kRasterWidth / 8;  // 48
constexpr uint32_t kMaxRasterHeight = 1600;
constexpr uint32_t kMaxRasterBytes = kRowBytes * kMaxRasterHeight;  // 76800
constexpr uint32_t kRasterChunk = 16384;  // server caps `limit` here
constexpr uint32_t kMaxCopies = 10;
constexpr size_t kMaxAckDetail = 200;
constexpr size_t kMaxTokenLen = 256;
constexpr int kJobWaitSeconds = 25;

// ---- POST /pair -----------------------------------------------------------
struct PairInfo {
  std::string deviceSecret;
  std::string userCode;         // display form "XXXX-XXXX"
  std::string verificationUrl;  // goes into the printed QR
  uint32_t expiresInSec = 600;
  uint32_t intervalSec = 5;
};
std::string pairRequestBody(const std::string& model, const std::string& firmware);
bool parsePairResponse(const char* body, size_t len, PairInfo& out, std::string& err);

// Canonical display form of a user code: drop '-'/spaces, upper-case, and
// insert a dash after 4 chars. Returns "" if it isn't 8 chars of the
// alphabet ABCDEFGHJKLMNPQRSTUVWXYZ23456789.
std::string formatUserCode(const std::string& raw);

// ---- POST /token ----------------------------------------------------------
std::string tokenRequestBody(const std::string& deviceSecret);

enum class TokenStatus { Pending, Approved };
struct TokenInfo {
  TokenStatus status = TokenStatus::Pending;
  std::string token;  // "tcgp_..." when approved
  long long printerId = 0;
  std::string name;
};
// Parses a 200 body. (A 401 is handled by the caller: restart pairing.)
bool parseTokenResponse(const char* body, size_t len, TokenInfo& out, std::string& err);

// A credential we are willing to store and send: "tcgp_" + printable ASCII,
// no spaces, bounded length.
bool isValidPrinterToken(const std::string& token);

// ---- GET /jobs/next -------------------------------------------------------
struct JobInfo {
  uint32_t id = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t size = 0;
  uint32_t copies = 1;
};
enum class NextJob { None, Job };
// Parses a 200 body: {"job": null} or {"job": {...}}. A job whose fields are
// present but out of range still parses (has its id) so it can be acked
// `failed`; validateJob() decides whether it is printable.
bool parseNextJobResponse(const char* body, size_t len, NextJob& kind, JobInfo& job, std::string& err);
// width == 384, 1 <= height <= 1600, size == 48*height, 1 <= copies <= 10.
bool validateJob(const JobInfo& job, std::string& err);

// ---- GET /jobs/{id}/raster (chunked) --------------------------------------
struct Chunk {
  uint32_t offset;
  uint32_t length;
};
// Number of chunks needed to fetch `size` bytes `chunk` bytes at a time.
uint32_t chunkCount(uint32_t size, uint32_t chunk = kRasterChunk);
// The i-th chunk (offset, expected length).
Chunk chunkAt(uint32_t size, uint32_t index, uint32_t chunk = kRasterChunk);

// ---- POST /jobs/{id}/ack --------------------------------------------------
// {"status":"printed"} or {"status":"failed","detail":"..."}. The detail is
// stripped of control characters and cut to 200 bytes on a UTF-8 boundary.
std::string ackRequestBody(bool printed, const std::string& detail);
std::string sanitizeDetail(const std::string& detail, size_t maxBytes = kMaxAckDetail);

}  // namespace tcgp
