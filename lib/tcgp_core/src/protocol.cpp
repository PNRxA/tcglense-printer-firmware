#include "protocol.h"

#include <ArduinoJson.h>

#include <cctype>

namespace tcgp {

namespace {

const char* kCodeAlphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";

bool parseJson(const char* body, size_t len, JsonDocument& doc, std::string& err) {
  if (body == nullptr || len == 0) {
    err = "empty body";
    return false;
  }
  DeserializationError e = deserializeJson(doc, body, len);
  if (e) {
    err = std::string("bad JSON: ") + e.c_str();
    return false;
  }
  if (!doc.is<JsonObject>()) {
    err = "JSON is not an object";
    return false;
  }
  return true;
}

// Reads a non-negative integer field that fits in uint32; false if absent,
// negative, fractional or too large.
bool readU32(JsonVariantConst v, uint32_t& out) {
  if (!v.is<long long>() && !v.is<unsigned long long>()) return false;
  if (v.is<long long>()) {
    long long x = v.as<long long>();
    if (x < 0 || x > 0xFFFFFFFFLL) return false;
    out = (uint32_t)x;
    return true;
  }
  unsigned long long x = v.as<unsigned long long>();
  if (x > 0xFFFFFFFFULL) return false;
  out = (uint32_t)x;
  return true;
}

std::string stripControl(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    if (c < 0x20 || c == 0x7F) continue;
    out.push_back((char)c);
  }
  return out;
}

}  // namespace

std::string pairRequestBody(const std::string& model, const std::string& firmware) {
  JsonDocument doc;
  doc["model"] = sanitizeDetail(model, 40);
  doc["firmware"] = sanitizeDetail(firmware, 40);
  std::string out;
  serializeJson(doc, out);
  return out;
}

std::string formatUserCode(const std::string& raw) {
  std::string c;
  for (char ch : raw) {
    if (ch == '-' || ch == ' ') continue;
    ch = (char)std::toupper((unsigned char)ch);
    bool ok = false;
    for (const char* a = kCodeAlphabet; *a; a++)
      if (*a == ch) ok = true;
    if (!ok) return "";
    c.push_back(ch);
  }
  if (c.size() != 8) return "";
  return c.substr(0, 4) + "-" + c.substr(4);
}

bool parsePairResponse(const char* body, size_t len, PairInfo& out, std::string& err) {
  JsonDocument doc;
  if (!parseJson(body, len, doc, err)) return false;
  JsonVariantConst secret = doc["device_secret"];
  JsonVariantConst code = doc["user_code"];
  JsonVariantConst url = doc["verification_url"];
  if (!secret.is<const char*>() || !code.is<const char*>() || !url.is<const char*>()) {
    err = "pair response missing fields";
    return false;
  }
  PairInfo p;
  p.deviceSecret = secret.as<const char*>();
  if (p.deviceSecret.empty() || p.deviceSecret.size() > 512) {
    err = "bad device_secret";
    return false;
  }
  for (unsigned char c : p.deviceSecret) {
    if (c <= 0x20 || c >= 0x7F || c == '"' || c == '\\') {
      err = "bad device_secret";
      return false;
    }
  }
  p.userCode = formatUserCode(code.as<const char*>());
  if (p.userCode.empty()) {
    err = "bad user_code";
    return false;
  }
  p.verificationUrl = stripControl(url.as<const char*>());
  if (p.verificationUrl.empty() || p.verificationUrl.size() > 400) {
    err = "bad verification_url";
    return false;
  }
  uint32_t v;
  if (readU32(doc["expires_in"], v) && v > 0) p.expiresInSec = v > 3600 ? 3600 : v;
  if (readU32(doc["interval"], v)) p.intervalSec = v < 1 ? 1 : (v > 60 ? 60 : v);
  out = p;
  return true;
}

std::string tokenRequestBody(const std::string& deviceSecret) {
  JsonDocument doc;
  doc["device_secret"] = deviceSecret;
  std::string out;
  serializeJson(doc, out);
  return out;
}

bool isValidPrinterToken(const std::string& token) {
  if (token.size() <= 5 || token.size() > kMaxTokenLen) return false;
  if (token.compare(0, 5, "tcgp_") != 0) return false;
  for (unsigned char c : token)
    if (c <= 0x20 || c >= 0x7F) return false;
  return true;
}

bool parseTokenResponse(const char* body, size_t len, TokenInfo& out, std::string& err) {
  JsonDocument doc;
  if (!parseJson(body, len, doc, err)) return false;
  JsonVariantConst status = doc["status"];
  if (!status.is<const char*>()) {
    err = "token response has no status";
    return false;
  }
  std::string s = status.as<const char*>();
  TokenInfo t;
  if (s == "pending") {
    t.status = TokenStatus::Pending;
  } else if (s == "approved") {
    t.status = TokenStatus::Approved;
    JsonVariantConst tok = doc["token"];
    if (!tok.is<const char*>() || !isValidPrinterToken(tok.as<const char*>())) {
      err = "approved without a valid tcgp_ token";
      return false;
    }
    t.token = tok.as<const char*>();
    if (doc["printer_id"].is<long long>()) t.printerId = doc["printer_id"].as<long long>();
    if (doc["name"].is<const char*>()) t.name = sanitizeDetail(doc["name"].as<const char*>(), 40);
  } else {
    err = "unknown token status";
    return false;
  }
  out = t;
  return true;
}

bool parseNextJobResponse(const char* body, size_t len, NextJob& kind, JobInfo& job, std::string& err) {
  JsonDocument doc;
  if (!parseJson(body, len, doc, err)) return false;
  JsonVariantConst j = doc["job"];
  if (j.isNull()) {
    // Both {"job": null} and a missing key mean "nothing to print".
    kind = NextJob::None;
    return true;
  }
  if (!j.is<JsonObjectConst>()) {
    err = "job is not an object";
    return false;
  }
  JobInfo out;
  if (!readU32(j["id"], out.id) || out.id == 0) {
    err = "job has no id";
    return false;
  }
  // Missing/odd fields are left at 0 so validateJob() refuses the job and the
  // caller can still ack it `failed` by id.
  readU32(j["width"], out.width);
  readU32(j["height"], out.height);
  readU32(j["size"], out.size);
  if (!j["copies"].isNull()) {
    if (!readU32(j["copies"], out.copies)) out.copies = 0;
  }
  kind = NextJob::Job;
  job = out;
  return true;
}

bool validateJob(const JobInfo& job, std::string& err) {
  if (job.width != kRasterWidth) {
    err = "width " + std::to_string(job.width) + " != 384";
    return false;
  }
  if (job.height < 1 || job.height > kMaxRasterHeight) {
    err = "height " + std::to_string(job.height) + " out of range";
    return false;
  }
  if ((uint64_t)job.size != (uint64_t)kRowBytes * job.height) {
    err = "size " + std::to_string(job.size) + " != 48*height";
    return false;
  }
  if (job.copies < 1 || job.copies > kMaxCopies) {
    err = "copies " + std::to_string(job.copies) + " out of range";
    return false;
  }
  return true;
}

uint32_t chunkCount(uint32_t size, uint32_t chunk) {
  if (chunk == 0) return 0;
  return (size + chunk - 1) / chunk;
}

Chunk chunkAt(uint32_t size, uint32_t index, uint32_t chunk) {
  Chunk c{0, 0};
  uint64_t off = (uint64_t)index * chunk;
  if (chunk == 0 || off >= size) return c;
  c.offset = (uint32_t)off;
  uint32_t rest = size - c.offset;
  c.length = rest < chunk ? rest : chunk;
  return c;
}

std::string sanitizeDetail(const std::string& detail, size_t maxBytes) {
  std::string s = stripControl(detail);
  if (s.size() <= maxBytes) return s;
  size_t cut = maxBytes;
  // Back off to a UTF-8 lead byte so we never emit half a code point.
  while (cut > 0 && ((unsigned char)s[cut] & 0xC0) == 0x80) cut--;
  return s.substr(0, cut);
}

std::string ackRequestBody(bool printed, const std::string& detail) {
  JsonDocument doc;
  doc["status"] = printed ? "printed" : "failed";
  std::string d = sanitizeDetail(detail);
  if (!d.empty()) doc["detail"] = d;
  std::string out;
  serializeJson(doc, out);
  return out;
}

}  // namespace tcgp
