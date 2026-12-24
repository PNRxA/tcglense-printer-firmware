#include "api_client.h"

#include "backoff.h"
#include "config.h"
#include "url.h"

// Mozilla CA bundle, embedded by board_build.embed_files (scripts/gen_crt_bundle.py).
extern const uint8_t x509_crt_bundle_start[] asm("_binary_data_cert_x509_crt_bundle_bin_start");

namespace tcgp {

namespace {
constexpr size_t kMaxJsonBody = 4096;
const char* kCollect[] = {"Retry-After"};
}  // namespace

void ApiClient::configure(const std::string& base, bool https) {
  disconnect();
  base_ = base;
  https_ = https;
  if (https_) {
    // Real verification: the server chain must lead to a CA in the bundle.
    // (There is deliberately no setInsecure() anywhere in this firmware.)
    // (Set once: arduino-esp32 re-indexes the bundle on every call.)
    if (!bundleSet_) {
      secure_.setCACertBundle(x509_crt_bundle_start);
      bundleSet_ = true;
    }
    secure_.setHandshakeTimeout(30);
  }
  http_.setReuse(true);
  http_.setTimeout(HTTP_TIMEOUT_MS);
  http_.setConnectTimeout(HTTP_CONNECT_TIMEOUT_MS);
  http_.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
  http_.setUserAgent("tcglense-printer/" TCGP_FIRMWARE_VERSION " (atom-printer)");
}

WiFiClient& ApiClient::client() { return https_ ? (WiFiClient&)secure_ : plain_; }

void ApiClient::disconnect() {
  http_.end();
  secure_.stop();
  plain_.stop();
}

bool ApiClient::begin(const std::string& path, bool auth) {
  std::string url = deviceUrl(base_, path);
  if (!http_.begin(client(), String(url.c_str()))) return false;
  http_.collectHeaders(kCollect, 1);
  http_.addHeader("Accept", "application/json");
  if (auth) http_.addHeader("Authorization", String(("Bearer " + token_).c_str()));
  return true;
}

ApiResponse ApiClient::finish(int code, bool readBody) {
  ApiResponse r;
  r.status = code;
  if (code <= 0) {
    r.error = HTTPClient::errorToString(code).c_str();
    http_.end();
    client().stop();  // never reuse a connection in an unknown state
    return r;
  }
  if (code == 429) r.retryAfter = parseRetryAfter(http_.header("Retry-After").c_str(), 5, 600);
  if (readBody && !statusHasNoBody(code)) {
    int size = http_.getSize();
    if (size < 0 || size <= (int)kMaxJsonBody) {
      String s = http_.getString();
      if (s.length() <= kMaxJsonBody) r.body = s.c_str();
    } else {
      client().stop();  // unread oversized body: drop the connection
    }
  }
  http_.end();
  return r;
}

ApiResponse ApiClient::postJson(const std::string& path, const std::string& json, bool auth) {
  if (!begin(path, auth)) return ApiResponse{-1, "", 0, "bad URL"};
  http_.addHeader("Content-Type", "application/json");
  int code = http_.sendRequest("POST", (uint8_t*)json.data(), json.size());
  return finish(code, true);
}

ApiResponse ApiClient::getJson(const std::string& path, bool auth) {
  if (!begin(path, auth)) return ApiResponse{-1, "", 0, "bad URL"};
  int code = http_.GET();
  return finish(code, true);
}

ApiResponse ApiClient::getBytes(const std::string& path, uint8_t* dst, uint32_t expected, void (*tick)()) {
  ApiResponse r;
  if (!begin(path, true)) return ApiResponse{-1, "", 0, "bad URL"};
  http_.addHeader("Accept", "application/octet-stream");
  int code = http_.GET();
  if (code != 200) return finish(code, false);
  r.status = code;
  int size = http_.getSize();
  if (size != (int)expected) {
    r.status = -100;
    r.error = "Content-Length " + std::to_string(size) + " != " + std::to_string(expected);
    http_.end();
    client().stop();
    return r;
  }
  WiFiClient* s = http_.getStreamPtr();
  uint32_t got = 0, last = millis();
  while (s && got < expected) {
    int avail = s->available();
    if (avail > 0) {
      uint32_t want = expected - got;
      int n = s->read(dst + got, (size_t)avail < want ? (size_t)avail : want);
      if (n > 0) {
        got += (uint32_t)n;
        last = millis();
      }
    } else if (!s->connected()) {
      break;
    } else if (millis() - last > 15000) {
      break;
    } else {
      delay(1);
    }
    if (tick) tick();
  }
  if (got != expected) {
    r.status = -101;
    r.error = "short read " + std::to_string(got) + "/" + std::to_string(expected);
    http_.end();
    client().stop();
    return r;
  }
  http_.end();
  return r;
}

}  // namespace tcgp
