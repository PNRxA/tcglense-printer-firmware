// HTTP(S) client for the device API: one kept-alive connection, certificate
// verification against the embedded Mozilla CA bundle for https:// servers.
#pragma once
#include <HTTPClient.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>

#include <string>

namespace tcgp {

struct ApiResponse {
  int status = 0;         // HTTP status, or <= 0 for a transport error
  std::string body;       // JSON bodies only (capped)
  uint32_t retryAfter = 0;  // seconds, from Retry-After on a 429 (0 = absent)
  std::string error;      // transport error text
};

class ApiClient {
 public:
  // `base` is a normalised base URL (see normalizeBaseUrl).
  void configure(const std::string& base, bool https);
  void setToken(const std::string& token) { token_ = token; }
  const std::string& base() const { return base_; }

  ApiResponse postJson(const std::string& path, const std::string& json, bool auth);
  ApiResponse getJson(const std::string& path, bool auth);
  // GET a raster chunk straight into dst; succeeds only if exactly `expected`
  // bytes arrive with a matching Content-Length.
  ApiResponse getBytes(const std::string& path, uint8_t* dst, uint32_t expected, void (*tick)());

  void disconnect();

 private:
  bool begin(const std::string& path, bool auth);
  ApiResponse finish(int code, bool readBody);
  WiFiClient& client();

  std::string base_;
  bool https_ = true;
  bool bundleSet_ = false;
  std::string token_;
  WiFiClientSecure secure_;
  WiFiClient plain_;
  HTTPClient http_;
};

}  // namespace tcgp
