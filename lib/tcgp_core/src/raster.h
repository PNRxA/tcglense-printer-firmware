// 384-dot, 1-bit raster canvas plus text/QR drawing, and the slips the device
// prints for itself (Wi-Fi setup, pairing code, status). Same bit layout as a
// TCGLense job: row-major, 48 bytes/row, MSB = leftmost pixel, 1 = black.
#pragma once
#include <stdint.h>

#include <string>
#include <vector>

namespace tcgp {

class Canvas {
 public:
  static constexpr int kWidth = 384;
  static constexpr int kRowBytes = kWidth / 8;

  Canvas() = default;
  explicit Canvas(int height) { resize(height); }

  int height() const { return height_; }
  void resize(int height);  // grows/shrinks, new rows white
  const std::vector<uint8_t>& bytes() const { return bits_; }
  const uint8_t* row(int y) const { return &bits_[(size_t)y * kRowBytes]; }

  void set(int x, int y, bool black = true);
  bool get(int x, int y) const;
  void fillRect(int x, int y, int w, int h, bool black = true);

 private:
  int height_ = 0;
  std::vector<uint8_t> bits_;
};

enum class Align { Left, Center };

// Text metrics for the built-in 5x8 font at integer scale `s`
// (glyph advance = 6*s, line height = 10*s).
int textWidth(const std::string& s, int scale);
int lineHeight(int scale);
int maxCharsPerLine(int scale, int margin = 8);
// Word-wrap to at most `cols` characters per line; words longer than a line
// (URLs) are hard-broken. Non-ASCII bytes render as '?'.
std::vector<std::string> wrapText(const std::string& s, size_t cols);

// Draw one line of text with its top-left at (x, y). Returns the width drawn.
int drawText(Canvas& c, int x, int y, const std::string& s, int scale);

// QR geometry chosen for `text`: the largest module size <= maxModule that
// fits the 384-dot width including the 4-module quiet zone. size == 0 means
// the text could not be encoded (too long).
struct QrPlan {
  int version = 0;
  int size = 0;    // modules per side
  int module = 0;  // dots per module
  int dots = 0;    // size * module (without quiet zone)
};
QrPlan planQr(const std::string& text, int maxModule);
// Draws the QR centred horizontally with its top edge (excluding quiet zone)
// at y. Returns the QrPlan used (size 0 = nothing drawn).
QrPlan drawQr(Canvas& c, int y, const std::string& text, int maxModule);

// Builds a slip top to bottom, growing the canvas as it goes.
class SlipBuilder {
 public:
  explicit SlipBuilder(int margin = 8) : margin_(margin) {}
  SlipBuilder& text(const std::string& s, int scale = 2, Align align = Align::Left);
  SlipBuilder& wrapped(const std::string& s, int scale = 2, Align align = Align::Left);
  SlipBuilder& qr(const std::string& payload, int maxModule = 6);
  SlipBuilder& gap(int dots);
  SlipBuilder& rule(int thickness = 2);
  SlipBuilder& keyValue(const std::string& key, const std::string& value, int scale = 2);
  int y() const { return y_; }
  bool ok() const { return ok_; }  // false if a QR could not be encoded
  Canvas finish(int bottomMargin = 8);

 private:
  void ensure(int rows);
  Canvas canvas_;
  int y_ = 0;
  int margin_;
  bool ok_ = true;
};

// ---- the device's own slips ------------------------------------------------

// "WIFI:T:WPA;S:<ssid>;P:<pass>;;" with \ ; , : " escaped (open network when
// pass is empty: "WIFI:T:nopass;S:<ssid>;;").
std::string wifiQrPayload(const std::string& ssid, const std::string& pass);

Canvas wifiSetupSlip(const std::string& apSsid, const std::string& apPassword, const std::string& portalIp,
                     const std::string& defaultServer);

Canvas pairingSlip(const std::string& userCode, const std::string& verificationUrl, const std::string& serverUrl,
                   uint32_t expiresInSec);

struct StatusInfo {
  std::string firmware;
  std::string printerName;
  long long printerId = 0;
  std::string server;
  std::string ssid;
  int rssi = 0;
  std::string ip;
  uint32_t uptimeSec = 0;
  uint32_t freeHeap = 0;
  uint32_t largestBlock = 0;
  uint32_t jobsPrinted = 0;
  uint32_t jobsFailed = 0;
  std::string lastJob;  // e.g. "#7 printed"
  uint32_t baud = 9600;
};
Canvas statusSlip(const StatusInfo& s);

Canvas messageSlip(const std::string& title, const std::string& body);

}  // namespace tcgp
