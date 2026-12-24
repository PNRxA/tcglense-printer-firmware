#include "crt_bundle.h"

#include <cstring>

namespace tcgp {

namespace {

constexpr size_t kBundleHeaderBytes = 2;
constexpr size_t kEntryHeaderBytes = 4;

uint16_t readU16Be(const uint8_t* p) {
  return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

int cmpBytes(const uint8_t* a, size_t aLen, const uint8_t* b, size_t bLen) {
  size_t n = aLen < bLen ? aLen : bLen;
  int c = n > 0 ? std::memcmp(a, b, n) : 0;
  if (c != 0) return c;
  if (aLen < bLen) return -1;
  if (aLen > bLen) return 1;
  return 0;
}

CrtBundleEntry decodeEntry(const uint8_t* p) {
  CrtBundleEntry e;
  e.subjectLen = readU16Be(p);
  e.spkiLen = readU16Be(p + 2);
  e.subject = p + kEntryHeaderBytes;
  e.spki = e.subject + e.subjectLen;
  return e;
}

}  // namespace

void CrtBundle::clear() { entries_.clear(); }

bool CrtBundle::init(const uint8_t* data, size_t len) {
  entries_.clear();
  if (data == nullptr) return false;
  if (len > 0 && len < kBundleHeaderBytes) return false;

  const uint16_t count = readU16Be(data);
  if (count == 0) return false;

  std::vector<const uint8_t*> parsed;
  parsed.reserve(count);

  size_t pos = kBundleHeaderBytes;
  const uint8_t* prevSubject = nullptr;
  size_t prevSubjectLen = 0;

  for (uint16_t i = 0; i < count; i++) {
    if (len > 0 && (pos > len || len - pos < kEntryHeaderBytes)) return false;
    const uint8_t* entry = data + pos;
    const uint16_t subjectLen = readU16Be(entry);
    const uint16_t spkiLen = readU16Be(entry + 2);
    if (subjectLen == 0 || spkiLen == 0) return false;

    const size_t entryBytes = kEntryHeaderBytes + static_cast<size_t>(subjectLen) + static_cast<size_t>(spkiLen);
    if (len > 0 && (pos > len || len - pos < entryBytes)) return false;

    const uint8_t* subject = entry + kEntryHeaderBytes;
    if (prevSubject != nullptr && cmpBytes(prevSubject, prevSubjectLen, subject, subjectLen) >= 0) {
      return false;  // not strictly sorted -> binary search would be unreliable
    }
    prevSubject = subject;
    prevSubjectLen = subjectLen;

    parsed.push_back(entry);
    pos += entryBytes;
  }

  if (len > 0 && pos != len) return false;

  entries_.swap(parsed);
  return true;
}

bool CrtBundle::findBySubject(const uint8_t* subject, size_t subjectLen, CrtBundleEntry& out) const {
  if (subject == nullptr || subjectLen == 0 || entries_.empty()) return false;

  size_t lo = 0;
  size_t hi = entries_.size();
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    CrtBundleEntry e = decodeEntry(entries_[mid]);
    int c = cmpBytes(subject, subjectLen, e.subject, e.subjectLen);
    if (c == 0) {
      out = e;
      return true;
    }
    if (c < 0) {
      hi = mid;
    } else {
      lo = mid + 1;
    }
  }
  return false;
}

bool CrtBundle::matchesTrustedRoot(const uint8_t* subject, size_t subjectLen, const uint8_t* spki,
                                   size_t spkiLen) const {
  if (spki == nullptr || spkiLen == 0) return false;
  CrtBundleEntry e;
  if (!findBySubject(subject, subjectLen, e)) return false;
  return e.spkiLen == spkiLen && std::memcmp(e.spki, spki, spkiLen) == 0;
}

}  // namespace tcgp
