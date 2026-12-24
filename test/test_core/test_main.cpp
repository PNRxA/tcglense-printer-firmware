// Host-side unit tests for lib/tcgp_core:  pio test -e native
#include <unity.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "backoff.h"
#include "crt_bundle.h"
#include "device_state.h"
#include "escpos.h"
#include "protocol.h"
#include "raster.h"
#include "url.h"

using namespace tcgp;

void setUp() {}
void tearDown() {}

static bool parsePair(const std::string& s, PairInfo& p, std::string& err) {
  return parsePairResponse(s.data(), s.size(), p, err);
}
static bool parseTok(const std::string& s, TokenInfo& t, std::string& err) {
  return parseTokenResponse(s.data(), s.size(), t, err);
}
static bool parseNext(const std::string& s, NextJob& k, JobInfo& j, std::string& err) {
  return parseNextJobResponse(s.data(), s.size(), k, j, err);
}

// ---------------------------------------------------------------- url

void test_url_normalises() {
  BaseUrl u = normalizeBaseUrl("  HTTPS://TCGLense.com/  ");
  TEST_ASSERT_TRUE(u.ok);
  TEST_ASSERT_TRUE(u.https);
  TEST_ASSERT_EQUAL_STRING("https://tcglense.com", u.url.c_str());
  TEST_ASSERT_EQUAL_STRING("tcglense.com", u.host.c_str());

  u = normalizeBaseUrl("http://192.168.1.20:8080");
  TEST_ASSERT_TRUE(u.ok);
  TEST_ASSERT_FALSE(u.https);
  TEST_ASSERT_EQUAL_STRING("http://192.168.1.20:8080", u.url.c_str());

  u = normalizeBaseUrl("https://example.org//tcg///");
  TEST_ASSERT_TRUE(u.ok);
  TEST_ASSERT_EQUAL_STRING("https://example.org/tcg", u.url.c_str());
}

void test_url_rejects() {
  const char* bad[] = {"",
                       "tcglense.com",
                       "ftp://x.com",
                       "https://",
                       "https:///path",
                       "https://a b.com",
                       "https://x.com?q=1",
                       "https://x.com#frag",
                       "https://user@x.com",
                       "https://x.com:0",
                       "https://x.com:99999",
                       "https://x.com:abc",
                       "https://x.com:",
                       "https://\x01x.com"};
  for (const char* b : bad) {
    BaseUrl u = normalizeBaseUrl(b);
    TEST_ASSERT_FALSE_MESSAGE(u.ok, b);
    TEST_ASSERT_FALSE(u.error.empty());
  }
  TEST_ASSERT_FALSE(normalizeBaseUrl("https://" + std::string(300, 'a') + ".com").ok);
}

void test_url_paths() {
  TEST_ASSERT_EQUAL_STRING("https://h/api/printers/device/pair", deviceUrl("https://h", pairPath()).c_str());
  TEST_ASSERT_EQUAL_STRING("/token", tokenPath().c_str());
  TEST_ASSERT_EQUAL_STRING("/jobs/next?wait=25", nextJobPath(25).c_str());
  TEST_ASSERT_EQUAL_STRING("/jobs/next?wait=25", nextJobPath(99).c_str());
  TEST_ASSERT_EQUAL_STRING("/jobs/next?wait=0", nextJobPath(-3).c_str());
  TEST_ASSERT_EQUAL_STRING("/jobs/7/raster?offset=16384&limit=16384", rasterPath(7, 16384, 16384).c_str());
  TEST_ASSERT_EQUAL_STRING("/jobs/4294967295/ack", ackPath(4294967295u).c_str());
}

// ---------------------------------------------------------------- pair / token

void test_pair_body() {
  TEST_ASSERT_EQUAL_STRING("{\"model\":\"atom-printer\",\"firmware\":\"0.1.0\"}",
                           pairRequestBody(kModel, "0.1.0").c_str());
  std::string b = pairRequestBody(std::string(60, 'x') + "\n", "1\"2");
  TEST_ASSERT_EQUAL_STRING(("{\"model\":\"" + std::string(40, 'x') + "\",\"firmware\":\"1\\\"2\"}").c_str(), b.c_str());
}

void test_pair_parse_ok() {
  PairInfo p;
  std::string err;
  TEST_ASSERT_TRUE(parsePair(
      R"({"device_secret":"a1b2c3","user_code":"abcd-efgh","verification_url":"https://tcglense.com/printers/pair?code=ABCD-EFGH","expires_in":600,"interval":5})",
      p, err));
  TEST_ASSERT_EQUAL_STRING("a1b2c3", p.deviceSecret.c_str());
  TEST_ASSERT_EQUAL_STRING("ABCD-EFGH", p.userCode.c_str());
  TEST_ASSERT_EQUAL_STRING("https://tcglense.com/printers/pair?code=ABCD-EFGH", p.verificationUrl.c_str());
  TEST_ASSERT_EQUAL_UINT32(600, p.expiresInSec);
  TEST_ASSERT_EQUAL_UINT32(5, p.intervalSec);

  // Defaults + clamping, extra fields ignored.
  TEST_ASSERT_TRUE(parsePair(
      R"({"device_secret":"s","user_code":"ABCDEFGH","verification_url":"u","interval":0,"extra":[1,2]})", p, err));
  TEST_ASSERT_EQUAL_UINT32(600, p.expiresInSec);
  TEST_ASSERT_EQUAL_UINT32(1, p.intervalSec);
  TEST_ASSERT_TRUE(
      parsePair(R"({"device_secret":"s","user_code":"ABCD EFGH","verification_url":"u","interval":3600})", p, err));
  TEST_ASSERT_EQUAL_UINT32(60, p.intervalSec);
}

void test_pair_parse_bad() {
  PairInfo p;
  std::string err;
  TEST_ASSERT_FALSE(parsePair("", p, err));
  TEST_ASSERT_FALSE(parsePair("not json", p, err));
  TEST_ASSERT_FALSE(parsePair("[]", p, err));
  TEST_ASSERT_FALSE(parsePair(R"({"user_code":"ABCD-EFGH","verification_url":"u"})", p, err));
  // 0/O/1/I are not in the alphabet; wrong length.
  TEST_ASSERT_FALSE(parsePair(R"({"device_secret":"s","user_code":"ABCD-EFG0","verification_url":"u"})", p, err));
  TEST_ASSERT_FALSE(parsePair(R"({"device_secret":"s","user_code":"ABCD-EFG","verification_url":"u"})", p, err));
  TEST_ASSERT_FALSE(parsePair(R"({"device_secret":"s s","user_code":"ABCD-EFGH","verification_url":"u"})", p, err));
  TEST_ASSERT_FALSE(parsePair(R"({"device_secret":"s","user_code":"ABCD-EFGH","verification_url":""})", p, err));
  TEST_ASSERT_FALSE(parsePair(R"({"device_secret":5,"user_code":"ABCD-EFGH","verification_url":"u"})", p, err));
}

void test_user_code_format() {
  TEST_ASSERT_EQUAL_STRING("ABCD-EFGH", formatUserCode("abcdefgh").c_str());
  TEST_ASSERT_EQUAL_STRING("2345-6789", formatUserCode(" 2345 - 6789 ").c_str());
  TEST_ASSERT_EQUAL_STRING("", formatUserCode("ABCD-EFGI").c_str());
  TEST_ASSERT_EQUAL_STRING("", formatUserCode("ABCD-EFGHJ").c_str());
}

void test_token() {
  TEST_ASSERT_EQUAL_STRING("{\"device_secret\":\"abc\"}", tokenRequestBody("abc").c_str());
  TokenInfo t;
  std::string err;
  TEST_ASSERT_TRUE(parseTok(R"({"status":"pending"})", t, err));
  TEST_ASSERT_TRUE(t.status == TokenStatus::Pending);
  TEST_ASSERT_TRUE(
      parseTok(R"({"status":"approved","token":"tcgp_abcDEF123","printer_id":12,"name":"Desk printer"})", t, err));
  TEST_ASSERT_TRUE(t.status == TokenStatus::Approved);
  TEST_ASSERT_EQUAL_STRING("tcgp_abcDEF123", t.token.c_str());
  TEST_ASSERT_EQUAL_INT64(12, t.printerId);
  TEST_ASSERT_EQUAL_STRING("Desk printer", t.name.c_str());
  // Approved without a usable token is an error, not a silent success.
  TEST_ASSERT_FALSE(parseTok(R"({"status":"approved"})", t, err));
  TEST_ASSERT_FALSE(parseTok(R"({"status":"approved","token":"tcgl_wrongkind"})", t, err));
  TEST_ASSERT_FALSE(parseTok(R"({"status":"approved","token":"tcgp_"})", t, err));
  TEST_ASSERT_FALSE(parseTok(R"({"status":"denied"})", t, err));
  TEST_ASSERT_FALSE(parseTok(R"({})", t, err));
}

void test_token_validation() {
  TEST_ASSERT_TRUE(isValidPrinterToken("tcgp_x"));
  TEST_ASSERT_FALSE(isValidPrinterToken("tcgp_"));
  TEST_ASSERT_FALSE(isValidPrinterToken("tcgp_a b"));
  TEST_ASSERT_FALSE(isValidPrinterToken("tcgo_abc"));
  TEST_ASSERT_FALSE(isValidPrinterToken("tcgp_" + std::string(300, 'a')));
}

// ---------------------------------------------------------------- jobs

void test_next_job() {
  NextJob k;
  JobInfo j;
  std::string err;
  TEST_ASSERT_TRUE(parseNext(R"({"job":null})", k, j, err));
  TEST_ASSERT_TRUE(k == NextJob::None);
  TEST_ASSERT_TRUE(parseNext(R"({})", k, j, err));
  TEST_ASSERT_TRUE(k == NextJob::None);
  TEST_ASSERT_TRUE(parseNext(R"({"job":{"id":7,"width":384,"height":620,"size":29760,"copies":1}})", k, j, err));
  TEST_ASSERT_TRUE(k == NextJob::Job);
  TEST_ASSERT_EQUAL_UINT32(7, j.id);
  TEST_ASSERT_EQUAL_UINT32(620, j.height);
  TEST_ASSERT_TRUE(validateJob(j, err));
  // copies defaults to 1 when absent.
  TEST_ASSERT_TRUE(parseNext(R"({"job":{"id":8,"width":384,"height":1,"size":48}})", k, j, err));
  TEST_ASSERT_EQUAL_UINT32(1, j.copies);
  TEST_ASSERT_TRUE(validateJob(j, err));
  // A job with odd fields still parses (so it can be acked failed) but is invalid.
  TEST_ASSERT_TRUE(parseNext(R"({"job":{"id":9,"width":"384","height":-1,"size":1.5,"copies":-2}})", k, j, err));
  TEST_ASSERT_EQUAL_UINT32(9, j.id);
  TEST_ASSERT_FALSE(validateJob(j, err));
  // No id = unusable.
  TEST_ASSERT_FALSE(parseNext(R"({"job":{"width":384}})", k, j, err));
  TEST_ASSERT_FALSE(parseNext(R"({"job":3})", k, j, err));
  TEST_ASSERT_FALSE(parseNext(R"(garbage)", k, j, err));
}

void test_validate_job() {
  std::string err;
  JobInfo j{1, 384, 1600, 76800, 10};
  TEST_ASSERT_TRUE(validateJob(j, err));
  j.height = 1601;
  j.size = 48 * 1601;
  TEST_ASSERT_FALSE(validateJob(j, err));
  j = JobInfo{1, 384, 10, 479, 1};
  TEST_ASSERT_FALSE(validateJob(j, err));
  TEST_ASSERT_TRUE(err.find("size") != std::string::npos);
  j = JobInfo{1, 576, 10, 480, 1};
  TEST_ASSERT_FALSE(validateJob(j, err));
  j = JobInfo{1, 384, 0, 0, 1};
  TEST_ASSERT_FALSE(validateJob(j, err));
  j = JobInfo{1, 384, 10, 480, 0};
  TEST_ASSERT_FALSE(validateJob(j, err));
  j = JobInfo{1, 384, 10, 480, 11};
  TEST_ASSERT_FALSE(validateJob(j, err));
}

void test_chunks() {
  TEST_ASSERT_EQUAL_UINT32(5, chunkCount(76800));
  Chunk c = chunkAt(76800, 4);
  TEST_ASSERT_EQUAL_UINT32(65536, c.offset);
  TEST_ASSERT_EQUAL_UINT32(11264, c.length);
  c = chunkAt(76800, 5);
  TEST_ASSERT_EQUAL_UINT32(0, c.length);
  TEST_ASSERT_EQUAL_UINT32(1, chunkCount(48));
  TEST_ASSERT_EQUAL_UINT32(48, chunkAt(48, 0).length);
  TEST_ASSERT_EQUAL_UINT32(1, chunkCount(16384));
  TEST_ASSERT_EQUAL_UINT32(2, chunkCount(16385));
  // Chunks tile the raster exactly.
  uint32_t total = 0;
  for (uint32_t i = 0; i < chunkCount(29760); i++) {
    Chunk k = chunkAt(29760, i);
    TEST_ASSERT_EQUAL_UINT32(total, k.offset);
    total += k.length;
  }
  TEST_ASSERT_EQUAL_UINT32(29760, total);
}

void test_ack_body() {
  TEST_ASSERT_EQUAL_STRING("{\"status\":\"printed\"}", ackRequestBody(true, "").c_str());
  TEST_ASSERT_EQUAL_STRING("{\"status\":\"failed\",\"detail\":\"bad size\"}",
                           ackRequestBody(false, "bad\n size").c_str());
  std::string longDetail(250, 'x');
  std::string body = ackRequestBody(false, longDetail);
  TEST_ASSERT_TRUE(body.find(std::string(200, 'x') + "\"") != std::string::npos);
  TEST_ASSERT_TRUE(body.find(std::string(201, 'x')) == std::string::npos);
  // UTF-8 never cut mid code point: 199 ASCII + a 2-byte char straddling 200.
  std::string utf = std::string(199, 'a') + "\xC3\xA9" + "zz";
  std::string s = sanitizeDetail(utf);
  TEST_ASSERT_EQUAL_UINT32(199, s.size());
}

// ---------------------------------------------------------------- backoff

void test_backoff() {
  Backoff b(1000, 60000);
  TEST_ASSERT_EQUAL_UINT32(1000, b.ceilingMs());
  uint32_t d = b.nextDelayMs(0);
  TEST_ASSERT_EQUAL_UINT32(500, d);  // equal jitter: [d/2, d]
  TEST_ASSERT_EQUAL_UINT32(2000, b.ceilingMs());
  d = b.nextDelayMs(0xFFFFFFFF);
  TEST_ASSERT_TRUE(d >= 1000 && d <= 2000);
  for (int i = 0; i < 40; i++) b.nextDelayMs(12345);
  TEST_ASSERT_EQUAL_UINT32(60000, b.ceilingMs());
  d = b.nextDelayMs(7);
  TEST_ASSERT_TRUE(d >= 30000 && d <= 60000);
  b.reset();
  TEST_ASSERT_EQUAL_UINT32(1000, b.ceilingMs());
  TEST_ASSERT_EQUAL_UINT32(0, b.failures());
}

void test_retry_after() {
  TEST_ASSERT_EQUAL_UINT32(120, parseRetryAfter("120", 5, 600));
  TEST_ASSERT_EQUAL_UINT32(7, parseRetryAfter(" 7 ", 5, 600));
  TEST_ASSERT_EQUAL_UINT32(600, parseRetryAfter("99999999999", 5, 600));
  TEST_ASSERT_EQUAL_UINT32(1, parseRetryAfter("0", 5, 600));
  TEST_ASSERT_EQUAL_UINT32(5, parseRetryAfter("Wed, 21 Oct 2015 07:28:00 GMT", 5, 600));
  TEST_ASSERT_EQUAL_UINT32(5, parseRetryAfter("12abc", 5, 600));
  TEST_ASSERT_EQUAL_UINT32(5, parseRetryAfter(nullptr, 5, 600));
  TEST_ASSERT_EQUAL_UINT32(5, parseRetryAfter("", 5, 600));
}

void test_classify() {
  TEST_ASSERT_TRUE(classifyStatus(200) == HttpOutcome::Ok);
  TEST_ASSERT_TRUE(classifyStatus(204) == HttpOutcome::Ok);
  TEST_ASSERT_TRUE(classifyStatus(401) == HttpOutcome::Unauthorized);
  TEST_ASSERT_TRUE(classifyStatus(429) == HttpOutcome::RateLimited);
  TEST_ASSERT_TRUE(classifyStatus(404) == HttpOutcome::NotFound);
  TEST_ASSERT_TRUE(classifyStatus(416) == HttpOutcome::RangeError);
  TEST_ASSERT_TRUE(classifyStatus(422) == HttpOutcome::ClientError);
  TEST_ASSERT_TRUE(classifyStatus(503) == HttpOutcome::Transient);
  TEST_ASSERT_TRUE(classifyStatus(-1) == HttpOutcome::Transient);
  TEST_ASSERT_TRUE(classifyStatus(0) == HttpOutcome::Transient);
  TEST_ASSERT_TRUE(statusHasNoBody(100));
  TEST_ASSERT_TRUE(statusHasNoBody(204));
  TEST_ASSERT_TRUE(statusHasNoBody(304));
  TEST_ASSERT_FALSE(statusHasNoBody(200));
  TEST_ASSERT_FALSE(statusHasNoBody(401));
  TEST_ASSERT_FALSE(statusHasNoBody(500));
}

// ---------------------------------------------------------------- ESC/POS + pacing

void test_escpos_bytes() {
  Bytes b;
  escInit(b);
  escRasterHeader(b, 48, 620);
  escFeedLines(b, 2);
  const uint8_t want[] = {0x1B, 0x40, 0x1D, 0x76, 0x30, 0x00, 48, 0, 0x6C, 0x02, 0x0A, 0x0A};
  TEST_ASSERT_EQUAL_UINT32(sizeof(want), b.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(want, b.data(), sizeof(want));

  b.clear();
  escSetBaud(b, 115200);
  const uint8_t baud115[] = {0x1B, 0x23, 0x23, 0x53, 0x42, 0x44, 0x52, 0x00, 0xC2, 0x01, 0x00};
  TEST_ASSERT_EQUAL_UINT8_ARRAY(baud115, b.data(), sizeof(baud115));
  b.clear();
  escSetBaud(b, 9600);
  const uint8_t baud96[] = {0x1B, 0x23, 0x23, 0x53, 0x42, 0x44, 0x52, 0x80, 0x25, 0x00, 0x00};
  TEST_ASSERT_EQUAL_UINT8_ARRAY(baud96, b.data(), sizeof(baud96));
  b.clear();
  escHeat(b, 7, 80, 2);
  const uint8_t heat[] = {0x1B, 0x37, 7, 80, 2};
  TEST_ASSERT_EQUAL_UINT8_ARRAY(heat, b.data(), sizeof(heat));
}

void test_pacing() {
  TEST_ASSERT_EQUAL_UINT32(1000, uartMs(960, 9600));
  TEST_ASSERT_EQUAL_UINT32(2, uartMs(1, 9600));  // 1.04 ms rounds up
  PacingConfig cfg;  // 9600 baud, 16 rows/band, 240 rows/s, 20 ms margin
  TEST_ASSERT_EQUAL_UINT32(39, bandCount(620, cfg));
  Band b = planBand(620, 0, 48, cfg);
  TEST_ASSERT_EQUAL_UINT16(0, b.firstRow);
  TEST_ASSERT_EQUAL_UINT16(16, b.rows);
  TEST_ASSERT_EQUAL_UINT32(768, b.dataBytes);
  TEST_ASSERT_EQUAL_UINT32(776, b.wireBytes);
  TEST_ASSERT_EQUAL_UINT32(809, b.txMs);  // 7760 bits @ 9600
  TEST_ASSERT_EQUAL_UINT32(67, b.printMs);
  TEST_ASSERT_EQUAL_UINT32(87, b.waitAfterMs);
  Band last = planBand(620, 38, 48, cfg);
  TEST_ASSERT_EQUAL_UINT16(608, last.firstRow);
  TEST_ASSERT_EQUAL_UINT16(12, last.rows);
  TEST_ASSERT_EQUAL_UINT16(0, planBand(620, 39, 48, cfg).rows);
  // Bands tile the image.
  uint32_t rows = 0;
  for (uint32_t i = 0; i < bandCount(1600, cfg); i++) rows += planBand(1600, i, 48, cfg).rows;
  TEST_ASSERT_EQUAL_UINT32(1600, rows);
  // 1600 rows at 9600 baud: ~83 s on the wire + ~9 s settle.
  uint32_t est = estimatePrintMs(1600, 48, cfg);
  TEST_ASSERT_TRUE(est > 85000 && est < 95000);
  cfg.baud = 115200;
  est = estimatePrintMs(1600, 48, cfg);
  TEST_ASSERT_TRUE(est > 14000 && est < 17000);
}

// ---------------------------------------------------------------- raster / slips

void test_canvas() {
  Canvas c(2);
  c.set(0, 0);
  c.set(7, 0);
  c.set(383, 1);
  c.set(384, 1);  // out of range: ignored
  c.set(-1, 0);
  TEST_ASSERT_EQUAL_UINT8(0x81, c.bytes()[0]);
  TEST_ASSERT_EQUAL_UINT8(0x01, c.bytes()[48 + 47]);
  TEST_ASSERT_TRUE(c.get(383, 1));
  TEST_ASSERT_FALSE(c.get(382, 1));
  c.set(0, 0, false);
  TEST_ASSERT_EQUAL_UINT8(0x01, c.bytes()[0]);
  TEST_ASSERT_EQUAL_UINT32(96, c.bytes().size());
}

void test_text() {
  TEST_ASSERT_EQUAL_INT(0, textWidth("", 2));
  TEST_ASSERT_EQUAL_INT(5, textWidth("A", 1));
  TEST_ASSERT_EQUAL_INT(22, textWidth("AB", 2));  // 2*6*2 - 2
  TEST_ASSERT_EQUAL_INT(30, maxCharsPerLine(2));  // (384-16+2)/12
  Canvas c(8);
  drawText(c, 0, 0, "I", 1);
  // 'I' row 0 = .###. -> pixels 1..3
  TEST_ASSERT_FALSE(c.get(0, 0));
  TEST_ASSERT_TRUE(c.get(1, 0));
  TEST_ASSERT_TRUE(c.get(3, 0));
  TEST_ASSERT_FALSE(c.get(4, 0));
  TEST_ASSERT_TRUE(c.get(2, 3));
}

void test_wrap() {
  auto l = wrapText("the quick brown fox jumps", 10);
  TEST_ASSERT_EQUAL_UINT32(3, l.size());
  TEST_ASSERT_EQUAL_STRING("the quick", l[0].c_str());
  TEST_ASSERT_EQUAL_STRING("brown fox", l[1].c_str());
  TEST_ASSERT_EQUAL_STRING("jumps", l[2].c_str());
  l = wrapText("go https://tcglense.com/printers/pair now", 10);
  for (auto& s : l) TEST_ASSERT_TRUE(s.size() <= 10);
  TEST_ASSERT_EQUAL_STRING("go", l[0].c_str());
  TEST_ASSERT_EQUAL_STRING("https://tc", l[1].c_str());
  l = wrapText("a\nb", 10);
  TEST_ASSERT_EQUAL_UINT32(2, l.size());
  TEST_ASSERT_EQUAL_UINT32(0, wrapText("", 10).size());
}

void test_qr() {
  std::string url = "https://tcglense.com/printers/pair?code=ABCD-EFGH";
  QrPlan p = planQr(url, 6);
  TEST_ASSERT_TRUE(p.size > 0);
  TEST_ASSERT_EQUAL_INT(17 + 4 * p.version, p.size);
  TEST_ASSERT_EQUAL_INT(6, p.module);
  TEST_ASSERT_TRUE((p.size + 8) * p.module <= 384);
  // Too long to fit at module 6 -> module shrinks, still fits the width.
  std::string longUrl = "https://example.org/" + std::string(300, 'x');
  QrPlan q = planQr(longUrl, 6);
  TEST_ASSERT_TRUE(q.size > 0);
  TEST_ASSERT_TRUE(q.module < 6);
  TEST_ASSERT_TRUE((q.size + 8) * q.module <= 384);
  TEST_ASSERT_EQUAL_INT(0, planQr(std::string(2000, 'x'), 6).size);
  TEST_ASSERT_EQUAL_INT(0, planQr("", 6).size);

  // Finder pattern: top-left module is dark, deterministic output.
  Canvas c(p.dots);
  drawQr(c, 0, url, 6);
  int x0 = (384 - p.dots) / 2;
  TEST_ASSERT_TRUE(c.get(x0, 0));
  TEST_ASSERT_TRUE(c.get(x0 + 6 * 7 - 1, 0));  // 7-module finder edge
  TEST_ASSERT_FALSE(c.get(x0 - 1, 0));         // quiet zone
  Canvas c2(p.dots);
  drawQr(c2, 0, url, 6);
  TEST_ASSERT_TRUE(c.bytes() == c2.bytes());
}

void test_wifi_qr_payload() {
  TEST_ASSERT_EQUAL_STRING("WIFI:T:WPA;S:TCGLense-Printer-AB12;P:pass;;",
                           wifiQrPayload("TCGLense-Printer-AB12", "pass").c_str());
  TEST_ASSERT_EQUAL_STRING("WIFI:T:WPA;S:a\\;b\\,c\\:d\\\\e\\\"f;P:x\\;;;", wifiQrPayload("a;b,c:d\\e\"f", "x;").c_str());
  TEST_ASSERT_EQUAL_STRING("WIFI:T:nopass;S:open;;", wifiQrPayload("open", "").c_str());
}

static void dumpPbm(const Canvas& c, const char* name) {
  const char* dir = std::getenv("TCGP_DUMP_DIR");
  if (!dir) return;
  std::string path = std::string(dir) + "/" + name + ".pbm";
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return;
  std::fprintf(f, "P4\n384 %d\n", c.height());
  std::fwrite(c.bytes().data(), 1, c.bytes().size(), f);
  std::fclose(f);
}

void test_slips() {
  Canvas pair = pairingSlip("ABCD-EFGH", "https://tcglense.com/printers/pair?code=ABCD-EFGH",
                            "https://tcglense.com", 600);
  TEST_ASSERT_TRUE(pair.height() > 300 && pair.height() < 1600);
  TEST_ASSERT_EQUAL_UINT32((uint32_t)pair.height() * 48, pair.bytes().size());
  dumpPbm(pair, "pairing");

  Canvas wifi = wifiSetupSlip("TCGLense-Printer-AB12", "k7m2p9xq", "192.168.4.1", "https://tcglense.com");
  TEST_ASSERT_TRUE(wifi.height() > 300 && wifi.height() < 1600);
  dumpPbm(wifi, "wifi");

  StatusInfo s;
  s.firmware = "0.1.0";
  s.printerName = "Desk printer";
  s.printerId = 12;
  s.server = "https://tcglense.com";
  s.ssid = "Home";
  s.rssi = -61;
  s.ip = "192.168.1.50";
  s.uptimeSec = 3725;
  s.freeHeap = 90000;
  s.largestBlock = 60000;
  s.jobsPrinted = 3;
  s.lastJob = "#7 printed";
  Canvas st = statusSlip(s);
  TEST_ASSERT_TRUE(st.height() > 200 && st.height() < 1600);
  dumpPbm(st, "status");
  dumpPbm(messageSlip("Server URL rejected", "URL must start with https:// or http://"), "message");

  // Same inputs -> byte-identical output.
  Canvas pair2 = pairingSlip("ABCD-EFGH", "https://tcglense.com/printers/pair?code=ABCD-EFGH",
                             "https://tcglense.com", 600);
  TEST_ASSERT_TRUE(pair.bytes() == pair2.bytes());
}

// ---------------------------------------------------------------- state machine

void test_transitions() {
  TEST_ASSERT_TRUE(transition(State::Boot, Event::WifiUp, false) == State::Unpaired);
  TEST_ASSERT_TRUE(transition(State::Boot, Event::WifiUp, true) == State::Paired);
  TEST_ASSERT_TRUE(transition(State::Unpaired, Event::PairStarted, false) == State::Pairing);
  TEST_ASSERT_TRUE(transition(State::Pairing, Event::PairExpired, false) == State::Unpaired);
  TEST_ASSERT_TRUE(transition(State::Pairing, Event::NewCodeRequested, false) == State::Unpaired);
  TEST_ASSERT_TRUE(transition(State::Pairing, Event::Approved, true) == State::Paired);
  TEST_ASSERT_TRUE(transition(State::Paired, Event::JobClaimed, true) == State::Printing);
  TEST_ASSERT_TRUE(transition(State::Printing, Event::JobDone, true) == State::Paired);
  TEST_ASSERT_TRUE(transition(State::Printing, Event::Unauthorized, false) == State::Unpaired);
  TEST_ASSERT_TRUE(transition(State::Paired, Event::Unauthorized, false) == State::Unpaired);
  TEST_ASSERT_TRUE(transition(State::Paired, Event::WifiDown, true) == State::WifiConnecting);
  TEST_ASSERT_TRUE(transition(State::WifiConnecting, Event::WifiUp, true) == State::Paired);
  TEST_ASSERT_TRUE(transition(State::WifiConnecting, Event::PortalOpened, true) == State::WifiSetup);
  // Nonsense events don't move the state.
  TEST_ASSERT_TRUE(transition(State::Paired, Event::Approved, true) == State::Paired);
  TEST_ASSERT_TRUE(transition(State::Unpaired, Event::JobClaimed, false) == State::Unpaired);
  TEST_ASSERT_TRUE(transition(State::Paired, Event::WifiUp, true) == State::Paired);
  TEST_ASSERT_EQUAL_STRING("pairing", stateName(State::Pairing));
}

void test_pair_slip_policy() {
  PairSlipPolicy p(1);
  // First code auto-prints.
  TEST_ASSERT_TRUE(p.onNewCode(0, 600));
  p.markPrinted(false);
  TEST_ASSERT_TRUE(p.printedCodeLive(1000));
  TEST_ASSERT_FALSE(p.printedCodeLive(600000));
  // It expires; the silent renewal does NOT print.
  TEST_ASSERT_FALSE(p.onNewCode(600000, 600));
  TEST_ASSERT_FALSE(p.printedCodeLive(600001));
  TEST_ASSERT_FALSE(p.onNewCode(1200000, 600));
  // Button with plenty of life left: print the current code.
  TEST_ASSERT_TRUE(p.onButton(1200000 + 10000) == PairSlipPolicy::ButtonAction::PrintCurrent);
  p.markPrinted(true);
  TEST_ASSERT_TRUE(p.printedCodeLive(1200000 + 20000));
  TEST_ASSERT_EQUAL_UINT32(1, p.autoPrints());
  // Button with < 2 min left: get a fresh code first, and that one prints.
  TEST_ASSERT_TRUE(p.onButton(1200000 + 500000) == PairSlipPolicy::ButtonAction::PairThenPrint);
  TEST_ASSERT_TRUE(p.printPending());
  TEST_ASSERT_TRUE(p.onNewCode(1800000, 600));
  p.markPrinted(true);
  TEST_ASSERT_FALSE(p.printPending());
  // ...and the next silent renewal still doesn't print.
  TEST_ASSERT_FALSE(p.onNewCode(2400000, 600));
  // Losing the credential resets the policy.
  p.reset();
  TEST_ASSERT_TRUE(p.onNewCode(3000000, 600));
}

void test_pair_slip_policy_n() {
  PairSlipPolicy p(3);
  for (int i = 0; i < 3; i++) {
    TEST_ASSERT_TRUE(p.onNewCode(i * 600000u, 600));
    p.markPrinted(false);
  }
  TEST_ASSERT_FALSE(p.onNewCode(4 * 600000u, 600));
  PairSlipPolicy zero(0);
  TEST_ASSERT_FALSE(zero.onNewCode(0, 600));
}

void test_pair_poll() {
  // Only the server's 401 ends a pairing.
  TEST_ASSERT_TRUE(pairPollOutcome(HttpOutcome::Unauthorized, false, TokenStatus::Pending) == PairPoll::Restart);
  TEST_ASSERT_TRUE(pairPollOutcome(HttpOutcome::Ok, true, TokenStatus::Pending) == PairPoll::Wait);
  TEST_ASSERT_TRUE(pairPollOutcome(HttpOutcome::Ok, true, TokenStatus::Approved) == PairPoll::Approved);
  TEST_ASSERT_TRUE(pairPollOutcome(HttpOutcome::Ok, false, TokenStatus::Approved) == PairPoll::Retry);
  TEST_ASSERT_TRUE(pairPollOutcome(HttpOutcome::RateLimited, false, TokenStatus::Pending) == PairPoll::Retry);
  TEST_ASSERT_TRUE(pairPollOutcome(HttpOutcome::Transient, false, TokenStatus::Pending) == PairPoll::Retry);
  TEST_ASSERT_TRUE(pairPollOutcome(HttpOutcome::ClientError, false, TokenStatus::Pending) == PairPoll::Retry);
  TEST_ASSERT_TRUE(pairPollOutcome(HttpOutcome::NotFound, false, TokenStatus::Pending) == PairPoll::Retry);

  // The code's local TTL ran out (approval landed late, or the poll was held
  // back by Wi-Fi/backoff): the printed code is no longer shown as live...
  PairSlipPolicy p(1);
  TEST_ASSERT_TRUE(p.onNewCode(0, 600));
  p.markPrinted(false);
  const uint32_t late = 600000 + 30000;
  TEST_ASSERT_FALSE(p.printedCodeLive(late));
  // ...but the pairing is not abandoned: the server still says pending -> keep
  // polling in Pairing; it says approved -> paired.
  State s = State::Pairing;
  TEST_ASSERT_TRUE(pairPollOutcome(HttpOutcome::Ok, true, TokenStatus::Pending) == PairPoll::Wait);
  TEST_ASSERT_TRUE(s == State::Pairing);
  TEST_ASSERT_TRUE(pairPollOutcome(HttpOutcome::Ok, true, TokenStatus::Approved) == PairPoll::Approved);
  TEST_ASSERT_TRUE(transition(s, Event::Approved, true) == State::Paired);
  // The server's 401 restarts pairing, and that silent new code doesn't print.
  TEST_ASSERT_TRUE(pairPollOutcome(HttpOutcome::Unauthorized, false, TokenStatus::Pending) == PairPoll::Restart);
  TEST_ASSERT_TRUE(transition(s, Event::PairExpired, false) == State::Unpaired);
  TEST_ASSERT_FALSE(p.onNewCode(late, 600));
}

void test_button() {
  Button b(30, 5000);
  TEST_ASSERT_TRUE(b.update(false, 0) == Button::Ev::None);
  // Bounce shorter than debounce: ignored.
  TEST_ASSERT_TRUE(b.update(true, 100) == Button::Ev::None);
  TEST_ASSERT_TRUE(b.update(false, 110) == Button::Ev::None);
  TEST_ASSERT_TRUE(b.update(false, 200) == Button::Ev::None);
  TEST_ASSERT_FALSE(b.held());
  // Short press.
  b.update(true, 1000);
  b.update(true, 1040);
  TEST_ASSERT_TRUE(b.held());
  TEST_ASSERT_EQUAL_UINT32(240, b.heldMs(1240));
  b.update(false, 1300);
  TEST_ASSERT_TRUE(b.update(false, 1340) == Button::Ev::Short);
  TEST_ASSERT_TRUE(b.update(false, 1400) == Button::Ev::None);
  // Long press fires once while held, and the release is not a short press.
  b.update(true, 2000);
  int longs = 0;
  for (uint32_t t = 2010; t < 9000; t += 10)
    if (b.update(true, t) == Button::Ev::Long) longs++;
  TEST_ASSERT_EQUAL_INT(1, longs);
  b.update(false, 9000);
  TEST_ASSERT_TRUE(b.update(false, 9100) == Button::Ev::None);
}

void test_led() {
  LedInputs in;
  in.state = State::Paired;
  in.nowMs = 0;
  Rgb green = ledColor(in);
  TEST_ASSERT_TRUE(green.g > 0 && green.r == 0 && green.b == 0);
  in.state = State::Printing;
  Rgb white = ledColor(in);
  TEST_ASSERT_TRUE(white.r > 0 && white.g > 0 && white.b > 0);
  in.state = State::Pairing;
  in.printedCodeLive = true;
  TEST_ASSERT_TRUE(ledColor(in).b > 0);  // blue blink, on phase
  in.nowMs = 1500;
  TEST_ASSERT_TRUE(ledColor(in) == (Rgb{0, 0, 0}));  // off phase
  in.printedCodeLive = false;
  in.nowMs = 0;
  Rgb orange = ledColor(in);
  TEST_ASSERT_TRUE(orange.r > 0 && orange.b == 0);
  in.buttonHeldMs = 2000;
  TEST_ASSERT_TRUE(ledColor(in).r > 0 && ledColor(in).g == 0);
  in.buttonHeldMs = 0;
  in.state = State::WifiSetup;
  Rgb purple = ledColor(in);
  TEST_ASSERT_TRUE(purple.r > 0 && purple.b > 0 && purple.g == 0);
}

// ---------------------------------------------------------------- crt bundle

static std::vector<uint8_t> makeBundle(const std::vector<std::pair<std::string, std::string>>& items) {
  std::vector<uint8_t> out;
  out.push_back((uint8_t)((items.size() >> 8) & 0xFF));
  out.push_back((uint8_t)(items.size() & 0xFF));
  for (const auto& kv : items) {
    out.push_back((uint8_t)((kv.first.size() >> 8) & 0xFF));
    out.push_back((uint8_t)(kv.first.size() & 0xFF));
    out.push_back((uint8_t)((kv.second.size() >> 8) & 0xFF));
    out.push_back((uint8_t)(kv.second.size() & 0xFF));
    out.insert(out.end(), kv.first.begin(), kv.first.end());
    out.insert(out.end(), kv.second.begin(), kv.second.end());
  }
  return out;
}

void test_crt_bundle() {
  // Sorted strictly lexicographically, including prefix names ("AB" < "ABC").
  auto raw = makeBundle({
      {"AB", "key-ab"},
      {"ABC", "key-abc-long"},
      {"GTS-R4", "spki-gts-r4"},
      {"ZZ", "key-zz"},
  });

  CrtBundle b;
  TEST_ASSERT_TRUE(b.init(raw.data(), raw.size()));
  TEST_ASSERT_EQUAL_UINT32(4, (uint32_t)b.size());

  CrtBundleEntry e;
  TEST_ASSERT_TRUE(b.findBySubject((const uint8_t*)"AB", 2, e));
  TEST_ASSERT_EQUAL_UINT16(6, e.spkiLen);
  TEST_ASSERT_EQUAL_MEMORY("key-ab", e.spki, 6);

  TEST_ASSERT_TRUE(b.findBySubject((const uint8_t*)"ABC", 3, e));
  TEST_ASSERT_EQUAL_UINT16(12, e.spkiLen);
  TEST_ASSERT_EQUAL_MEMORY("key-abc-long", e.spki, 12);

  TEST_ASSERT_TRUE(b.findBySubject((const uint8_t*)"ZZ", 2, e));
  TEST_ASSERT_EQUAL_MEMORY("key-zz", e.spki, 6);

  // Prefix / missing subjects must not match.
  TEST_ASSERT_FALSE(b.findBySubject((const uint8_t*)"A", 1, e));
  TEST_ASSERT_FALSE(b.findBySubject((const uint8_t*)"ABCD", 4, e));
  TEST_ASSERT_FALSE(b.findBySubject((const uint8_t*)"NOPE", 4, e));

  // Cross-signed root match: exact subject + exact SPKI only.
  TEST_ASSERT_TRUE(
      b.matchesTrustedRoot((const uint8_t*)"GTS-R4", 6, (const uint8_t*)"spki-gts-r4", 11));
  TEST_ASSERT_FALSE(
      b.matchesTrustedRoot((const uint8_t*)"GTS-R4", 6, (const uint8_t*)"spki-gts-r5", 11));
  TEST_ASSERT_FALSE(
      b.matchesTrustedRoot((const uint8_t*)"GTS-R4", 6, (const uint8_t*)"spki-gts-r4!", 12));
  TEST_ASSERT_FALSE(
      b.matchesTrustedRoot((const uint8_t*)"GTS-R1", 6, (const uint8_t*)"spki-gts-r4", 11));

  // Truncated / trailing / unsorted bundles are rejected when len is given.
  TEST_ASSERT_FALSE(b.init(raw.data(), raw.size() - 1));
  TEST_ASSERT_TRUE(b.empty());
  auto extra = raw;
  extra.push_back(0x00);
  TEST_ASSERT_FALSE(b.init(extra.data(), extra.size()));
  auto unsorted = makeBundle({{"B", "k1"}, {"A", "k2"}});
  TEST_ASSERT_FALSE(b.init(unsorted.data(), unsorted.size()));
  TEST_ASSERT_FALSE(b.init(nullptr, 0));

  // Works without explicit length too (arduino_esp_crt_bundle_set signature).
  TEST_ASSERT_TRUE(b.init(raw.data(), 0));
  TEST_ASSERT_TRUE(
      b.matchesTrustedRoot((const uint8_t*)"GTS-R4", 6, (const uint8_t*)"spki-gts-r4", 11));

  // Real embedded Mozilla bundle parses cleanly and contains GTS Root R4.
  FILE* f = std::fopen("data/cert/x509_crt_bundle.bin", "rb");
  if (f) {
    std::fseek(f, 0, SEEK_END);
    long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> real((size_t)n);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)n, (uint32_t)std::fread(real.data(), 1, real.size(), f));
    std::fclose(f);
    TEST_ASSERT_TRUE(b.init(real.data(), real.size()));
    TEST_ASSERT_TRUE(b.size() >= 100);
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_url_normalises);
  RUN_TEST(test_url_rejects);
  RUN_TEST(test_url_paths);
  RUN_TEST(test_pair_body);
  RUN_TEST(test_pair_parse_ok);
  RUN_TEST(test_pair_parse_bad);
  RUN_TEST(test_user_code_format);
  RUN_TEST(test_token);
  RUN_TEST(test_token_validation);
  RUN_TEST(test_next_job);
  RUN_TEST(test_validate_job);
  RUN_TEST(test_chunks);
  RUN_TEST(test_ack_body);
  RUN_TEST(test_backoff);
  RUN_TEST(test_retry_after);
  RUN_TEST(test_classify);
  RUN_TEST(test_escpos_bytes);
  RUN_TEST(test_pacing);
  RUN_TEST(test_canvas);
  RUN_TEST(test_text);
  RUN_TEST(test_wrap);
  RUN_TEST(test_qr);
  RUN_TEST(test_wifi_qr_payload);
  RUN_TEST(test_slips);
  RUN_TEST(test_transitions);
  RUN_TEST(test_pair_slip_policy);
  RUN_TEST(test_pair_slip_policy_n);
  RUN_TEST(test_pair_poll);
  RUN_TEST(test_button);
  RUN_TEST(test_led);
  RUN_TEST(test_crt_bundle);
  return UNITY_END();
}
