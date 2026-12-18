// Settings kept in NVS (flash) under the "tcgp" namespace. Wi-Fi credentials
// are stored separately by the ESP32 Wi-Fi driver (WiFiManager saves them).
#pragma once
#include <string>

namespace tcgp {

struct Settings {
  std::string server;        // normalised base URL
  std::string token;         // tcgp_... (empty = unpaired)
  std::string tokenServer;   // the server the token belongs to
  long long printerId = 0;
  std::string printerName;
  std::string apPassword;    // setup hotspot password (generated once)
};

class Storage {
 public:
  void load(Settings& s);
  void saveServer(const std::string& server);
  void saveCredential(const std::string& token, const std::string& server, long long id, const std::string& name);
  void clearCredential();
  void saveApPassword(const std::string& pw);
  void wipe();  // factory reset of everything in our namespace
};

}  // namespace tcgp
