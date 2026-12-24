// Custom X.509 certificate bundle verifier for arduino-esp32 2.0.x (ESP-IDF 4.4).
//
// Stock arduino-esp32's esp_crt_bundle.c only checks whether the top
// certificate's issuer is in the bundle, and immediately aborts the handshake
// if not. That breaks any server serving a cross-signed chain whose legacy
// cross-signer has been retired from Mozilla's CA store (for example,
// Cloudflare / Google Trust Services WE1 -> GTS Root R4 cross-signed by
// GlobalSign Root CA R1, even though GTS Root R4 itself is in the bundle).
//
// We wrap arduino_esp_crt_bundle_{set,attach,detach} via -Wl,--wrap=... and:
//   1. Use length-safe binary search (tcgp::CrtBundle) matching gen_crt_bundle.py.
//   2. Check crt->issuer_raw against the bundle and verify the signature (standard).
//   3. If that fails on a CA certificate above the leaf (depth > 0, ca_istrue),
//      accept it as a trust anchor when its (subject_raw, pk_raw) matches a
//      trusted root in the bundle byte-for-byte. mbedTLS already verifies
//      depth - 1's signature against crt->pk, so this is cryptographically
//      equivalent to trusting that root directly.
#include <esp32-hal-log.h>
#include <esp_err.h>
#include <mbedtls/md.h>
#include <mbedtls/pk.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

#include "crt_bundle.h"

extern const uint8_t x509_crt_bundle_start[] asm("_binary_data_cert_x509_crt_bundle_bin_start");
extern const uint8_t x509_crt_bundle_end[] asm("_binary_data_cert_x509_crt_bundle_bin_end");

namespace {

tcgp::CrtBundle g_bundle;
mbedtls_x509_crt g_dummyCrt;

int checkSignature(const mbedtls_x509_crt* child, const uint8_t* spki, size_t spkiLen) {
  mbedtls_pk_context pk;
  mbedtls_pk_init(&pk);

  int ret = mbedtls_pk_parse_public_key(&pk, spki, spkiLen);
  if (ret != 0) {
    log_e("PK parse failed with error -0x%x", -ret);
    mbedtls_pk_free(&pk);
    return ret;
  }

  if (!mbedtls_pk_can_do(&pk, child->sig_pk)) {
    log_e("CA key algorithm mismatch");
    mbedtls_pk_free(&pk);
    return -1;
  }

  const mbedtls_md_info_t* mdInfo = mbedtls_md_info_from_type(child->sig_md);
  if (mdInfo == nullptr) {
    log_e("Unknown signature digest %d", (int)child->sig_md);
    mbedtls_pk_free(&pk);
    return -1;
  }

  unsigned char hash[MBEDTLS_MD_MAX_SIZE];
  ret = mbedtls_md(mdInfo, child->tbs.p, child->tbs.len, hash);
  if (ret != 0) {
    log_e("Digest computation failed with error -0x%x", -ret);
    mbedtls_pk_free(&pk);
    return ret;
  }

  ret = mbedtls_pk_verify_ext(child->sig_pk, child->sig_opts, &pk, child->sig_md, hash,
                              mbedtls_md_get_size(mdInfo), child->sig.p, child->sig.len);
  if (ret != 0) {
    log_e("PK verify failed with error -0x%x", -ret);
  }

  mbedtls_pk_free(&pk);
  return ret;
}

int verifyCallback(void*, mbedtls_x509_crt* crt, int depth, uint32_t* flags) {
  // Ignore weak-hash flag on a cert anchored by our bundle, matching ESP-IDF.
  uint32_t filtered = *flags & ~(MBEDTLS_X509_BADCERT_BAD_MD);
  if (filtered != MBEDTLS_X509_BADCERT_NOT_TRUSTED) {
    return 0;
  }

  if (g_bundle.empty()) {
    log_e("No certificates in bundle");
    return MBEDTLS_ERR_X509_FATAL_ERROR;
  }

  // 1. Standard path: certificate issued directly by a root in the bundle.
  tcgp::CrtBundleEntry issuer;
  if (g_bundle.findBySubject(crt->issuer_raw.p, crt->issuer_raw.len, issuer)) {
    if (checkSignature(crt, issuer.spki, issuer.spkiLen) == 0) {
      log_d("Certificate validated against bundle issuer (depth %d)", depth);
      *flags = 0;
      return 0;
    }
  }

  // 2. Cross-signed root path: the server sent a CA certificate whose
  //    (subject, SubjectPublicKeyInfo) matches a trusted root in our bundle,
  //    even though its own issuer (a legacy cross-signer) is not in the bundle.
  if (depth > 0 && crt->ca_istrue &&
      g_bundle.matchesTrustedRoot(crt->subject_raw.p, crt->subject_raw.len, crt->pk_raw.p, crt->pk_raw.len)) {
    log_d("Certificate validated as cross-signed trusted root (depth %d)", depth);
    *flags = 0;
    return 0;
  }

  log_e("Failed to verify certificate (depth %d)", depth);
  return MBEDTLS_ERR_X509_FATAL_ERROR;
}

}  // namespace

extern "C" {

void __wrap_arduino_esp_crt_bundle_set(const uint8_t* x509_bundle) {
  if (x509_bundle == nullptr) {
    g_bundle.clear();
    return;
  }
  size_t len = (x509_bundle == x509_crt_bundle_start)
                   ? static_cast<size_t>(x509_crt_bundle_end - x509_crt_bundle_start)
                   : 0;
  if (!g_bundle.init(x509_bundle, len)) {
    log_e("Failed to index certificate bundle");
  }
}

esp_err_t __wrap_arduino_esp_crt_bundle_attach(void* conf) {
  if (g_bundle.empty()) {
    log_e("Failed to attach bundle: empty");
    return ESP_ERR_INVALID_STATE;
  }
  if (conf != nullptr) {
    auto* sslConf = static_cast<mbedtls_ssl_config*>(conf);
    mbedtls_x509_crt_init(&g_dummyCrt);
    mbedtls_ssl_conf_ca_chain(sslConf, &g_dummyCrt, nullptr);
    mbedtls_ssl_conf_verify(sslConf, verifyCallback, nullptr);
  }
  return ESP_OK;
}

void __wrap_arduino_esp_crt_bundle_detach(mbedtls_ssl_config* conf) {
  g_bundle.clear();
  if (conf != nullptr) {
    mbedtls_ssl_conf_verify(conf, nullptr, nullptr);
  }
}

}  // extern "C"
