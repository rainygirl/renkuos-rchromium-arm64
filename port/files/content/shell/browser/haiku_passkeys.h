// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CONTENT_SHELL_BROWSER_HAIKU_PASSKEYS_H_
#define CONTENT_SHELL_BROWSER_HAIKU_PASSKEYS_H_

// R Chromium's passkeys: a platform authenticator for WebAuthn on Haiku.
//
// Haiku has no platform authenticator and the HID service here finds no
// security keys, so content_shell had nothing to send a WebAuthn request to,
// and the request then waited for ever. This is a built-in one, after the
// macOS Touch ID authenticator: discoverable ES256 (P-256) credentials with
// "none" attestation, the private keys in the Haiku KeyStore (keyring "R
// Chromium passkeys"), and user verification by an R Chromium PIN asked for
// in a native dialog each time a passkey is made or used. Each private key
// is sealed (AES-256-GCM) with a key derived from the PIN, which is never
// kept; only a verifier derived from it is (haiku_passkeys.cc, "What is in
// the keyring").
//
// Everything runs in the browser process: the renderer never sees a key.

#include <memory>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "content/public/browser/authenticator_request_client_delegate.h"
#include "device/fido/fido_request_handler_base.h"

namespace device {
class FidoAuthenticator;
class FidoDiscoveryBase;
}  // namespace device

namespace content {

// Wires Menu -> Passkeys... -> Change PIN... to this file. UI thread, once.
void HaikuPasskeysInit();

// One per WebAuthn request (ShellContentBrowserClient hands it out). Adds the
// passkey authenticator to the request, and makes a request that nothing can
// serve fail at once with NotAllowedError instead of waiting for its timeout.
class HaikuPasskeyRequestDelegate : public AuthenticatorRequestClientDelegate {
 public:
  explicit HaikuPasskeyRequestDelegate(const base::FilePath& profile_dir);
  ~HaikuPasskeyRequestDelegate() override;

  HaikuPasskeyRequestDelegate(const HaikuPasskeyRequestDelegate&) = delete;
  HaikuPasskeyRequestDelegate& operator=(const HaikuPasskeyRequestDelegate&) =
      delete;

  // AuthenticatorRequestClientDelegate:
  void SetUIPresentation(UIPresentation ui_presentation) override;
  void RegisterActionCallbacks(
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
          request_ble_permission_callback) override;
  std::vector<std::unique_ptr<device::FidoDiscoveryBase>>
  CreatePlatformDiscoveries() override;
  void StartObserving(device::FidoRequestHandlerBase* request_handler) override;
  void StopObserving(device::FidoRequestHandlerBase* request_handler) override;
  void OnTransportAvailabilityEnumerated(
      device::FidoRequestHandlerBase::TransportAvailabilityInfo data) override;
  void FidoAuthenticatorAdded(
      const device::FidoAuthenticator& authenticator) override;

 private:
  bool IsConditional() const;
  void CancelRequest();

  const base::FilePath profile_dir_;
  UIPresentation ui_presentation_ = UIPresentation::kModal;
  base::OnceClosure cancel_callback_;
  bool authenticator_added_ = false;
  base::ScopedObservation<device::FidoRequestHandlerBase,
                          device::FidoRequestHandlerBase::Observer>
      request_handler_observation_{this};
  base::WeakPtrFactory<HaikuPasskeyRequestDelegate> weak_factory_{this};
};

}  // namespace content

#endif  // CONTENT_SHELL_BROWSER_HAIKU_PASSKEYS_H_
