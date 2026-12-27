// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "content/shell/browser/haiku_passkeys.h"

#include <stdint.h>

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <utility>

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
#include "third_party/boringssl/src/include/openssl/evp.h"
#include "ui/ozone/platform/haiku/haiku_passkeys_bridge.h"

namespace content {

namespace {

using device::GetAssertionStatus;
using device::MakeCredentialStatus;

constexpr char kAuthenticatorId[] = "RChromiumPasskeys";

// KeyStore identifiers in ui::kHaikuPasskeyKeyring. The shim's Passkeys
// window reads the same records (haiku_shim.cc, RecordField()).
constexpr char kPinIdentifier[] = "pin";
constexpr char kPasskeyPrefix[] = "passkey-";
constexpr char kPasskeyMagic[] = "rchromium-passkey 1";
constexpr char kPinMagic[] = "rchromium-passkey-pin 1";

constexpr int kMinPinLength = 4;
// Wrong PINs in a row before the PIN locks, and for how long it locks. Once
// locked, each further wrong PIN locks it again.
constexpr int kPinTries = 5;
constexpr base::TimeDelta kPinLockTime = base::Minutes(5);
constexpr uint32_t kPinIterations = 100000;
constexpr size_t kPinSaltLength = 16;
constexpr size_t kPinHashLength = 32;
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

// ---- Records

struct Passkey {
  Passkey() = default;
  Passkey(const Passkey&) = default;
  Passkey& operator=(const Passkey&) = default;
  ~Passkey() { std::fill(private_key.begin(), private_key.end(), 0); }

  std::string rp_id;
  std::string rp_name;
  std::vector<uint8_t> user_id;
  std::string user_name;
  std::string display_name;
  std::vector<uint8_t> credential_id;
  std::vector<uint8_t> private_key;  // PKCS#8 PrivateKeyInfo
  int64_t created = 0;

  std::string Identifier() const {
    return kPasskeyPrefix + base::HexEncode(credential_id);
  }
  std::string Label() const {
    if (!user_name.empty()) {
      return display_name.empty() || display_name == user_name
                 ? user_name
                 : display_name + " (" + user_name + ")";
    }
    return display_name.empty() ? std::string("?") : display_name;
  }
};

struct PinRecord {
  std::vector<uint8_t> salt;
  uint32_t iterations = kPinIterations;
  std::vector<uint8_t> hash;
};

// "magic\nkey=hex\n...": simple enough for the shim to read without a CBOR
// parser.
std::vector<uint8_t> Serialize(
    const char* magic,
    const std::vector<std::pair<std::string, std::string>>& fields) {
  std::string text = std::string(magic) + "\n";
  for (const auto& field : fields) {
    text += field.first + "=" + base::HexEncode(base::as_byte_span(field.second)) +
            "\n";
  }
  return std::vector<uint8_t>(text.begin(), text.end());
}

std::optional<std::vector<std::pair<std::string, std::string>>> Parse(
    const char* magic,
    const std::vector<uint8_t>& data) {
  const std::string text(data.begin(), data.end());
  std::vector<std::string> lines = base::SplitString(
      text, "\n", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY);
  if (lines.empty() || lines[0] != magic) {
    return std::nullopt;
  }
  std::vector<std::pair<std::string, std::string>> fields;
  for (size_t i = 1; i < lines.size(); ++i) {
    const size_t equals = lines[i].find('=');
    if (equals == std::string::npos) {
      return std::nullopt;
    }
    std::string value;
    if (!base::HexStringToString(lines[i].substr(equals + 1), &value)) {
      return std::nullopt;
    }
    fields.emplace_back(lines[i].substr(0, equals), std::move(value));
  }
  return fields;
}

std::string Field(const std::vector<std::pair<std::string, std::string>>& f,
                  const char* name) {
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

std::vector<uint8_t> SerializePasskey(const Passkey& passkey) {
  return Serialize(kPasskeyMagic,
                   {{"rp", passkey.rp_id},
                    {"rpname", passkey.rp_name},
                    {"user", String(passkey.user_id)},
                    {"name", passkey.user_name},
                    {"display", passkey.display_name},
                    {"cred", String(passkey.credential_id)},
                    {"key", String(passkey.private_key)},
                    {"created", base::NumberToString(passkey.created)}});
}

std::optional<Passkey> ParsePasskey(const std::vector<uint8_t>& data) {
  auto fields = Parse(kPasskeyMagic, data);
  if (!fields) {
    return std::nullopt;
  }
  Passkey passkey;
  passkey.rp_id = Field(*fields, "rp");
  passkey.rp_name = Field(*fields, "rpname");
  passkey.user_id = Bytes(Field(*fields, "user"));
  passkey.user_name = Field(*fields, "name");
  passkey.display_name = Field(*fields, "display");
  passkey.credential_id = Bytes(Field(*fields, "cred"));
  passkey.private_key = Bytes(Field(*fields, "key"));
  base::StringToInt64(Field(*fields, "created"), &passkey.created);
  for (auto& field : *fields) {
    std::fill(field.second.begin(), field.second.end(), 0);
  }
  if (passkey.rp_id.empty() || passkey.credential_id.empty() ||
      passkey.private_key.empty()) {
    return std::nullopt;
  }
  return passkey;
}

std::vector<uint8_t> SerializePin(const PinRecord& pin) {
  return Serialize(kPinMagic, {{"salt", String(pin.salt)},
                               {"iterations",
                                base::NumberToString(pin.iterations)},
                               {"hash", String(pin.hash)}});
}

std::optional<PinRecord> ParsePin(const std::vector<uint8_t>& data) {
  auto fields = Parse(kPinMagic, data);
  if (!fields) {
    return std::nullopt;
  }
  PinRecord pin;
  pin.salt = Bytes(Field(*fields, "salt"));
  pin.hash = Bytes(Field(*fields, "hash"));
  unsigned iterations = 0;
  if (!base::StringToUint(Field(*fields, "iterations"), &iterations) ||
      iterations == 0 || pin.salt.empty() ||
      pin.hash.size() != kPinHashLength) {
    return std::nullopt;
  }
  pin.iterations = iterations;
  return pin;
}

std::vector<uint8_t> HashPin(const std::string& pin,
                             const std::vector<uint8_t>& salt,
                             uint32_t iterations) {
  std::vector<uint8_t> out(kPinHashLength);
  PKCS5_PBKDF2_HMAC(pin.data(), pin.size(), salt.data(), salt.size(),
                    iterations, EVP_sha256(), out.size(), out.data());
  return out;
}

// ---- Blocking work, on one sequence so KeyStore writes never interleave.

scoped_refptr<base::SequencedTaskRunner> StoreTaskRunner() {
  static base::NoDestructor<scoped_refptr<base::SequencedTaskRunner>> runner(
      base::ThreadPool::CreateSequencedTaskRunner(
          {base::MayBlock(), base::TaskPriority::USER_BLOCKING,
           base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN}));
  return *runner;
}

struct Snapshot {
  ui::HaikuKeyStoreResult result = ui::HaikuKeyStoreResult::kFailed;
  std::vector<Passkey> passkeys;
  std::optional<PinRecord> pin;
};

Snapshot ReadStore() {
  Snapshot snapshot;
  std::vector<ui::HaikuKeyStoreEntry> entries;
  snapshot.result = ui::HaikuKeyStoreReadAll(ui::kHaikuPasskeyKeyring, &entries);
  for (auto& entry : entries) {
    if (entry.identifier == kPinIdentifier) {
      snapshot.pin = ParsePin(entry.data);
    } else if (base::StartsWith(entry.identifier, kPasskeyPrefix)) {
      if (std::optional<Passkey> passkey = ParsePasskey(entry.data)) {
        snapshot.passkeys.push_back(std::move(*passkey));
      }
    }
    std::fill(entry.data.begin(), entry.data.end(), 0);
  }
  return snapshot;
}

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

struct VerifyResult {
  bool ok = false;
  int tries_left = 0;
  int locked_minutes = 0;
};

VerifyResult VerifyPin(const base::FilePath& lock_file,
                       const PinRecord& record,
                       std::string pin) {
  VerifyResult result;
  LockState state = ReadLockState(lock_file);
  const base::Time now = base::Time::Now();
  if (!state.locked_until.is_null() && state.locked_until > now) {
    result.locked_minutes = MinutesLeft(state.locked_until);
    return result;
  }
  const std::vector<uint8_t> hash =
      HashPin(pin, record.salt, record.iterations);
  std::fill(pin.begin(), pin.end(), 0);
  if (crypto::SecureMemEqual(hash, record.hash)) {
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

ui::HaikuKeyStoreResult SetPin(const base::FilePath& lock_file,
                               std::string pin) {
  PinRecord record;
  record.salt = crypto::RandBytesAsVector(kPinSaltLength);
  record.iterations = kPinIterations;
  record.hash = HashPin(pin, record.salt, record.iterations);
  std::fill(pin.begin(), pin.end(), 0);
  const ui::HaikuKeyStoreResult result =
      ui::HaikuKeyStoreAdd(ui::kHaikuPasskeyKeyring,
                           ui::HaikuKeyPurpose::kGeneric, kPinIdentifier,
                           std::string(), SerializePin(record));
  if (result == ui::HaikuKeyStoreResult::kOk) {
    WriteLockState(lock_file, LockState());
  }
  return result;
}

// Saves `passkey`, after removing any other passkey of the same site for the
// same user: a site registering a user again replaces the old credential.
ui::HaikuKeyStoreResult SavePasskey(Passkey passkey,
                                    std::vector<std::string> replaced) {
  ui::HaikuKeyStoreResult result = ui::HaikuKeyStoreAdd(
      ui::kHaikuPasskeyKeyring, ui::HaikuKeyPurpose::kWeb,
      passkey.Identifier(), passkey.rp_id, SerializePasskey(passkey));
  if (result != ui::HaikuKeyStoreResult::kOk) {
    return result;
  }
  for (const std::string& identifier : replaced) {
    ui::HaikuKeyStoreRemove(ui::kHaikuPasskeyKeyring, identifier);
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
        FROM_HERE, base::BindOnce(&ReadStore),
        base::BindOnce(
            [](device::CtapGetAssertionRequest request,
               GetPlatformCredentialInfoForRequestCallback callback,
               Snapshot snapshot) {
              std::vector<device::DiscoverableCredentialMetadata> creds;
              for (const Passkey& passkey :
                   Matching(snapshot.passkeys, request)) {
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
  static std::vector<Passkey> Matching(
      const std::vector<Passkey>& passkeys,
      const device::CtapGetAssertionRequest& request) {
    std::vector<Passkey> out;
    for (const Passkey& passkey : passkeys) {
      if (passkey.rp_id != request.rp_id) {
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
    get_request_.reset();
    get_callback_.Reset();
    candidates_.clear();
    pin_.reset();
  }

  void ReadStoreThen(base::OnceCallback<void(Snapshot)> next) {
    StoreTaskRunner()->PostTaskAndReplyWithResult(
        FROM_HERE, base::BindOnce(&ReadStore), std::move(next));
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
    for (const Passkey& passkey : snapshot.passkeys) {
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
        replaced_.push_back(passkey.Identifier());
      }
    }
    if (!snapshot.pin) {
      AskNewPin();
      return;
    }
    pin_ = std::move(snapshot.pin);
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
      Fail();
      return;
    }
    StoreTaskRunner()->PostTaskAndReplyWithResult(
        FROM_HERE, base::BindOnce(&SetPin, lock_file_, std::move(pin)),
        base::BindOnce(&HaikuPasskeyAuthenticator::OnPinSet,
                       weak_factory_.GetWeakPtr()));
  }

  void OnPinSet(ui::HaikuKeyStoreResult result) {
    if (result != ui::HaikuKeyStoreResult::kOk) {
      NoticeThenFail(NoticeFor(result));
      return;
    }
    // Setting the PIN just now is the user verification.
    CreatePasskey(0);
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
    if (!accepted || !pin_) {
      Fail();
      return;
    }
    StoreTaskRunner()->PostTaskAndReplyWithResult(
        FROM_HERE, base::BindOnce(&VerifyPin, lock_file_, *pin_, std::move(pin)),
        base::BindOnce(&HaikuPasskeyAuthenticator::OnPinChecked,
                       weak_factory_.GetWeakPtr(), account));
  }

  void OnPinChecked(int account, VerifyResult result) {
    if (result.ok) {
      if (make_request_) {
        CreatePasskey(account);
      } else {
        Sign(account);
      }
      return;
    }
    if (result.locked_minutes > 0) {
      NoticeThenFail(ui::HaikuPasskeyPrompt::Kind::kLocked,
                     result.locked_minutes);
      return;
    }
    AskPinUnlessLocked(/*wrong_pin=*/true, result.tries_left, 0);
  }

  void CreatePasskey(int) {
    const device::CtapMakeCredentialRequest& request = *make_request_;
    crypto::keypair::PrivateKey key =
        crypto::keypair::PrivateKey::GenerateEcP256();
    Passkey passkey;
    passkey.rp_id = request.rp.id;
    passkey.rp_name = request.rp.name.value_or("");
    passkey.user_id = request.user.id;
    passkey.user_name = request.user.name.value_or("");
    passkey.display_name = request.user.display_name.value_or("");
    passkey.credential_id = crypto::RandBytesAsVector(kCredentialIdLength);
    passkey.private_key = key.ToPrivateKeyInfo();
    passkey.created =
        static_cast<int64_t>(base::Time::Now().InSecondsFSinceUnixEpoch());

    std::unique_ptr<device::PublicKey> public_key =
        device::PublicKey::FromRawP256UncompressedPoint(
            kEs256, key.ToUncompressedX962Point());
    if (!public_key) {
      NoticeThenFail(ui::HaikuPasskeyPrompt::Kind::kFailed);
      return;
    }
    device::AttestedCredentialData credential_data(
        kAaguid, passkey.credential_id, std::move(public_key));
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

    StoreTaskRunner()->PostTaskAndReplyWithResult(
        FROM_HERE,
        base::BindOnce(&SavePasskey, std::move(passkey), std::move(replaced_)),
        base::BindOnce(&HaikuPasskeyAuthenticator::OnSaved,
                       weak_factory_.GetWeakPtr(), std::move(response)));
  }

  void OnSaved(device::AuthenticatorMakeCredentialResponse response,
               ui::HaikuKeyStoreResult result) {
    if (result != ui::HaikuKeyStoreResult::kOk) {
      NoticeThenFail(NoticeFor(result));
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
    candidates_ = Matching(snapshot.passkeys, *get_request_);
    if (candidates_.empty()) {
      NoticeThenFail(
          ui::HaikuPasskeyPrompt::Kind::kNoPasskey, 0,
          MakeCredentialStatus::kUserConsentDenied,
          GetAssertionStatus::kUserConsentButCredentialNotRecognized);
      return;
    }
    if (!snapshot.pin) {
      // Passkeys without a PIN: the PIN record was removed by something
      // other than the Passkeys window (which deletes both). Setting a new
      // PIN here would let anyone use them.
      NoticeThenFail(ui::HaikuPasskeyPrompt::Kind::kFailed);
      return;
    }
    pin_ = std::move(snapshot.pin);
    AskPin(/*wrong_pin=*/false, 0);
  }

  void Sign(int account) {
    if (account < 0 || static_cast<size_t>(account) >= candidates_.size()) {
      account = 0;
    }
    const Passkey& passkey = candidates_[account];
    const device::CtapGetAssertionRequest& request = *get_request_;
    std::optional<crypto::keypair::PrivateKey> key =
        crypto::keypair::PrivateKey::FromPrivateKeyInfo(passkey.private_key);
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
  std::vector<std::string> replaced_;
  std::optional<device::CtapGetAssertionRequest> get_request_;
  GetAssertionCallback get_callback_;
  std::vector<Passkey> candidates_;
  std::optional<PinRecord> pin_;

  // Invalidated by Cancel(): replies to work in flight are dropped.
  base::WeakPtrFactory<HaikuPasskeyAuthenticator> weak_factory_{this};
  // For GetWeakPtr(), which outlives a Cancel().
  base::WeakPtrFactory<HaikuPasskeyAuthenticator> self_factory_{this};
};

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
