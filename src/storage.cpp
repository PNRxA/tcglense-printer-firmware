#include "storage.h"

#include <Preferences.h>

namespace tcgp {

namespace {
const char* kNs = "tcgp";

std::string getStr(Preferences& p, const char* key) {
  String v = p.getString(key, "");
  return std::string(v.c_str());
}
}  // namespace

void Storage::load(Settings& s) {
  Preferences p;
  if (!p.begin(kNs, true)) return;  // namespace doesn't exist yet: defaults
  s.server = getStr(p, "server");
  s.token = getStr(p, "token");
  s.tokenServer = getStr(p, "tokserver");
  s.printerId = p.getLong64("pid", 0);
  s.printerName = getStr(p, "pname");
  s.apPassword = getStr(p, "appass");
  p.end();
}

void Storage::saveServer(const std::string& server) {
  Preferences p;
  if (!p.begin(kNs, false)) return;
  p.putString("server", server.c_str());
  p.end();
}

void Storage::saveCredential(const std::string& token, const std::string& server, long long id,
                             const std::string& name) {
  Preferences p;
  if (!p.begin(kNs, false)) return;
  p.putString("token", token.c_str());
  p.putString("tokserver", server.c_str());
  p.putLong64("pid", id);
  p.putString("pname", name.c_str());
  p.end();
}

void Storage::clearCredential() {
  Preferences p;
  if (!p.begin(kNs, false)) return;
  p.remove("token");
  p.remove("tokserver");
  p.remove("pid");
  p.remove("pname");
  p.end();
}

void Storage::saveApPassword(const std::string& pw) {
  Preferences p;
  if (!p.begin(kNs, false)) return;
  p.putString("appass", pw.c_str());
  p.end();
}

void Storage::wipe() {
  Preferences p;
  if (!p.begin(kNs, false)) return;
  p.clear();
  p.end();
}

}  // namespace tcgp
