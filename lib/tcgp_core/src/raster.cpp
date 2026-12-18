#include "raster.h"

#include <cstring>

#include "font5x8.h"
#include "qrcodegen.h"

namespace tcgp {

// ---- Canvas -----------------------------------------------------------------

void Canvas::resize(int height) {
  if (height < 0) height = 0;
  height_ = height;
  bits_.resize((size_t)height * kRowBytes, 0);
}

void Canvas::set(int x, int y, bool black) {
  if (x < 0 || y < 0 || x >= kWidth || y >= height_) return;
  uint8_t& b = bits_[(size_t)y * kRowBytes + (size_t)(x >> 3)];
  uint8_t m = (uint8_t)(0x80 >> (x & 7));
  if (black)
    b |= m;
  else
    b &= (uint8_t)~m;
}

bool Canvas::get(int x, int y) const {
  if (x < 0 || y < 0 || x >= kWidth || y >= height_) return false;
  return bits_[(size_t)y * kRowBytes + (size_t)(x >> 3)] & (0x80 >> (x & 7));
}

void Canvas::fillRect(int x, int y, int w, int h, bool black) {
  for (int yy = y; yy < y + h; yy++)
    for (int xx = x; xx < x + w; xx++) set(xx, yy, black);
}

// ---- text -------------------------------------------------------------------

int textWidth(const std::string& s, int scale) {
  if (s.empty()) return 0;
  return (int)s.size() * (kFontW + 1) * scale - scale;
}

int lineHeight(int scale) { return (kFontH + 2) * scale; }

int maxCharsPerLine(int scale, int margin) {
  return (Canvas::kWidth - 2 * margin + scale) / ((kFontW + 1) * scale);
}

std::vector<std::string> wrapText(const std::string& s, size_t cols) {
  std::vector<std::string> lines;
  if (cols == 0) return lines;
  std::string line;
  size_t i = 0;
  while (i <= s.size()) {
    // Next word (split on spaces; '\n' forces a break).
    size_t j = i;
    while (j < s.size() && s[j] != ' ' && s[j] != '\n') j++;
    std::string word = s.substr(i, j - i);
    while (word.size() > cols) {  // hard-break an over-long word
      if (!line.empty()) {
        lines.push_back(line);
        line.clear();
      }
      lines.push_back(word.substr(0, cols));
      word = word.substr(cols);
    }
    if (!word.empty()) {
      if (line.empty())
        line = word;
      else if (line.size() + 1 + word.size() <= cols)
        line += " " + word;
      else {
        lines.push_back(line);
        line = word;
      }
    }
    if (j < s.size() && s[j] == '\n') {
      lines.push_back(line);
      line.clear();
    }
    i = j + 1;
  }
  if (!line.empty()) lines.push_back(line);
  return lines;
}

int drawText(Canvas& c, int x, int y, const std::string& s, int scale) {
  int cx = x;
  for (unsigned char ch : s) {
    if (ch < (unsigned char)kFontFirst || ch > (unsigned char)kFontLast) ch = '?';
    const uint8_t* g = kFont5x8[ch - kFontFirst];
    for (int row = 0; row < kFontH; row++)
      for (int col = 0; col < kFontW; col++)
        if (g[row] & (0x10 >> col)) c.fillRect(cx + col * scale, y + row * scale, scale, scale);
    cx += (kFontW + 1) * scale;
  }
  return textWidth(s, scale);
}

// ---- QR ---------------------------------------------------------------------

namespace {
constexpr int kQrMaxVersion = 15;  // 77x77 modules, ~410 bytes at ECC M
constexpr int kQrQuiet = 4;

bool encodeQr(const std::string& text, uint8_t* qr, uint8_t* tmp) {
  if (text.empty() || text.size() > 600) return false;
  return qrcodegen_encodeText(text.c_str(), tmp, qr, qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN, kQrMaxVersion,
                              qrcodegen_Mask_AUTO, true);
}
}  // namespace

QrPlan planQr(const std::string& text, int maxModule) {
  QrPlan p;
  std::vector<uint8_t> qr(qrcodegen_BUFFER_LEN_FOR_VERSION(kQrMaxVersion));
  std::vector<uint8_t> tmp(qrcodegen_BUFFER_LEN_FOR_VERSION(kQrMaxVersion));
  if (!encodeQr(text, qr.data(), tmp.data())) return p;
  int size = qrcodegen_getSize(qr.data());
  int module = maxModule;
  while (module > 1 && (size + 2 * kQrQuiet) * module > Canvas::kWidth) module--;
  if ((size + 2 * kQrQuiet) * module > Canvas::kWidth) return p;
  p.size = size;
  p.version = (size - 17) / 4;
  p.module = module;
  p.dots = size * module;
  return p;
}

QrPlan drawQr(Canvas& c, int y, const std::string& text, int maxModule) {
  QrPlan p;
  std::vector<uint8_t> qr(qrcodegen_BUFFER_LEN_FOR_VERSION(kQrMaxVersion));
  std::vector<uint8_t> tmp(qrcodegen_BUFFER_LEN_FOR_VERSION(kQrMaxVersion));
  if (!encodeQr(text, qr.data(), tmp.data())) return p;
  p = planQr(text, maxModule);
  if (p.size == 0) return p;
  int x0 = (Canvas::kWidth - p.dots) / 2;
  for (int my = 0; my < p.size; my++)
    for (int mx = 0; mx < p.size; mx++)
      if (qrcodegen_getModule(qr.data(), mx, my)) c.fillRect(x0 + mx * p.module, y + my * p.module, p.module, p.module);
  return p;
}

// ---- SlipBuilder ------------------------------------------------------------

void SlipBuilder::ensure(int rows) {
  if (y_ + rows > canvas_.height()) canvas_.resize(y_ + rows);
}

SlipBuilder& SlipBuilder::text(const std::string& s, int scale, Align align) {
  int lh = lineHeight(scale);
  ensure(lh);
  int w = textWidth(s, scale);
  int x = align == Align::Center ? (Canvas::kWidth - w) / 2 : margin_;
  if (x < 0) x = 0;
  drawText(canvas_, x, y_ + scale, s, scale);
  y_ += lh;
  return *this;
}

SlipBuilder& SlipBuilder::wrapped(const std::string& s, int scale, Align align) {
  for (const auto& line : wrapText(s, (size_t)maxCharsPerLine(scale, margin_))) text(line, scale, align);
  return *this;
}

SlipBuilder& SlipBuilder::qr(const std::string& payload, int maxModule) {
  QrPlan p = planQr(payload, maxModule);
  if (p.size == 0) {
    ok_ = false;
    return wrapped("(QR code unavailable)", 2, Align::Center);
  }
  int quiet = kQrQuiet * p.module;
  ensure(p.dots + 2 * quiet);
  drawQr(canvas_, y_ + quiet, payload, maxModule);
  y_ += p.dots + 2 * quiet;
  return *this;
}

SlipBuilder& SlipBuilder::gap(int dots) {
  ensure(dots);
  y_ += dots;
  return *this;
}

SlipBuilder& SlipBuilder::rule(int thickness) {
  ensure(thickness + 8);
  canvas_.fillRect(margin_, y_ + 4, Canvas::kWidth - 2 * margin_, thickness);
  y_ += thickness + 8;
  return *this;
}

SlipBuilder& SlipBuilder::keyValue(const std::string& key, const std::string& value, int scale) {
  return wrapped(key + ": " + value, scale);
}

Canvas SlipBuilder::finish(int bottomMargin) {
  gap(bottomMargin);
  Canvas out = canvas_;
  out.resize(y_);
  return out;
}

// ---- slips ------------------------------------------------------------------

std::string wifiQrPayload(const std::string& ssid, const std::string& pass) {
  auto esc = [](const std::string& s) {
    std::string o;
    for (char c : s) {
      if (c == '\\' || c == ';' || c == ',' || c == ':' || c == '"') o.push_back('\\');
      o.push_back(c);
    }
    return o;
  };
  if (pass.empty()) return "WIFI:T:nopass;S:" + esc(ssid) + ";;";
  return "WIFI:T:WPA;S:" + esc(ssid) + ";P:" + esc(pass) + ";;";
}

Canvas wifiSetupSlip(const std::string& apSsid, const std::string& apPassword, const std::string& portalIp,
                     const std::string& defaultServer) {
  SlipBuilder b;
  b.gap(8)
      .text("TCGLense printer", 3, Align::Center)
      .text("Wi-Fi setup", 2, Align::Center)
      .rule()
      .wrapped("1. Scan to join the printer's own Wi-Fi:", 2)
      .qr(wifiQrPayload(apSsid, apPassword), 5)
      .keyValue("Network", apSsid)
      .keyValue("Password", apPassword)
      .gap(8)
      .wrapped("2. A setup page opens. If not, browse to http://" + portalIp, 2)
      .gap(8)
      .wrapped("3. Pick your 2.4 GHz Wi-Fi, enter its password, check the TCGLense server URL, then Save.", 2)
      .gap(8)
      .wrapped("Server default: " + defaultServer, 2)
      .rule()
      .wrapped("Button: press = print this again. Hold 5 s = factory reset.", 2);
  return b.finish(16);
}

Canvas pairingSlip(const std::string& userCode, const std::string& verificationUrl, const std::string& serverUrl,
                   uint32_t expiresInSec) {
  SlipBuilder b;
  uint32_t mins = (expiresInSec + 59) / 60;
  b.gap(8)
      .text("TCGLense printer", 3, Align::Center)
      .text("Pair this printer", 2, Align::Center)
      .rule()
      .gap(8)
      .text(userCode, 5, Align::Center)
      .gap(8)
      .qr(verificationUrl, 6)
      .wrapped("Scan the code, or open " + serverUrl + "/printers and enter the code above.", 2)
      .gap(8)
      .wrapped("It expires in " + std::to_string(mins) + " minutes. Expired? Press the button for a new code.", 2)
      .rule();
  return b.finish(16);
}

Canvas statusSlip(const StatusInfo& s) {
  SlipBuilder b;
  b.gap(8).text("TCGLense printer", 3, Align::Center).text("Status", 2, Align::Center).rule();
  b.keyValue("Name", s.printerName.empty() ? "(unnamed)" : s.printerName);
  b.keyValue("Printer id", std::to_string(s.printerId));
  b.keyValue("Server", s.server);
  b.keyValue("Wi-Fi", s.ssid + " (" + std::to_string(s.rssi) + " dBm)");
  b.keyValue("IP", s.ip);
  b.keyValue("Firmware", s.firmware);
  b.keyValue("UART", std::to_string(s.baud) + " baud");
  uint32_t h = s.uptimeSec / 3600, m = (s.uptimeSec / 60) % 60;
  b.keyValue("Uptime", std::to_string(h) + "h " + std::to_string(m) + "m");
  b.keyValue("Heap", std::to_string(s.freeHeap / 1024) + " kB free, " + std::to_string(s.largestBlock / 1024) +
                         " kB largest");
  b.keyValue("Jobs", std::to_string(s.jobsPrinted) + " printed, " + std::to_string(s.jobsFailed) + " failed");
  if (!s.lastJob.empty()) b.keyValue("Last job", s.lastJob);
  b.rule().wrapped("Hold the button 5 s to factory-reset (forgets Wi-Fi, server and pairing).", 2);
  return b.finish(16);
}

Canvas messageSlip(const std::string& title, const std::string& body) {
  SlipBuilder b;
  b.gap(8).text("TCGLense printer", 3, Align::Center).wrapped(title, 2, Align::Center).rule().wrapped(body, 2);
  return b.finish(16);
}

}  // namespace tcgp
