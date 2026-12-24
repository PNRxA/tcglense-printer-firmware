// Binary X.509 root certificate bundle lookup (ESP-IDF 4.4 / arduino-esp32 2.0
// format produced by scripts/gen_crt_bundle.py).
//
// Format:
//   u16be  number of certificates
//   per certificate, sorted lexicographically by subject Name DER bytes:
//     u16be  subject Name length
//     u16be  SubjectPublicKeyInfo length
//     subject Name (DER)
//     SubjectPublicKeyInfo (DER)
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace tcgp {

struct CrtBundleEntry {
  const uint8_t* subject = nullptr;
  uint16_t subjectLen = 0;
  const uint8_t* spki = nullptr;
  uint16_t spkiLen = 0;
};

class CrtBundle {
 public:
  // Index a bundle in flash/RAM. When len > 0, validates that every header and
  // entry stays within [data, data + len) and that entries are sorted.
  bool init(const uint8_t* data, size_t len = 0);
  void clear();

  bool empty() const { return entries_.empty(); }
  size_t size() const { return entries_.size(); }

  // Exact binary search by DER-encoded subject Name.
  bool findBySubject(const uint8_t* subject, size_t subjectLen, CrtBundleEntry& out) const;

  // True iff (subject, spki) matches a trusted root entry byte-for-byte.
  // Used to recognise a trusted root sent in a cross-signed chain (e.g. GTS
  // Root R4 cross-signed by a retired root no longer in the bundle).
  bool matchesTrustedRoot(const uint8_t* subject, size_t subjectLen, const uint8_t* spki, size_t spkiLen) const;

 private:
  std::vector<const uint8_t*> entries_;
};

}  // namespace tcgp
