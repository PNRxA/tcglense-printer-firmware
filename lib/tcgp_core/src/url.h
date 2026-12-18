// Server base-URL handling and device-endpoint URL building.
#pragma once
#include <stdint.h>

#include <string>

namespace tcgp {

// Path of the device protocol under the server base URL.
constexpr const char* kDeviceApiPath = "/api/printers/device";

// Longest base URL we accept (it lives in NVS and on the status slip).
constexpr size_t kMaxBaseUrlLen = 200;

struct BaseUrl {
  bool ok = false;
  bool https = false;
  std::string url;    // normalised: lower-case scheme + host, no trailing '/'
  std::string host;   // host[:port] as typed (lower-cased)
  std::string error;  // short reason when !ok
};

// Normalise a user-supplied server base URL:
//  * trims surrounding whitespace and trailing '/'
//  * requires an explicit http:// or https:// scheme (case-insensitive)
//  * requires a non-empty host, rejects whitespace/control chars, '?', '#', '@'
//  * keeps an optional path prefix (for a reverse proxy serving TCGLense under /x)
// Plain http:// is accepted (LAN self-hosting / dev) - `https` says which it is.
BaseUrl normalizeBaseUrl(const std::string& input);

// {base}/api/printers/device{path}. `path` starts with '/'.
std::string deviceUrl(const std::string& base, const std::string& path);

// Endpoint paths (relative to the device API).
std::string pairPath();                       // "/pair"
std::string tokenPath();                      // "/token"
std::string nextJobPath(int waitSeconds);     // "/jobs/next?wait=N" (N clamped 0..25)
std::string rasterPath(uint32_t jobId, uint32_t offset, uint32_t limit);
std::string ackPath(uint32_t jobId);

}  // namespace tcgp
