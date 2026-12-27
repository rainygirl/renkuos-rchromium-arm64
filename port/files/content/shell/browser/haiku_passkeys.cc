// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "content/shell/browser/haiku_passkeys.h"

#include <stdint.h>

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "base/check_op.h"
#include "base/containers/span.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "content/public/browser/browser_context.h"
#include "content/shell/browser/shell_browser_context.h"
#include "content/shell/browser/shell_content_browser_client.h"
#include "crypto/hash.h"
#include "crypto/keypair.h"
#include "crypto/random.h"
#include "crypto/secure_util.h"
#include "crypto/sign.h"
#include "device/fido/attestation_object.h"
#include "device/fido/attestation_statement.h"
#include "device/fido/attested_credential_data.h"
#include "device/fido/authenticator_data.h"
#include "device/fido/authenticator_get_assertion_response.h"
#include "device/fido/authenticator_make_credential_response.h"
#include "device/fido/authenticator_supported_options.h"
#include "device/fido/ctap_get_assertion_request.h"
#include "device/fido/ctap_make_credential_request.h"
#include "device/fido/discoverable_credential_metadata.h"
#include "device/fido/fido_authenticator.h"
#include "device/fido/fido_discovery_base.h"
#include "device/fido/public/fido_constants.h"
#include "device/fido/public/fido_transport_protocol.h"
#include "device/fido/public/public_key_credential_descriptor.h"
#include "device/fido/public/fido_types.h"
#include "device/fido/public/public_key_credential_user_entity.h"
#include "device/fido/public_key.h"
#include "third_party/boringssl/src/include/openssl/aead.h"
#include "third_party/boringssl/src/include/openssl/evp.h"
#include "third_party/boringssl/src/include/openssl/hkdf.h"
#include "third_party/boringssl/src/include/openssl/mem.h"
#include "ui/ozone/platform/haiku/haiku_passkeys_bridge.h"

namespace content {

namespace {

using device::GetAssertionStatus;
using device::MakeCredentialStatus;

constexpr char kAuthenticatorId[] = "RChromiumPasskeys";

// ---- What is in the keyring (ui::kHaikuPasskeyKeyring)
//
// Every record is text: a magic line, then "name=hex" lines. The shim's
// Passkeys window reads the same records (haiku_shim.cc, RecordField()) for
// the site and account names, which are never encrypted.
//
// Format 1 (R Chromium -41/-32), still read:
//   "pin"                 rchromium-passkey-pin 1: salt, iterations, hash --
//                         PBKDF2-HMAC-SHA256 of the PIN.
//   "passkey-<cred hex>"  rchromium-passkey 1: ... key=<PKCS#8, in the clear>
// Format 2, written:
//   "pin-<kek id hex>"    rchromium-passkey-pin 2: kek (id), gen, kdf, salt,
//                         n, r, p, verifier; prevkek and prev after a PIN
//                         change (below).
//   "passkey-<cred hex>-<kek id hex>"
//                         rchromium-passkey 2: rp, rpname, user, name,
//                         display, cred, created, kek, wrapped -- the PKCS#8
//                         private key sealed with AES-256-GCM.
//
// The keys, from a PIN and its record:
//   S        = scrypt(PIN, salt, N=2^15, r=8, p=1), 32 bytes
//   verifier = HKDF-SHA256(S, salt=kek id, info=kVerifierInfo), stored
//   KEK      = HKDF-SHA256(S, salt=kek id, info=kKekInfo), never stored
// One slow derivation gives both; HKDF with different labels keeps the
// stored verifier from saying anything about the KEK beyond the PIN itself.
// scrypt rather than PBKDF2 because the records can be copied and attacked
// offline, and its 32 MB per guess costs a GPU far more than PBKDF2 does.
//
// A wrapped key is nonce (12 bytes) || ciphertext || tag, its associated
// data the format, the kek id, the rp id, the credential id and the user id,
// each length-prefixed: a record cannot be moved to another site, credential
// or account, or put under another PIN record, without failing to open.
//
// The PIN record with the highest gen is the current one; each change of the
// PIN writes a new record (new kek id, salt and KEK) and keeps the previous
// KEK in it, sealed with the new one ("prev"), so that passkeys a crash left
// under the previous KEK still open with the new PIN and are moved over the
// next time the PIN is entered. Records are always written before the ones
// they replace are removed: a crash at any point leaves every passkey
// readable with the PIN the user last chose.
constexpr char kPinV1Identifier[] = "pin";
constexpr char kPinPrefix[] = "pin-";
constexpr char kPasskeyPrefix[] = "passkey-";
constexpr char kPasskeyMagicV1[] = "rchromium-passkey 1";
constexpr char kPasskeyMagicV2[] = "rchromium-passkey 2";
constexpr char kPinMagicV1[] = "rchromium-passkey-pin 1";
constexpr char kPinMagicV2[] = "rchromium-passkey-pin 2";
constexpr char kVerifierInfo[] = "R Chromium passkeys 2: PIN verifier";
constexpr char kKekInfo[] = "R Chromium passkeys 2: key-encryption key";
constexpr char kPrevKekAd[] = "R Chromium passkeys 2: previous key";

constexpr int kMinPinLength = 4;
// Wrong PINs in a row before the PIN locks, and for how long it locks. Once
// locked, each further wrong PIN locks it again.
constexpr int kPinTries = 5;
constexpr base::TimeDelta kPinLockTime = base::Minutes(5);
constexpr size_t kPinHashLength = 32;
constexpr size_t kSaltLength = 16;
constexpr size_t kKekIdLength = 8;
constexpr size_t kKeyLength = 32;
constexpr size_t kNonceLength = 12;
constexpr uint64_t kScryptN = 1 << 15;
constexpr uint64_t kScryptR = 8;
constexpr uint64_t kScryptP = 1;
// Twice what N=2^15, r=8 needs; records asking for more are refused.
constexpr size_t kScryptMaxMemory = 64 * 1024 * 1024;
// The wrong-PIN count lives in the profile, not in the KeyStore: it changes
// on every wrong PIN, and each KeyStore write would be one more "remove a
// key" permission for keystore_server to ask about.
constexpr base::FilePath::CharType kLockFileName[] =
    FILE_PATH_LITERAL("Passkey PIN lock");

constexpr size_t kCredentialIdLength = 32;
// No attestation is given, so no AAGUID either.
constexpr std::array<uint8_t, device::kAaguidLength> kAaguid = {};
constexpr int32_t kEs256 =
    static_cast<int32_t>(device::CoseAlgorithmIdentifier::kEs256);
constexpr int32_t kAlgorithms[] = {kEs256};

void Wipe(std::vector<uint8_t>& bytes) {
  if (!bytes.empty()) {
    OPENSSL_cleanse(bytes.data(), bytes.size());
  }
  bytes.clear();
}

void Wipe(std::string& text) {
  if (!text.empty()) {
    OPENSSL_cleanse(text.data(), text.size());
  }
  text.clear();
}

// Bytes that are wiped when they go: private keys and the keys that seal
// them.
class Secret {
 public:
  Secret() = default;
  explicit Secret(size_t size) : bytes_(size) {}
  explicit Secret(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {}
  Secret(Secret&& other) : bytes_(std::move(other.bytes_)) {
    other.bytes_.clear();
  }
  Secret& operator=(Secret&& other) {
    if (this != &other) {
      Wipe(bytes_);
      bytes_ = std::move(other.bytes_);
      other.bytes_.clear();
    }
    return *this;
  }
  Secret(const Secret&) = delete;
  Secret& operator=(const Secret&) = delete;
  ~Secret() { Wipe(bytes_); }

  bool empty() const { return bytes_.empty(); }
  size_t size() const { return bytes_.size(); }
  uint8_t* data() { return bytes_.data(); }
  const uint8_t* data() const { return bytes_.data(); }
  base::span<const uint8_t> span() const { return bytes_; }

 private:
  std::vector<uint8_t> bytes_;
};

// ---- Records

struct Passkey {
  Passkey() = default;
  Passkey(const Passkey&) = default;
  Passkey& operator=(const Passkey&) = default;
  ~Passkey() { Wipe(private_key); }

  int format = 2;
  std::string identifier;  // as read from, or to be written to, the keyring
  std::string rp_id;
  std::string rp_name;
  std::vector<uint8_t> user_id;
  std::string user_name;
  std::string display_name;
  std::vector<uint8_t> credential_id;
  int64_t created = 0;
  // Format 1: the PKCS#8 PrivateKeyInfo, in the clear (wiped from snapshots
  // that go to the UI thread). Format 2 records only carry it once opened.
  std::vector<uint8_t> private_key;
  // Format 2: the PIN record's kek id, and the sealed private key.
  std::vector<uint8_t> kek_id;
  std::vector<uint8_t> wrapped;

  std::string Label() const {
    if (!user_name.empty()) {
      return display_name.empty() || display_name == user_name
                 ? user_name
                 : display_name + " (" + user_name + ")";
    }
    return display_name.empty() ? std::string("?") : display_name;
  }
};

std::string PasskeyIdentifier(const std::vector<uint8_t>& credential_id,
                              const std::vector<uint8_t>& kek_id) {
  return kPasskeyPrefix + base::HexEncode(credential_id) + "-" +
         base::HexEncode(kek_id);
}

struct PinRecord {
  int format = 2;
  std::string identifier;
  std::vector<uint8_t> salt;
  // Format 1.
  uint32_t iterations = 0;
  std::vector<uint8_t> hash;
  // Format 2.
  std::vector<uint8_t> kek_id;
  uint64_t generation = 0;
  uint64_t n = kScryptN;
  uint64_t r = kScryptR;
  uint64_t p = kScryptP;
  std::vector<uint8_t> verifier;
  // After a PIN change: the previous record's kek id and KEK, sealed with
  // this record's KEK.
  std::vector<uint8_t> prev_kek_id;
  std::vector<uint8_t> prev_kek;
};

using Fields = std::vector<std::pair<std::string, std::string>>;

// "magic\nkey=hex\n...": simple enough for the shim to read without a CBOR
// parser.
std::vector<uint8_t> Serialize(const char* magic, const Fields& fields) {
  std::string text = std::string(magic) + "\n";
  for (const auto& field : fields) {
    text += field.first + "=" +
            base::HexEncode(base::as_byte_span(field.second)) + "\n";
  }
  return std::vector<uint8_t>(text.begin(), text.end());
}

// The magic line of `data`, and its fields.
std::optional<std::pair<std::string, Fields>> Parse(
    const std::vector<uint8_t>& data) {
  std::string text(data.begin(), data.end());
  std::vector<std::string> lines = base::SplitString(
      text, "\n", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY);
  Wipe(text);
  std::optional<std::pair<std::string, Fields>> out;
  if (!lines.empty()) {
    out.emplace();
    out->first = lines[0];
    for (size_t i = 1; i < lines.size(); ++i) {
      const size_t equals = lines[i].find('=');
      std::string value;
      if (equals == std::string::npos ||
          !base::HexStringToString(lines[i].substr(equals + 1), &value)) {
        out.reset();
        break;
      }
      out->second.emplace_back(lines[i].substr(0, equals), std::move(value));
    }
  }
  for (std::string& line : lines) {
    Wipe(line);
  }
  return out;
}

void WipeFields(Fields& fields) {
  for (auto& field : fields) {
    Wipe(field.second);
  }
}

std::string Field(const Fields& f, const char* name) {
  for (const auto& field : f) {
    if (field.first == name) {
      return field.second;
    }
  }
  return std::string();
}

std::vector<uint8_t> Bytes(const std::string& s) {
  return std::vector<uint8_t>(s.begin(), s.end());
}

std::string String(const std::vector<uint8_t>& v) {
  return std::string(v.begin(), v.end());
}

uint64_t Number(const Fields& f, const char* name) {
  uint64_t value = 0;
  base::StringToUint64(Field(f, name), &value);
  return value;
}

std::vector<uint8_t> SerializePasskey(const Passkey& passkey) {
  DCHECK_EQ(passkey.format, 2);
  return Serialize(kPasskeyMagicV2,
                   {{"rp", passkey.rp_id},
                    {"rpname", passkey.rp_name},
                    {"user", String(passkey.user_id)},
                    {"name", passkey.user_name},
                    {"display", passkey.display_name},
                    {"cred", String(passkey.credential_id)},
                    {"created", base::NumberToString(passkey.created)},
                    {"kek", String(passkey.kek_id)},
                    {"wrapped", String(passkey.wrapped)}});
}

std::optional<Passkey> ParsePasskey(const std::string& identifier,
                                    const std::vector<uint8_t>& data) {
  auto parsed = Parse(data);
  if (!parsed) {
    return std::nullopt;
  }
  Fields& fields = parsed->second;
  Passkey passkey;
  if (parsed->first == kPasskeyMagicV1) {
    passkey.format = 1;
    passkey.private_key = Bytes(Field(fields, "key"));
  } else if (parsed->first == kPasskeyMagicV2) {
    passkey.format = 2;
    passkey.kek_id = Bytes(Field(fields, "kek"));
    passkey.wrapped = Bytes(Field(fields, "wrapped"));
  } else {
    WipeFields(fields);
    return std::nullopt;
  }
  passkey.identifier = identifier;
  passkey.rp_id = Field(fields, "rp");
  passkey.rp_name = Field(fields, "rpname");
  passkey.user_id = Bytes(Field(fields, "user"));
  passkey.user_name = Field(fields, "name");
  passkey.display_name = Field(fields, "display");
  passkey.credential_id = Bytes(Field(fields, "cred"));
  base::StringToInt64(Field(fields, "created"), &passkey.created);
  WipeFields(fields);
  if (passkey.rp_id.empty() || passkey.credential_id.empty() ||
      (passkey.format == 1 && passkey.private_key.empty()) ||
      (passkey.format == 2 &&
       (passkey.kek_id.size() != kKekIdLength ||
        passkey.wrapped.size() <= kNonceLength))) {
    return std::nullopt;
  }
  return passkey;
}

std::vector<uint8_t> SerializePin(const PinRecord& pin) {
  DCHECK_EQ(pin.format, 2);
  Fields fields = {{"kek", String(pin.kek_id)},
                   {"gen", base::NumberToString(pin.generation)},
                   {"kdf", "scrypt"},
                   {"salt", String(pin.salt)},
                   {"n", base::NumberToString(pin.n)},
                   {"r", base::NumberToString(pin.r)},
                   {"p", base::NumberToString(pin.p)},
                   {"verifier", String(pin.verifier)}};
  if (!pin.prev_kek.empty()) {
    fields.emplace_back("prevkek", String(pin.prev_kek_id));
    fields.emplace_back("prev", String(pin.prev_kek));
  }
  return Serialize(kPinMagicV2, fields);
}

std::optional<PinRecord> ParsePin(const std::string& identifier,
                                  const std::vector<uint8_t>& data) {
  auto parsed = Parse(data);
  if (!parsed) {
    return std::nullopt;
  }
  const Fields& fields = parsed->second;
  PinRecord pin;
  pin.identifier = identifier;
  pin.salt = Bytes(Field(fields, "salt"));
  if (parsed->first == kPinMagicV1 && identifier == kPinV1Identifier) {
    pin.format = 1;
    pin.hash = Bytes(Field(fields, "hash"));
    unsigned iterations = 0;
    if (!base::StringToUint(Field(fields, "iterations"), &iterations) ||
        iterations == 0 || pin.salt.empty() ||
        pin.hash.size() != kPinHashLength) {
      return std::nullopt;
    }
    pin.iterations = iterations;
    return pin;
  }
  if (parsed->first != kPinMagicV2 || Field(fields, "kdf") != "scrypt") {
    return std::nullopt;
  }
  pin.format = 2;
  pin.kek_id = Bytes(Field(fields, "kek"));
  pin.generation = Number(fields, "gen");
  pin.n = Number(fields, "n");
  pin.r = Number(fields, "r");
  pin.p = Number(fields, "p");
  pin.verifier = Bytes(Field(fields, "verifier"));
  pin.prev_kek_id = Bytes(Field(fields, "prevkek"));
  pin.prev_kek = Bytes(Field(fields, "prev"));
  if (pin.kek_id.size() != kKekIdLength ||
      identifier != kPinPrefix + base::HexEncode(pin.kek_id) ||
      pin.salt.empty() || pin.verifier.size() != kKeyLength || pin.n < 2 ||
      pin.r == 0 || pin.p == 0) {
    return std::nullopt;
  }
  return pin;
}

// ---- Cryptography

std::vector<uint8_t> HashPinV1(const std::string& pin,
                               const PinRecord& record) {
  std::vector<uint8_t> out(kPinHashLength);
  PKCS5_PBKDF2_HMAC(pin.data(), pin.size(), record.salt.data(),
                    record.salt.size(), record.iterations, EVP_sha256(),
                    out.size(), out.data());
  return out;
}

// The verifier and the KEK of `pin` under a format 2 `record`.
bool DerivePinKeys(const std::string& pin,
                   const PinRecord& record,
                   Secret* verifier,
                   Secret* kek) {
  Secret stretched(kKeyLength);
  if (!EVP_PBE_scrypt(pin.data(), pin.size(), record.salt.data(),
                      record.salt.size(), record.n, record.r, record.p,
                      kScryptMaxMemory, stretched.data(), stretched.size())) {
    return false;
  }
  *verifier = Secret(kKeyLength);
  *kek = Secret(kKeyLength);
  return HKDF(verifier->data(), verifier->size(), EVP_sha256(),
              stretched.data(), stretched.size(), record.kek_id.data(),
              record.kek_id.size(),
              reinterpret_cast<const uint8_t*>(kVerifierInfo),
              sizeof(kVerifierInfo) - 1) &&
         HKDF(kek->data(), kek->size(), EVP_sha256(), stretched.data(),
              stretched.size(), record.kek_id.data(), record.kek_id.size(),
              reinterpret_cast<const uint8_t*>(kKekInfo),
              sizeof(kKekInfo) - 1);
}

void AppendLengthPrefixed(std::vector<uint8_t>* out,
                          base::span<const uint8_t> bytes) {
  const uint32_t size = static_cast<uint32_t>(bytes.size());
  for (int i = 0; i < 4; ++i) {
    out->push_back(static_cast<uint8_t>(size >> (8 * i)));
  }
  out->insert(out->end(), bytes.begin(), bytes.end());
}

// What a passkey's sealed key is bound to.
std::vector<uint8_t> PasskeyAd(const Passkey& passkey) {
  std::vector<uint8_t> ad;
  AppendLengthPrefixed(&ad, base::as_byte_span(std::string_view(kPasskeyMagicV2)));
  AppendLengthPrefixed(&ad, passkey.kek_id);
  AppendLengthPrefixed(&ad, base::as_byte_span(passkey.rp_id));
  AppendLengthPrefixed(&ad, passkey.credential_id);
  AppendLengthPrefixed(&ad, passkey.user_id);
  return ad;
}

std::vector<uint8_t> PrevKekAd(const PinRecord& record) {
  std::vector<uint8_t> ad;
  AppendLengthPrefixed(&ad, base::as_byte_span(std::string_view(kPrevKekAd)));
  AppendLengthPrefixed(&ad, record.kek_id);
  AppendLengthPrefixed(&ad, record.prev_kek_id);
  return ad;
}

// nonce || AES-256-GCM(key, plaintext, ad) || tag, or empty on failure.
std::vector<uint8_t> Seal(const Secret& key,
                          base::span<const uint8_t> plaintext,
                          base::span<const uint8_t> ad) {
  bssl::ScopedEVP_AEAD_CTX ctx;
  if (key.size() != kKeyLength ||
      !EVP_AEAD_CTX_init(ctx.get(), EVP_aead_aes_256_gcm(), key.data(),
                         key.size(), EVP_AEAD_DEFAULT_TAG_LENGTH, nullptr)) {
    return {};
  }
  std::vector<uint8_t> out(kNonceLength + plaintext.size() +
                           EVP_AEAD_max_overhead(EVP_aead_aes_256_gcm()));
  base::span<uint8_t> all(out);
  crypto::RandBytes(all.first(kNonceLength));
  base::span<uint8_t> sealed = all.subspan(kNonceLength);
  size_t sealed_length = 0;
  if (!EVP_AEAD_CTX_seal(ctx.get(), sealed.data(), &sealed_length,
                         sealed.size(), all.data(), kNonceLength,
                         plaintext.data(), plaintext.size(), ad.data(),
                         ad.size())) {
    return {};
  }
  out.resize(kNonceLength + sealed_length);
  return out;
}

// The plaintext of Seal()'s output, or nothing if the key, the data or the
// associated data is wrong.
std::optional<Secret> Open(const Secret& key,
                           base::span<const uint8_t> sealed,
                           base::span<const uint8_t> ad) {
  bssl::ScopedEVP_AEAD_CTX ctx;
  if (key.size() != kKeyLength || sealed.size() <= kNonceLength ||
      !EVP_AEAD_CTX_init(ctx.get(), EVP_aead_aes_256_gcm(), key.data(),
                         key.size(), EVP_AEAD_DEFAULT_TAG_LENGTH, nullptr)) {
    return std::nullopt;
  }
  base::span<const uint8_t> nonce = sealed.first(kNonceLength);
  base::span<const uint8_t> body = sealed.subspan(kNonceLength);
  Secret out(body.size());
  size_t length = 0;
  if (!EVP_AEAD_CTX_open(ctx.get(), out.data(), &length, out.size(),
                         nonce.data(), nonce.size(), body.data(), body.size(),
                         ad.data(), ad.size())) {
    return std::nullopt;
  }
  std::vector<uint8_t> plain(out.span().first(length).begin(),
                             out.span().first(length).end());
  return Secret(std::move(plain));
}

// ---- The keyring, read

struct Snapshot {
  ui::HaikuKeyStoreResult result = ui::HaikuKeyStoreResult::kFailed;
  std::vector<Passkey> records;  // every passkey record, both formats
  std::vector<PinRecord> pins;   // every PIN record, both formats

  // The PIN record in force: the format 2 one with the highest gen, or the
  // format 1 one.
  const PinRecord* CurrentPin() const {
    const PinRecord* current = nullptr;
    for (const PinRecord& pin : pins) {
      if (pin.format == 2 &&
          (!current || current->format == 1 ||
           pin.generation > current->generation)) {
        current = &pin;
      } else if (pin.format == 1 && !current) {
        current = &pin;
      }
    }
    return current;
  }
};

// Whether the PIN in force opens `passkey`, and how.
enum class Access { kClear, kCurrent, kPrevious, kNone };

Access AccessOf(const Passkey& passkey, const PinRecord* current) {
  if (passkey.format == 1) {
    return Access::kClear;
  }
  if (!current || current->format != 2) {
    return Access::kNone;
  }
  if (passkey.kek_id == current->kek_id) {
    return Access::kCurrent;
  }
  if (!current->prev_kek_id.empty() &&
      passkey.kek_id == current->prev_kek_id) {
    return Access::kPrevious;
  }
  return Access::kNone;
}

int Rank(Access access) {
  switch (access) {
    case Access::kCurrent:
      return 3;
    case Access::kPrevious:
      return 2;
    case Access::kClear:
      return 1;
    case Access::kNone:
      return 0;
  }
  return 0;
}

// One record per credential -- a credential can have two for a moment,
// while it moves to a new KEK -- the one the current PIN opens most directly.
std::vector<Passkey> Passkeys(const Snapshot& snapshot) {
  const PinRecord* current = snapshot.CurrentPin();
  std::vector<Passkey> out;
  for (const Passkey& passkey : snapshot.records) {
    auto it = std::ranges::find_if(out, [&](const Passkey& p) {
      return p.credential_id == passkey.credential_id;
    });
    if (it == out.end()) {
      out.push_back(passkey);
    } else if (Rank(AccessOf(passkey, current)) >
               Rank(AccessOf(*it, current))) {
      *it = passkey;
    }
  }
  return out;
}

// For the UI thread: no private key in the clear leaves the store sequence
// before the PIN has been checked.
Snapshot ReadStore(bool keep_clear_keys = false) {
  Snapshot snapshot;
  std::vector<ui::HaikuKeyStoreEntry> entries;
  snapshot.result =
      ui::HaikuKeyStoreReadAll(ui::kHaikuPasskeyKeyring, &entries);
  for (auto& entry : entries) {
    if (entry.identifier == kPinV1Identifier ||
        base::StartsWith(entry.identifier, kPinPrefix)) {
      if (std::optional<PinRecord> pin =
              ParsePin(entry.identifier, entry.data)) {
        snapshot.pins.push_back(std::move(*pin));
      }
    } else if (base::StartsWith(entry.identifier, kPasskeyPrefix)) {
      if (std::optional<Passkey> passkey =
              ParsePasskey(entry.identifier, entry.data)) {
        if (!keep_clear_keys) {
          Wipe(passkey->private_key);
        }
        snapshot.records.push_back(std::move(*passkey));
      }
    }
    Wipe(entry.data);
  }
  return snapshot;
}

// ---- The PIN lock

struct LockState {
  int failures = 0;
  base::Time locked_until;
};

LockState ReadLockState(const base::FilePath& file) {
  LockState state;
  std::string text;
  if (!base::ReadFileToString(file, &text)) {
    return state;
  }
  std::vector<std::string> parts = base::SplitString(
      text, " ", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY);
  int64_t until = 0;
  if (parts.size() == 2 && base::StringToInt(parts[0], &state.failures) &&
      base::StringToInt64(parts[1], &until)) {
    state.locked_until = base::Time::FromSecondsSinceUnixEpoch(until);
  }
  return state;
}

void WriteLockState(const base::FilePath& file, const LockState& state) {
  if (state.failures == 0 && state.locked_until.is_null()) {
    base::DeleteFile(file);
    return;
  }
  base::WriteFile(
      file, base::NumberToString(state.failures) + " " +
                base::NumberToString(static_cast<int64_t>(
                    state.locked_until.InSecondsFSinceUnixEpoch())) +
                "\n");
}

int MinutesLeft(base::Time until) {
  const base::TimeDelta left = until - base::Time::Now();
  return std::max(1, static_cast<int>(left.InSecondsF() / 60.0 + 0.999));
}

// 0 when the PIN may be tried, else the minutes it stays locked.
int LockedMinutes(const base::FilePath& file) {
  const LockState state = ReadLockState(file);
  if (!state.locked_until.is_null() && state.locked_until > base::Time::Now()) {
    return MinutesLeft(state.locked_until);
  }
  return 0;
}

// The answer to a PIN, from the store sequence.
struct PinResult {
  ui::HaikuKeyStoreResult store = ui::HaikuKeyStoreResult::kOk;
  bool ok = false;
  bool no_pin = false;  // there is no PIN record (any more)
  int tries_left = 0;
  int locked_minutes = 0;
};

// Checks `pin` against `record`, counting wrong ones in `lock_file`. On
// success, `kek` is the record's KEK (format 2) and stays empty (format 1).
PinResult VerifyPin(const base::FilePath& lock_file,
                    const PinRecord& record,
                    const std::string& pin,
                    Secret* kek) {
  PinResult result;
  LockState state = ReadLockState(lock_file);
  const base::Time now = base::Time::Now();
  if (!state.locked_until.is_null() && state.locked_until > now) {
    result.locked_minutes = MinutesLeft(state.locked_until);
    return result;
  }
  bool right = false;
  if (record.format == 1) {
    std::vector<uint8_t> hash = HashPinV1(pin, record);
    right = crypto::SecureMemEqual(hash, record.hash);
    Wipe(hash);
  } else {
    Secret verifier;
    Secret key;
    if (!DerivePinKeys(pin, record, &verifier, &key)) {
      result.store = ui::HaikuKeyStoreResult::kFailed;
      return result;
    }
    right = crypto::SecureMemEqual(verifier.span(), record.verifier);
    if (right) {
      *kek = std::move(key);
    }
  }
  if (right) {
    WriteLockState(lock_file, LockState());
    result.ok = true;
    return result;
  }
  state.failures++;
  if (state.failures >= kPinTries) {
    // One more wrong PIN after the lock runs out locks it again.
    state.failures = kPinTries - 1;
    state.locked_until = now + kPinLockTime;
    result.locked_minutes = MinutesLeft(state.locked_until);
  } else {
    state.locked_until = base::Time();
  }
  result.tries_left = kPinTries - state.failures;
  WriteLockState(lock_file, state);
  return result;
}

// A new format 2 PIN record for `pin`, `generation`, and its KEK. With
// `previous_kek`, the record carries it (sealed) for passkeys still under
// `previous`.
std::optional<PinRecord> NewPinRecord(const std::string& pin,
                                      uint64_t generation,
                                      const PinRecord* previous,
                                      const Secret* previous_kek,
                                      Secret* kek) {
  PinRecord record;
  record.format = 2;
  record.kek_id = crypto::RandBytesAsVector(kKekIdLength);
  record.identifier = kPinPrefix + base::HexEncode(record.kek_id);
  record.generation = generation;
  record.salt = crypto::RandBytesAsVector(kSaltLength);
  Secret verifier;
  if (!DerivePinKeys(pin, record, &verifier, kek)) {
    return std::nullopt;
  }
  record.verifier.assign(verifier.span().begin(), verifier.span().end());
  if (previous && previous_kek && !previous_kek->empty()) {
    record.prev_kek_id = previous->kek_id;
    record.prev_kek = Seal(*kek, previous_kek->span(), PrevKekAd(record));
    if (record.prev_kek.empty()) {
      return std::nullopt;
    }
  }
  return record;
}

ui::HaikuKeyStoreResult WritePin(const PinRecord& record) {
  return ui::HaikuKeyStoreAdd(ui::kHaikuPasskeyKeyring,
                              ui::HaikuKeyPurpose::kGeneric,
                              record.identifier, std::string(),
                              SerializePin(record));
}

// The keys a right PIN gives.
struct Unlocked {
  PinRecord pin;  // the record in force, format 2
  Secret kek;
  Secret prev_kek;  // empty unless pin.prev_kek_id names one
};

// `passkey`'s private key, in the clear.
std::optional<Secret> OpenPasskey(const Passkey& passkey,
                                  const Unlocked& keys) {
  if (passkey.format == 1) {
    return Secret(passkey.private_key);
  }
  const Secret* kek = nullptr;
  if (passkey.kek_id == keys.pin.kek_id) {
    kek = &keys.kek;
  } else if (!keys.prev_kek.empty() &&
             passkey.kek_id == keys.pin.prev_kek_id) {
    kek = &keys.prev_kek;
  }
  if (!kek) {
    return std::nullopt;
  }
  return Open(*kek, passkey.wrapped, PasskeyAd(passkey));
}

// Writes `passkey` sealed with `keys`' current KEK (format 2) under its
// identifier for that KEK. `private_key` is the key in the clear.
ui::HaikuKeyStoreResult WritePasskey(Passkey passkey,
                                     const Secret& private_key,
                                     const Unlocked& keys) {
  passkey.format = 2;
  Wipe(passkey.private_key);
  passkey.kek_id = keys.pin.kek_id;
  passkey.identifier = PasskeyIdentifier(passkey.credential_id, passkey.kek_id);
  passkey.wrapped = Seal(keys.kek, private_key.span(), PasskeyAd(passkey));
  if (passkey.wrapped.empty()) {
    return ui::HaikuKeyStoreResult::kFailed;
  }
  return ui::HaikuKeyStoreAdd(ui::kHaikuPasskeyKeyring,
                              ui::HaikuKeyPurpose::kWeb, passkey.identifier,
                              passkey.rp_id, SerializePasskey(passkey));
}

// Moves every passkey the current KEK does not seal -- format 1 keys in the
// clear, and keys under the previous KEK -- to the current one: each is
// written anew before the old record is removed. Then removes the PIN
// records that are no longer in force. Errors leave things as they are, for
// the next time; nothing is lost either way.
void Tidy(const Snapshot& snapshot, const Unlocked& keys) {
  const PinRecord* current = &keys.pin;
  for (const Passkey& passkey : snapshot.records) {
    const Access access = AccessOf(passkey, current);
    if (access == Access::kCurrent) {
      continue;
    }
    if (access == Access::kNone) {
      LOG(WARNING) << "[RCH] passkeys: " << passkey.identifier
                   << " is sealed with a key no PIN record has";
      continue;
    }
    const bool moved = std::ranges::any_of(
        snapshot.records, [&](const Passkey& other) {
          return other.credential_id == passkey.credential_id &&
                 AccessOf(other, current) == Access::kCurrent;
        });
    if (!moved) {
      std::optional<Secret> private_key = OpenPasskey(passkey, keys);
      if (!private_key ||
          WritePasskey(passkey, *private_key, keys) !=
              ui::HaikuKeyStoreResult::kOk) {
        LOG(WARNING) << "[RCH] passkeys: could not seal "
                     << passkey.identifier << " again";
        continue;
      }
    }
    ui::HaikuKeyStoreRemove(ui::kHaikuPasskeyKeyring, passkey.identifier);
  }
  for (const PinRecord& pin : snapshot.pins) {
    if (pin.identifier != keys.pin.identifier) {
      ui::HaikuKeyStoreRemove(ui::kHaikuPasskeyKeyring, pin.identifier);
    }
  }
}

// Checks `pin` against the PIN in force and, when it is right, gives its
// keys in `keys`. A format 1 PIN record is replaced here by a format 2 one
// (written first; the old one goes in Tidy()). Then Tidy(): keys still in
// the clear are sealed, and the clear ones removed.
PinResult Unlock(const base::FilePath& lock_file,
                 const std::string& pin,
                 Snapshot* snapshot,
                 Unlocked* keys) {
  PinResult result;
  *snapshot = ReadStore(/*keep_clear_keys=*/true);
  if (snapshot->result != ui::HaikuKeyStoreResult::kOk) {
    result.store = snapshot->result;
    return result;
  }
  const PinRecord* current = snapshot->CurrentPin();
  if (!current) {
    result.no_pin = true;
    return result;
  }
  Secret kek;
  result = VerifyPin(lock_file, *current, pin, &kek);
  if (!result.ok) {
    return result;
  }
  if (current->format == 1) {
    std::optional<PinRecord> record =
        NewPinRecord(pin, /*generation=*/1, nullptr, nullptr, &keys->kek);
    if (!record) {
      result.ok = false;
      result.store = ui::HaikuKeyStoreResult::kFailed;
      return result;
    }
    result.store = WritePin(*record);
    if (result.store != ui::HaikuKeyStoreResult::kOk) {
      result.ok = false;
      return result;
    }
    LOG(WARNING) << "[RCH] passkeys: PIN record moved to format 2";
    keys->pin = std::move(*record);
  } else {
    keys->pin = *current;
    keys->kek = std::move(kek);
    if (!current->prev_kek.empty()) {
      if (std::optional<Secret> prev =
              Open(keys->kek, current->prev_kek, PrevKekAd(*current))) {
        keys->prev_kek = std::move(*prev);
      }
    }
  }
  Tidy(*snapshot, *keys);
  return result;
}

// Removes every record of the credentials in `replaced`, under any KEK.
void RemoveReplaced(const Snapshot& snapshot,
                    const std::vector<std::vector<uint8_t>>& replaced,
                    const std::string& keep) {
  for (const Passkey& passkey : snapshot.records) {
    if (passkey.identifier != keep &&
        std::ranges::find(replaced, passkey.credential_id) != replaced.end()) {
      ui::HaikuKeyStoreRemove(ui::kHaikuPasskeyKeyring, passkey.identifier);
    }
  }
}

// ---- Blocking work, on one sequence so KeyStore writes never interleave.

scoped_refptr<base::SequencedTaskRunner> StoreTaskRunner() {
  static base::NoDestructor<scoped_refptr<base::SequencedTaskRunner>> runner(
      base::ThreadPool::CreateSequencedTaskRunner(
          {base::MayBlock(), base::TaskPriority::USER_BLOCKING,
           base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN}));
  return *runner;
}

// create(), the first passkey: sets `pin` as the PIN, and saves `passkey`
// (its private key in the clear) sealed with it, after removing any other
// passkey of the same site for the same user.
PinResult SetPinAndSave(const base::FilePath& lock_file,
                        std::string pin,
                        Passkey passkey,
                        std::vector<std::vector<uint8_t>> replaced) {
  PinResult result;
  Secret private_key(std::move(passkey.private_key));
  Snapshot snapshot = ReadStore();
  if (snapshot.result != ui::HaikuKeyStoreResult::kOk) {
    Wipe(pin);
    result.store = snapshot.result;
    return result;
  }
  if (snapshot.CurrentPin()) {
    // Another request set a PIN since this one looked; a second PIN would
    // leave the passkeys saved under that one unreadable.
    Wipe(pin);
    result.store = ui::HaikuKeyStoreResult::kFailed;
    return result;
  }
  uint64_t generation = 0;
  for (const PinRecord& record : snapshot.pins) {
    generation = std::max(generation, record.generation);
  }
  Unlocked keys;
  std::optional<PinRecord> record =
      NewPinRecord(pin, generation + 1, nullptr, nullptr, &keys.kek);
  Wipe(pin);
  if (!record) {
    result.store = ui::HaikuKeyStoreResult::kFailed;
    return result;
  }
  keys.pin = std::move(*record);
  result.store = WritePin(keys.pin);
  if (result.store != ui::HaikuKeyStoreResult::kOk) {
    return result;
  }
  WriteLockState(lock_file, LockState());
  result.store = WritePasskey(passkey, private_key, keys);
  if (result.store != ui::HaikuKeyStoreResult::kOk) {
    return result;
  }
  RemoveReplaced(snapshot, replaced,
                 PasskeyIdentifier(passkey.credential_id, keys.pin.kek_id));
  for (const PinRecord& stale : snapshot.pins) {
    ui::HaikuKeyStoreRemove(ui::kHaikuPasskeyKeyring, stale.identifier);
  }
  result.ok = true;
  return result;
}

// create(): checks `pin`, and saves `passkey` sealed with its KEK.
PinResult UnlockAndSave(const base::FilePath& lock_file,
                        std::string pin,
                        Passkey passkey,
                        std::vector<std::vector<uint8_t>> replaced) {
  Secret private_key(std::move(passkey.private_key));
  Snapshot snapshot;
  Unlocked keys;
  PinResult result = Unlock(lock_file, pin, &snapshot, &keys);
  Wipe(pin);
  if (!result.ok) {
    return result;
  }
  result.store = WritePasskey(passkey, private_key, keys);
  if (result.store != ui::HaikuKeyStoreResult::kOk) {
    result.ok = false;
    return result;
  }
  RemoveReplaced(snapshot, replaced,
                 PasskeyIdentifier(passkey.credential_id, keys.pin.kek_id));
  return result;
}

struct GetResult {
  PinResult pin;
  Secret private_key;  // PKCS#8, when pin.ok
};

// get(): checks `pin`, and opens the private key of `credential_id`.
GetResult UnlockForGet(const base::FilePath& lock_file,
                       std::string pin,
                       std::vector<uint8_t> credential_id) {
  GetResult result;
  Snapshot snapshot;
  Unlocked keys;
  result.pin = Unlock(lock_file, pin, &snapshot, &keys);
  Wipe(pin);
  if (!result.pin.ok) {
    return result;
  }
  for (const Passkey& passkey : Passkeys(snapshot)) {
    if (passkey.credential_id != credential_id) {
      continue;
    }
    if (std::optional<Secret> key = OpenPasskey(passkey, keys)) {
      result.private_key = std::move(*key);
    }
    break;
  }
  if (result.private_key.empty()) {
    result.pin.ok = false;
    result.pin.store = ui::HaikuKeyStoreResult::kFailed;
  }
  return result;
}

// Menu -> Passkeys... -> Change PIN...: checks `current_pin`, then seals
// every passkey again under a new PIN record for `new_pin`. The new record is
// written first and keeps the old KEK, so a crash part-way leaves each
// passkey readable with the new PIN.
PinResult ChangePin(const base::FilePath& lock_file,
                    std::string current_pin,
                    std::string new_pin) {
  Snapshot snapshot;
  Unlocked old_keys;
  PinResult result = Unlock(lock_file, current_pin, &snapshot, &old_keys);
  Wipe(current_pin);
  if (!result.ok) {
    Wipe(new_pin);
    return result;
  }
  // Unlock() moved everything it could to the current KEK; read again.
  snapshot = ReadStore(/*keep_clear_keys=*/true);
  if (snapshot.result != ui::HaikuKeyStoreResult::kOk) {
    Wipe(new_pin);
    result.ok = false;
    result.store = snapshot.result;
    return result;
  }
  Unlocked new_keys;
  std::optional<PinRecord> record =
      NewPinRecord(new_pin, old_keys.pin.generation + 1, &old_keys.pin,
                   &old_keys.kek, &new_keys.kek);
  Wipe(new_pin);
  if (!record) {
    result.ok = false;
    result.store = ui::HaikuKeyStoreResult::kFailed;
    return result;
  }
  new_keys.pin = std::move(*record);
  result.store = WritePin(new_keys.pin);
  if (result.store != ui::HaikuKeyStoreResult::kOk) {
    result.ok = false;
    return result;
  }
  // From here on the new PIN is the one in force.
  for (const Passkey& passkey : snapshot.records) {
    std::optional<Secret> private_key = OpenPasskey(passkey, old_keys);
    if (!private_key) {
      LOG(WARNING) << "[RCH] passkeys: " << passkey.identifier
                   << " could not be opened to change the PIN";
      continue;
    }
    if (WritePasskey(passkey, *private_key, new_keys) ==
        ui::HaikuKeyStoreResult::kOk) {
      ui::HaikuKeyStoreRemove(ui::kHaikuPasskeyKeyring, passkey.identifier);
    } else {
      // Left under the old KEK, which the new record carries; the next PIN
      // entry moves it.
      LOG(WARNING) << "[RCH] passkeys: " << passkey.identifier
                   << " still under the previous PIN";
    }
  }
  for (const PinRecord& pin : snapshot.pins) {
    ui::HaikuKeyStoreRemove(ui::kHaikuPasskeyKeyring, pin.identifier);
  }
  return result;
}

ui::HaikuPasskeyPrompt::Kind NoticeFor(ui::HaikuKeyStoreResult result) {
  return result == ui::HaikuKeyStoreResult::kDenied
             ? ui::HaikuPasskeyPrompt::Kind::kDenied
             : ui::HaikuPasskeyPrompt::Kind::kFailed;
}

// ---- The authenticator

class HaikuPasskeyAuthenticator : public device::FidoAuthenticator {
 public:
  explicit HaikuPasskeyAuthenticator(const base::FilePath& profile_dir)
      : lock_file_(profile_dir.Append(kLockFileName)) {
    options_.is_platform_device =
        device::AuthenticatorSupportedOptions::PlatformDevice::kYes;
    options_.supports_resident_key = true;
    options_.supports_user_presence = true;
    options_.user_verification_availability = device::
        AuthenticatorSupportedOptions::UserVerificationAvailability::
            kSupportedAndConfigured;
  }

  ~HaikuPasskeyAuthenticator() override { ClosePrompt(); }

  // device::FidoAuthenticator:
  void InitializeAuthenticator(base::OnceClosure callback) override {
    std::move(callback).Run();
  }

  std::optional<base::span<const int32_t>> GetAlgorithms() override {
    return base::span<const int32_t>(kAlgorithms);
  }

  PINUVDisposition PINUVDispositionForMakeCredential(
      const device::CtapMakeCredentialRequest& request,
      const device::FidoRequestHandlerBase::Observer* observer) override {
    return PINUVDisposition::kNoTokenInternalUV;
  }

  PINUVDisposition PINUVDispositionForGetAssertion(
      const device::CtapGetAssertionRequest& request,
      const device::FidoRequestHandlerBase::Observer* observer) override {
    return PINUVDisposition::kNoTokenInternalUV;
  }

  // Requests this authenticator cannot serve end with GetTouch() and an
  // error; there is no touch to wait for.
  void GetTouch(base::OnceClosure callback) override {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, std::move(callback));
  }

  void MakeCredential(device::CtapMakeCredentialRequest request,
                      device::MakeCredentialOptions options,
                      MakeCredentialCallback callback) override {
    ClearRequest();
    make_request_ = std::move(request);
    make_callback_ = std::move(callback);
    ReadStoreThen(base::BindOnce(&HaikuPasskeyAuthenticator::OnMakeStore,
                                 weak_factory_.GetWeakPtr()));
  }

  void GetAssertion(device::CtapGetAssertionRequest request,
                    device::CtapGetAssertionOptions options,
                    GetAssertionCallback callback) override {
    ClearRequest();
    get_request_ = std::move(request);
    get_callback_ = std::move(callback);
    ReadStoreThen(base::BindOnce(&HaikuPasskeyAuthenticator::OnGetStore,
                                 weak_factory_.GetWeakPtr()));
  }

  void GetPlatformCredentialInfoForRequest(
      const device::CtapGetAssertionRequest& request,
      const device::CtapGetAssertionOptions& options,
      GetPlatformCredentialInfoForRequestCallback callback) override {
    StoreTaskRunner()->PostTaskAndReplyWithResult(
        FROM_HERE, base::BindOnce(&ReadStore, false),
        base::BindOnce(
            [](device::CtapGetAssertionRequest request,
               GetPlatformCredentialInfoForRequestCallback callback,
               Snapshot snapshot) {
              std::vector<device::DiscoverableCredentialMetadata> creds;
              for (const Passkey& passkey : Matching(snapshot, request)) {
                creds.emplace_back(
                    device::AuthenticatorType::kOther, passkey.rp_id,
                    passkey.credential_id,
                    device::PublicKeyCredentialUserEntity(
                        passkey.user_id, passkey.user_name,
                        passkey.display_name),
                    std::nullopt);
              }
              const bool any = !creds.empty();
              std::move(callback).Run(
                  std::move(creds),
                  any ? device::FidoRequestHandlerBase::RecognizedCredential::
                            kHasRecognizedCredential
                      : device::FidoRequestHandlerBase::RecognizedCredential::
                            kNoRecognizedCredential);
            },
            request, std::move(callback)));
  }

  void Cancel() override {
    ClosePrompt();
    weak_factory_.InvalidateWeakPtrs();
    ClearRequest();
  }

  std::string GetId() const override { return kAuthenticatorId; }
  std::string GetDisplayName() const override { return "R Chromium"; }
  const device::AuthenticatorSupportedOptions& Options() const override {
    return options_;
  }
  std::optional<device::FidoTransportProtocol> AuthenticatorTransport()
      const override {
    return device::FidoTransportProtocol::kInternal;
  }
  base::WeakPtr<FidoAuthenticator> GetWeakPtr() override {
    return self_factory_.GetWeakPtr();
  }

 private:
  // The passkeys for this request that the PIN in force can open.
  static std::vector<Passkey> Matching(
      const Snapshot& snapshot,
      const device::CtapGetAssertionRequest& request) {
    const PinRecord* current = snapshot.CurrentPin();
    std::vector<Passkey> out;
    for (const Passkey& passkey : Passkeys(snapshot)) {
      if (passkey.rp_id != request.rp_id ||
          AccessOf(passkey, current) == Access::kNone) {
        continue;
      }
      if (!request.allow_list.empty() &&
          !std::ranges::any_of(
              request.allow_list,
              [&](const device::PublicKeyCredentialDescriptor& d) {
                return d.id == passkey.credential_id;
              })) {
        continue;
      }
      out.push_back(passkey);
    }
    // Newest first.
    std::ranges::sort(out, [](const Passkey& a, const Passkey& b) {
      return a.created > b.created;
    });
    return out;
  }

  void ClearRequest() {
    make_request_.reset();
    make_callback_.Reset();
    replaced_.clear();
    get_request_.reset();
    get_callback_.Reset();
    candidates_.clear();
  }

  void ReadStoreThen(base::OnceCallback<void(Snapshot)> next) {
    StoreTaskRunner()->PostTaskAndReplyWithResult(
        FROM_HERE, base::BindOnce(&ReadStore, false), std::move(next));
  }

  const std::string& RpId() const {
    return make_request_ ? make_request_->rp.id : get_request_->rp_id;
  }

  // Ends the request with an error: NotAllowedError unless `status` says
  // otherwise.
  void Fail(MakeCredentialStatus make_status = MakeCredentialStatus::
                kUserConsentDenied,
            GetAssertionStatus get_status =
                GetAssertionStatus::kUserConsentDenied) {
    ClosePrompt();
    if (make_callback_) {
      auto callback = std::move(make_callback_);
      ClearRequest();
      std::move(callback).Run(make_status, std::nullopt);
    } else if (get_callback_) {
      auto callback = std::move(get_callback_);
      ClearRequest();
      std::move(callback).Run(get_status, {});
    }
  }

  void ShowPrompt(const ui::HaikuPasskeyPrompt& prompt,
                  ui::HaikuPasskeyPromptCallback callback) {
    ClosePrompt();
    prompt_id_ = ui::HaikuPasskeyPromptShow(prompt, std::move(callback));
  }

  void ClosePrompt() {
    if (prompt_id_ != 0) {
      ui::HaikuPasskeyPromptClose(prompt_id_);
      prompt_id_ = 0;
    }
  }

  // A notice with only OK; `then` runs when it is dismissed.
  void ShowNotice(ui::HaikuPasskeyPrompt::Kind kind,
                  int minutes,
                  base::OnceClosure then) {
    ui::HaikuPasskeyPrompt prompt;
    prompt.kind = kind;
    prompt.rp_id = RpId();
    prompt.minutes = minutes;
    ShowPrompt(prompt,
               base::BindOnce(
                   [](base::WeakPtr<HaikuPasskeyAuthenticator> self,
                      base::OnceClosure then, bool, std::string, int) {
                     if (self) {
                       self->prompt_id_ = 0;
                       std::move(then).Run();
                     }
                   },
                   weak_factory_.GetWeakPtr(), std::move(then)));
  }

  void NoticeThenFail(ui::HaikuPasskeyPrompt::Kind kind,
                      int minutes = 0,
                      MakeCredentialStatus make_status =
                          MakeCredentialStatus::kUserConsentDenied,
                      GetAssertionStatus get_status =
                          GetAssertionStatus::kUserConsentDenied) {
    ShowNotice(kind, minutes,
               base::BindOnce(&HaikuPasskeyAuthenticator::Fail,
                              weak_factory_.GetWeakPtr(), make_status,
                              get_status));
  }

  // A wrong PIN is asked again, a locked one or a keystore error is a
  // notice and NotAllowedError. True when `result` is a right PIN.
  bool HandlePinResult(const PinResult& result) {
    if (result.ok) {
      return true;
    }
    if (result.store != ui::HaikuKeyStoreResult::kOk) {
      NoticeThenFail(NoticeFor(result.store));
    } else if (result.no_pin) {
      // The PIN record went away under us (the Passkeys window).
      NoticeThenFail(ui::HaikuPasskeyPrompt::Kind::kFailed);
    } else if (result.locked_minutes > 0) {
      NoticeThenFail(ui::HaikuPasskeyPrompt::Kind::kLocked,
                     result.locked_minutes);
    } else {
      AskPinUnlessLocked(/*wrong_pin=*/true, result.tries_left, 0);
    }
    return false;
  }

  // ---- create()

  void OnMakeStore(Snapshot snapshot) {
    if (!make_callback_) {
      return;
    }
    if (snapshot.result != ui::HaikuKeyStoreResult::kOk) {
      NoticeThenFail(NoticeFor(snapshot.result));
      return;
    }
    const device::CtapMakeCredentialRequest& request = *make_request_;
    if (!std::ranges::any_of(
            request.public_key_credential_params.public_key_credential_params(),
            [](const auto& p) {
              return p.type == device::CredentialType::kPublicKey &&
                     p.algorithm == kEs256;
            })) {
      Fail(MakeCredentialStatus::kNoCommonAlgorithms);
      return;
    }
    for (const Passkey& passkey : Passkeys(snapshot)) {
      if (passkey.rp_id != request.rp.id) {
        continue;
      }
      if (std::ranges::any_of(
              request.exclude_list,
              [&](const device::PublicKeyCredentialDescriptor& d) {
                return d.id == passkey.credential_id;
              })) {
        NoticeThenFail(ui::HaikuPasskeyPrompt::Kind::kExcluded, 0,
                       MakeCredentialStatus::kUserConsentButCredentialExcluded);
        return;
      }
      if (passkey.user_id == request.user.id) {
        replaced_.push_back(passkey.credential_id);
      }
    }
    if (!snapshot.CurrentPin()) {
      AskNewPin();
      return;
    }
    AskPin(/*wrong_pin=*/false, 0);
  }

  void AskNewPin() {
    ui::HaikuPasskeyPrompt prompt;
    prompt.kind = ui::HaikuPasskeyPrompt::Kind::kSetPin;
    prompt.rp_id = RpId();
    prompt.min_pin_length = kMinPinLength;
    ShowPrompt(prompt, base::BindOnce(&HaikuPasskeyAuthenticator::OnNewPin,
                                      weak_factory_.GetWeakPtr()));
  }

  void OnNewPin(bool accepted, std::string pin, int) {
    prompt_id_ = 0;
    if (!accepted) {
      Wipe(pin);
      Fail();
      return;
    }
    // Setting the PIN just now is the user verification.
    Passkey passkey;
    std::optional<device::AuthenticatorMakeCredentialResponse> response =
        NewCredential(&passkey);
    if (!response) {
      Wipe(pin);
      NoticeThenFail(ui::HaikuPasskeyPrompt::Kind::kFailed);
      return;
    }
    StoreTaskRunner()->PostTaskAndReplyWithResult(
        FROM_HERE,
        base::BindOnce(&SetPinAndSave, lock_file_, std::move(pin),
                       std::move(passkey), replaced_),
        base::BindOnce(&HaikuPasskeyAuthenticator::OnSaved,
                       weak_factory_.GetWeakPtr(), std::move(*response)));
  }

  // ---- The PIN, for both create() and get()

  void AskPin(bool wrong_pin, int tries_left) {
    StoreTaskRunner()->PostTaskAndReplyWithResult(
        FROM_HERE, base::BindOnce(&LockedMinutes, lock_file_),
        base::BindOnce(&HaikuPasskeyAuthenticator::AskPinUnlessLocked,
                       weak_factory_.GetWeakPtr(), wrong_pin, tries_left));
  }

  void AskPinUnlessLocked(bool wrong_pin, int tries_left, int locked_minutes) {
    if (locked_minutes > 0) {
      NoticeThenFail(ui::HaikuPasskeyPrompt::Kind::kLocked, locked_minutes);
      return;
    }
    ui::HaikuPasskeyPrompt prompt;
    prompt.rp_id = RpId();
    prompt.min_pin_length = kMinPinLength;
    prompt.wrong_pin = wrong_pin;
    prompt.tries_left = tries_left;
    if (make_request_) {
      prompt.kind = ui::HaikuPasskeyPrompt::Kind::kCreate;
      const device::PublicKeyCredentialUserEntity& user = make_request_->user;
      prompt.user_name = user.name.value_or(user.display_name.value_or(""));
    } else {
      prompt.kind = ui::HaikuPasskeyPrompt::Kind::kGet;
      for (const Passkey& passkey : candidates_) {
        prompt.accounts.push_back(passkey.Label());
      }
    }
    ShowPrompt(prompt, base::BindOnce(&HaikuPasskeyAuthenticator::OnPin,
                                      weak_factory_.GetWeakPtr()));
  }

  void OnPin(bool accepted, std::string pin, int account) {
    prompt_id_ = 0;
    if (!accepted) {
      Wipe(pin);
      Fail();
      return;
    }
    if (make_request_) {
      Passkey passkey;
      std::optional<device::AuthenticatorMakeCredentialResponse> response =
          NewCredential(&passkey);
      if (!response) {
        Wipe(pin);
        NoticeThenFail(ui::HaikuPasskeyPrompt::Kind::kFailed);
        return;
      }
      StoreTaskRunner()->PostTaskAndReplyWithResult(
          FROM_HERE,
          base::BindOnce(&UnlockAndSave, lock_file_, std::move(pin),
                         std::move(passkey), replaced_),
          base::BindOnce(&HaikuPasskeyAuthenticator::OnSaved,
                         weak_factory_.GetWeakPtr(), std::move(*response)));
      return;
    }
    if (account < 0 || static_cast<size_t>(account) >= candidates_.size()) {
      account = 0;
    }
    StoreTaskRunner()->PostTaskAndReplyWithResult(
        FROM_HERE,
        base::BindOnce(&UnlockForGet, lock_file_, std::move(pin),
                       candidates_[account].credential_id),
        base::BindOnce(&HaikuPasskeyAuthenticator::OnUnlockedForGet,
                       weak_factory_.GetWeakPtr(), account));
  }

  // A new key pair for make_request_: the passkey to save (its private key
  // in the clear, for the store sequence to seal) and the response to give
  // once it is saved.
  std::optional<device::AuthenticatorMakeCredentialResponse> NewCredential(
      Passkey* passkey) {
    const device::CtapMakeCredentialRequest& request = *make_request_;
    crypto::keypair::PrivateKey key =
        crypto::keypair::PrivateKey::GenerateEcP256();
    passkey->rp_id = request.rp.id;
    passkey->rp_name = request.rp.name.value_or("");
    passkey->user_id = request.user.id;
    passkey->user_name = request.user.name.value_or("");
    passkey->display_name = request.user.display_name.value_or("");
    passkey->credential_id = crypto::RandBytesAsVector(kCredentialIdLength);
    passkey->private_key = key.ToPrivateKeyInfo();
    passkey->created =
        static_cast<int64_t>(base::Time::Now().InSecondsFSinceUnixEpoch());

    std::unique_ptr<device::PublicKey> public_key =
        device::PublicKey::FromRawP256UncompressedPoint(
            kEs256, key.ToUncompressedX962Point());
    if (!public_key) {
      return std::nullopt;
    }
    device::AttestedCredentialData credential_data(
        kAaguid, passkey->credential_id, std::move(public_key));
    device::AuthenticatorData authenticator_data(
        crypto::hash::Sha256(request.rp.id), /*user_present=*/true,
        /*user_verified=*/true, /*backup_eligible=*/false,
        /*backup_state=*/false, /*sign_counter=*/0, std::move(credential_data),
        std::nullopt);
    device::AuthenticatorMakeCredentialResponse response(
        device::FidoTransportProtocol::kInternal,
        device::AttestationObject(
            std::move(authenticator_data),
            std::make_unique<device::NoneAttestationStatement>()));
    response.transports.emplace();
    response.transports->insert(device::FidoTransportProtocol::kInternal);
    response.is_resident_key = true;
    return response;
  }

  void OnSaved(device::AuthenticatorMakeCredentialResponse response,
               PinResult result) {
    if (!HandlePinResult(result)) {
      return;
    }
    auto callback = std::move(make_callback_);
    ClearRequest();
    if (callback) {
      std::move(callback).Run(MakeCredentialStatus::kSuccess,
                              std::move(response));
    }
  }

  // ---- get()

  void OnGetStore(Snapshot snapshot) {
    if (!get_callback_) {
      return;
    }
    if (snapshot.result != ui::HaikuKeyStoreResult::kOk) {
      NoticeThenFail(NoticeFor(snapshot.result));
      return;
    }
    candidates_ = Matching(snapshot, *get_request_);
    if (candidates_.empty()) {
      NoticeThenFail(
          ui::HaikuPasskeyPrompt::Kind::kNoPasskey, 0,
          MakeCredentialStatus::kUserConsentDenied,
          GetAssertionStatus::kUserConsentButCredentialNotRecognized);
      return;
    }
    if (!snapshot.CurrentPin()) {
      // Passkeys without a PIN: the PIN record was removed by something
      // other than the Passkeys window (which deletes both). Setting a new
      // PIN here would let anyone use them.
      NoticeThenFail(ui::HaikuPasskeyPrompt::Kind::kFailed);
      return;
    }
    AskPin(/*wrong_pin=*/false, 0);
  }

  void OnUnlockedForGet(int account, GetResult result) {
    if (!HandlePinResult(result.pin)) {
      return;
    }
    Sign(account, result.private_key);
  }

  void Sign(int account, const Secret& private_key) {
    const Passkey& passkey = candidates_[account];
    const device::CtapGetAssertionRequest& request = *get_request_;
    std::optional<crypto::keypair::PrivateKey> key =
        crypto::keypair::PrivateKey::FromPrivateKeyInfo(private_key.span());
    if (!key || !key->IsEc()) {
      NoticeThenFail(ui::HaikuPasskeyPrompt::Kind::kFailed);
      return;
    }
    device::AuthenticatorData authenticator_data(
        crypto::hash::Sha256(request.rp_id), /*user_present=*/true,
        /*user_verified=*/true, /*backup_eligible=*/false,
        /*backup_state=*/false, /*sign_counter=*/0, std::nullopt,
        std::nullopt);
    std::vector<uint8_t> signed_data =
        authenticator_data.SerializeToByteArray();
    signed_data.insert(signed_data.end(), request.client_data_hash.begin(),
                       request.client_data_hash.end());
    std::vector<uint8_t> signature =
        crypto::sign::Sign(crypto::sign::ECDSA_SHA256, *key, signed_data);

    device::AuthenticatorGetAssertionResponse response(
        std::move(authenticator_data), std::move(signature),
        device::FidoTransportProtocol::kInternal);
    response.credential = device::PublicKeyCredentialDescriptor(
        device::CredentialType::kPublicKey, passkey.credential_id);
    response.user_entity = device::PublicKeyCredentialUserEntity(
        passkey.user_id,
        passkey.user_name.empty() ? std::nullopt
                                  : std::optional<std::string>(
                                        passkey.user_name),
        passkey.display_name.empty()
            ? std::nullopt
            : std::optional<std::string>(passkey.display_name));
    response.user_selected = true;

    std::vector<device::AuthenticatorGetAssertionResponse> responses;
    responses.push_back(std::move(response));
    auto callback = std::move(get_callback_);
    ClearRequest();
    std::move(callback).Run(GetAssertionStatus::kSuccess,
                            std::move(responses));
  }

  const base::FilePath lock_file_;
  device::AuthenticatorSupportedOptions options_;
  int prompt_id_ = 0;

  std::optional<device::CtapMakeCredentialRequest> make_request_;
  MakeCredentialCallback make_callback_;
  // Credentials of this site and user that a new passkey replaces.
  std::vector<std::vector<uint8_t>> replaced_;
  std::optional<device::CtapGetAssertionRequest> get_request_;
  GetAssertionCallback get_callback_;
  std::vector<Passkey> candidates_;

  // Invalidated by Cancel(): replies to work in flight are dropped.
  base::WeakPtrFactory<HaikuPasskeyAuthenticator> weak_factory_{this};
  // For GetWeakPtr(), which outlives a Cancel().
  base::WeakPtrFactory<HaikuPasskeyAuthenticator> self_factory_{this};
};

// ---- Change PIN... (Menu -> Passkeys...)

class PinChanger {
 public:
  static PinChanger& Get() {
    static base::NoDestructor<PinChanger> changer;
    return *changer;
  }

  void Start() {
    if (prompt_id_ != 0 || busy_) {
      return;  // one at a time
    }
    ShellContentBrowserClient* client = ShellContentBrowserClient::Get();
    if (!client || !client->browser_context()) {
      return;
    }
    lock_file_ = client->browser_context()->GetPath().Append(kLockFileName);
    busy_ = true;
    StoreTaskRunner()->PostTaskAndReplyWithResult(
        FROM_HERE, base::BindOnce(&ReadStore, false),
        base::BindOnce(&PinChanger::OnStore, weak_factory_.GetWeakPtr()));
  }

 private:
  friend class base::NoDestructor<PinChanger>;
  PinChanger() = default;

  void OnStore(Snapshot snapshot) {
    if (snapshot.result != ui::HaikuKeyStoreResult::kOk) {
      Notice(NoticeFor(snapshot.result));
      return;
    }
    if (!snapshot.CurrentPin()) {
      Notice(ui::HaikuPasskeyPrompt::Kind::kNoPin);
      return;
    }
    Ask(false, 0);
  }

  void Ask(bool wrong_pin, int tries_left) {
    StoreTaskRunner()->PostTaskAndReplyWithResult(
        FROM_HERE, base::BindOnce(&LockedMinutes, lock_file_),
        base::BindOnce(&PinChanger::AskUnlessLocked,
                       weak_factory_.GetWeakPtr(), wrong_pin, tries_left));
  }

  void AskUnlessLocked(bool wrong_pin, int tries_left, int locked_minutes) {
    if (locked_minutes > 0) {
      Notice(ui::HaikuPasskeyPrompt::Kind::kLocked, locked_minutes);
      return;
    }
    ui::HaikuPasskeyPrompt prompt;
    prompt.kind = ui::HaikuPasskeyPrompt::Kind::kChangePin;
    prompt.min_pin_length = kMinPinLength;
    prompt.wrong_pin = wrong_pin;
    prompt.tries_left = tries_left;
    prompt_id_ = ui::HaikuPasskeyPromptShow(
        prompt,
        base::BindOnce(&PinChanger::OnAnswer, weak_factory_.GetWeakPtr()));
  }

  void OnAnswer(bool accepted, std::string pins, int current_length) {
    prompt_id_ = 0;
    if (!accepted || current_length <= 0 ||
        static_cast<size_t>(current_length) >= pins.size()) {
      Wipe(pins);
      busy_ = false;
      return;
    }
    std::string current = pins.substr(0, current_length);
    std::string new_pin = pins.substr(current_length);
    Wipe(pins);
    StoreTaskRunner()->PostTaskAndReplyWithResult(
        FROM_HERE,
        base::BindOnce(&ChangePin, lock_file_, std::move(current),
                       std::move(new_pin)),
        base::BindOnce(&PinChanger::OnChanged, weak_factory_.GetWeakPtr()));
  }

  void OnChanged(PinResult result) {
    if (result.ok) {
      Notice(ui::HaikuPasskeyPrompt::Kind::kPinChanged);
    } else if (result.store != ui::HaikuKeyStoreResult::kOk) {
      Notice(NoticeFor(result.store));
    } else if (result.no_pin) {
      Notice(ui::HaikuPasskeyPrompt::Kind::kNoPin);
    } else if (result.locked_minutes > 0) {
      Notice(ui::HaikuPasskeyPrompt::Kind::kLocked, result.locked_minutes);
    } else {
      AskUnlessLocked(/*wrong_pin=*/true, result.tries_left, 0);
    }
  }

  void Notice(ui::HaikuPasskeyPrompt::Kind kind, int minutes = 0) {
    ui::HaikuPasskeyPrompt prompt;
    prompt.kind = kind;
    prompt.minutes = minutes;
    prompt_id_ = ui::HaikuPasskeyPromptShow(
        prompt, base::BindOnce(
                    [](base::WeakPtr<PinChanger> self, bool, std::string, int) {
                      if (self) {
                        self->prompt_id_ = 0;
                        self->busy_ = false;
                      }
                    },
                    weak_factory_.GetWeakPtr()));
  }

  base::FilePath lock_file_;
  int prompt_id_ = 0;
  bool busy_ = false;
  base::WeakPtrFactory<PinChanger> weak_factory_{this};
};

void OnChangePinRequested() {
  PinChanger::Get().Start();
}

class HaikuPasskeyDiscovery : public device::FidoDiscoveryBase {
 public:
  explicit HaikuPasskeyDiscovery(const base::FilePath& profile_dir)
      : FidoDiscoveryBase(device::FidoTransportProtocol::kInternal),
        profile_dir_(profile_dir) {}

  // device::FidoDiscoveryBase:
  void Start() override {
    authenticator_ = std::make_unique<HaikuPasskeyAuthenticator>(profile_dir_);
    // DiscoveryStarted must not be called from Start() itself.
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&HaikuPasskeyDiscovery::Started,
                                  weak_factory_.GetWeakPtr()));
  }

 private:
  void Started() {
    if (observer()) {
      observer()->DiscoveryStarted(this, /*success=*/true,
                                   {authenticator_.get()});
    }
  }

  const base::FilePath profile_dir_;
  std::unique_ptr<HaikuPasskeyAuthenticator> authenticator_;
  base::WeakPtrFactory<HaikuPasskeyDiscovery> weak_factory_{this};
};

}  // namespace

void HaikuPasskeysInit() {
  ui::HaikuPasskeySetChangePinCallback(
      base::BindRepeating(&OnChangePinRequested));
}

HaikuPasskeyRequestDelegate::HaikuPasskeyRequestDelegate(
    const base::FilePath& profile_dir)
    : profile_dir_(profile_dir) {}

HaikuPasskeyRequestDelegate::~HaikuPasskeyRequestDelegate() = default;

void HaikuPasskeyRequestDelegate::SetUIPresentation(
    UIPresentation ui_presentation) {
  ui_presentation_ = ui_presentation;
}

void HaikuPasskeyRequestDelegate::RegisterActionCallbacks(
    base::OnceClosure cancel_callback,
    base::OnceClosure immediate_not_found_callback,
    base::RepeatingClosure start_over_callback,
    AccountPreselectedCallback account_preselected_callback,
    PasswordSelectedCallback password_selected_callback,
    device::FidoRequestHandlerBase::RequestCallback request_callback,
    base::OnceClosure cancel_ui_timeout_callback,
    base::RepeatingClosure bluetooth_adapter_power_on_callback,
    base::RepeatingCallback<
        void(device::FidoRequestHandlerBase::BlePermissionCallback)>
        request_ble_permission_callback) {
  cancel_callback_ = std::move(cancel_callback);
}

bool HaikuPasskeyRequestDelegate::IsConditional() const {
  return ui_presentation_ == UIPresentation::kAutofill ||
         ui_presentation_ == UIPresentation::kAmbient;
}

std::vector<std::unique_ptr<device::FidoDiscoveryBase>>
HaikuPasskeyRequestDelegate::CreatePlatformDiscoveries() {
  std::vector<std::unique_ptr<device::FidoDiscoveryBase>> discoveries;
  // Conditional requests ("passkey autofill") need a list of passkeys in
  // the page's sign-in field, which this browser does not have, so no dialog
  // pops up for them; they wait until the page aborts them, as in Chrome
  // when no passkey is offered. isConditionalMediationAvailable() says false
  // (port-shell-passkeys.py), so sites ask with a button instead. Passkey
  // upgrades (conditional create) and requests with their own UI are not
  // served either.
  if (IsConditional() ||
      ui_presentation_ == UIPresentation::kPasskeyUpgrade ||
      ui_presentation_ == UIPresentation::kDisabled) {
    return discoveries;
  }
  discoveries.push_back(std::make_unique<HaikuPasskeyDiscovery>(profile_dir_));
  return discoveries;
}

void HaikuPasskeyRequestDelegate::StartObserving(
    device::FidoRequestHandlerBase* request_handler) {
  request_handler_observation_.Observe(request_handler);
}

void HaikuPasskeyRequestDelegate::StopObserving(
    device::FidoRequestHandlerBase* request_handler) {
  request_handler_observation_.Reset();
}

void HaikuPasskeyRequestDelegate::FidoAuthenticatorAdded(
    const device::FidoAuthenticator& authenticator) {
  if (authenticator.GetId() == kAuthenticatorId) {
    authenticator_added_ = true;
  }
}

void HaikuPasskeyRequestDelegate::OnTransportAvailabilityEnumerated(
    device::FidoRequestHandlerBase::TransportAvailabilityInfo data) {
  if (IsConditional()) {
    return;
  }
  // There are no security keys here (the HID service finds none) and no
  // phones (no Bluetooth), so a request the passkey authenticator does not
  // take would only wait for its timeout. End it now.
  bool served = authenticator_added_;
  if (data.request_type == device::FidoRequestType::kMakeCredential &&
      data.make_credential_attachment ==
          device::AuthenticatorAttachment::kCrossPlatform) {
    served = false;
  }
  if (!served) {
    LOG(WARNING) << "[RCH] passkeys: no authenticator for this request";
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&HaikuPasskeyRequestDelegate::CancelRequest,
                                  weak_factory_.GetWeakPtr()));
  }
}

void HaikuPasskeyRequestDelegate::CancelRequest() {
  if (cancel_callback_) {
    std::move(cancel_callback_).Run();
  }
}

}  // namespace content
