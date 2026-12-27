#!/usr/bin/env python3
"""Passkeys: R Chromium's own platform authenticator for WebAuthn.

There was nothing on Haiku for a WebAuthn request to reach -- no platform
authenticator, and a HID service that finds no security keys -- and the
request then waited for ever, so port-content.py used to switch WebAuthn off
altogether. This wires in content/shell/browser/haiku_passkeys.cc (from
port/files): a platform authenticator whose keys live in the Haiku KeyStore
and whose user verification is an R Chromium PIN.

- content/shell: the sources, their deps, and
  ShellContentBrowserClient::GetWebAuthenticationRequestDelegate(), which
  hands each request a HaikuPasskeyRequestDelegate. That delegate adds the
  authenticator and ends at once (NotAllowedError) a request nothing here can
  serve.
- content/browser/webauth: isUserVerifyingPlatformAuthenticatorAvailable()
  says true on Haiku, and isConditionalMediationAvailable() false -- there is
  no passkey list in a page's sign-in field, so sites should offer a button;
  getClientCapabilities() has no conditionalCreate either.
- content/public/browser/web_authentication_delegate.cc: resident
  (discoverable) credentials are supported -- without that, content refuses
  every passkey before an authenticator sees it.
- content/child/runtime_features.cc: takes out the "WebAuth" off switch an
  earlier port-content.py put in, on a tree ported before this script.

Usage: port-shell-passkeys.py <chromium src>. Idempotent. After
port-shell-extensions.py, whose BUILD.gn block it anchors next to.
"""
import sys

src = sys.argv[1]


def patch(path, marker, edits):
    full = "%s/%s" % (src, path)
    s = open(full).read()
    if marker in s:
        print("  %s: already applied" % path)
        return
    for old, new in edits:
        n = s.count(old)
        if n != 1:
            print("  %s: DRIFTED (%r found %d times)" % (path, old[:70], n))
            sys.exit(1)
        s = s.replace(old, new, 1)
    open(full, "w").write(s)
    print("  %s: patched" % path)


patch("content/shell/BUILD.gn", "haiku_passkeys.cc", [
    ('        "browser/haiku_download_ui.h",\n',
     '        "browser/haiku_download_ui.h",\n'
     '        "browser/haiku_passkeys.cc",\n'
     '        "browser/haiku_passkeys.h",\n'),
    ('      "//extensions/renderer",\n    ]\n  }\n',
     '      "//extensions/renderer",\n    ]\n  }\n'
     '\n'
     '  if (is_haiku) {\n'
     '    # R Chromium passkeys (browser/haiku_passkeys.cc).\n'
     '    deps += [\n'
     '      "//crypto",\n'
     '      "//device/fido",\n'
     '      "//third_party/boringssl",\n'
     '    ]\n'
     '  }\n'),
])

patch("content/shell/browser/shell_content_browser_client.h",
      "GetWebAuthenticationRequestDelegate", [
    ('  std::string GetUserAgent() override;\n#if BUILDFLAG(IS_HAIKU)\n',
     '  std::string GetUserAgent() override;\n#if BUILDFLAG(IS_HAIKU)\n'
     '  // R Chromium passkeys (haiku_passkeys.h).\n'
     '  std::unique_ptr<AuthenticatorRequestClientDelegate>\n'
     '  GetWebAuthenticationRequestDelegate(\n'
     '      RenderFrameHost* render_frame_host) override;\n'),
])

patch("content/shell/browser/shell_content_browser_client.cc",
      "HaikuPasskeyRequestDelegate", [
    ('#include "content/shell/browser/shell.h"\n',
     '#include "content/shell/browser/shell.h"\n'
     '#if BUILDFLAG(IS_HAIKU)\n'
     '#include "content/public/browser/browser_context.h"\n'
     '#include "content/public/browser/render_frame_host.h"\n'
     '#include "content/shell/browser/haiku_passkeys.h"\n'
     '#endif\n'),
    ('bool ShellContentBrowserClient::HandleExternalProtocol(\n',
     '// R Chromium passkeys: the built-in platform authenticator, keys in the\n'
     '// Haiku KeyStore, the PIN lock state in the profile.\n'
     'std::unique_ptr<AuthenticatorRequestClientDelegate>\n'
     'ShellContentBrowserClient::GetWebAuthenticationRequestDelegate(\n'
     '    RenderFrameHost* render_frame_host) {\n'
     '  return std::make_unique<HaikuPasskeyRequestDelegate>(\n'
     '      render_frame_host->GetBrowserContext()->GetPath());\n'
     '}\n'
     '\n'
     'bool ShellContentBrowserClient::HandleExternalProtocol(\n'),
])

patch("content/browser/webauth/authenticator_common_impl.cc",
      "R Chromium passkeys", [
    ('#elif BUILDFLAG(IS_WIN) || BUILDFLAG(IS_CHROMEOS)\n'
     '  IsUVPlatformAuthenticatorAvailable(std::move(uma_decorated_callback));\n'
     '#else\n',
     '#elif BUILDFLAG(IS_WIN) || BUILDFLAG(IS_CHROMEOS)\n'
     '  IsUVPlatformAuthenticatorAvailable(std::move(uma_decorated_callback));\n'
     '#elif BUILDFLAG(IS_HAIKU)\n'
     '  // R Chromium passkeys (content/shell/browser/haiku_passkeys.cc): always\n'
     '  // there, verifying the user with the R Chromium PIN.\n'
     '  std::move(uma_decorated_callback).Run(true);\n'
     '#else\n'),
    ('  // Desktop Chrome can always show GPM passkeys through conditional mediation.\n'
     '  std::move(callback).Run(true);\n',
     '#if BUILDFLAG(IS_HAIKU)\n'
     '  // R Chromium passkeys have no list in the sign-in field to offer them\n'
     '  // from, so sites should ask with a button (a modal request) instead.\n'
     '  std::move(callback).Run(false);\n'
     '#else\n'
     '  // Desktop Chrome can always show GPM passkeys through conditional mediation.\n'
     '  std::move(callback).Run(true);\n'
     '#endif\n'),
])

# getClientCapabilities(): no conditionalCreate.
patch("content/browser/webauth/authenticator_common_impl.cc",
      "never upgrade a saved password", [
    ('  barrier_callback.Run(\n'
     '      MakeCapability(client_capabilities::kConditionalCreate, true));\n',
     '  // R Chromium passkeys never upgrade a saved password by themselves.\n'
     '  barrier_callback.Run(MakeCapability(\n'
     '      client_capabilities::kConditionalCreate, !BUILDFLAG(IS_HAIKU)));\n'),
])

patch("content/public/browser/web_authentication_delegate.cc",
      "R Chromium passkeys", [
    ('bool WebAuthenticationDelegate::SupportsResidentKeys(\n'
     '    RenderFrameHost* render_frame_host) {\n'
     '#if !BUILDFLAG(IS_ANDROID)\n',
     'bool WebAuthenticationDelegate::SupportsResidentKeys(\n'
     '    RenderFrameHost* render_frame_host) {\n'
     '#if BUILDFLAG(IS_HAIKU)\n'
     '  // R Chromium passkeys are discoverable credentials.\n'
     '  return true;\n'
     '#elif !BUILDFLAG(IS_ANDROID)\n'),
    ('  }\n#endif  // !BUILDFLAG(IS_ANDROID)\n  return false;\n}\n\n'
     'bool WebAuthenticationDelegate::IsFocused(',
     '  }\n#endif  // !BUILDFLAG(IS_ANDROID)\n#if !BUILDFLAG(IS_HAIKU)\n'
     '  return false;\n#endif\n}\n\n'
     'bool WebAuthenticationDelegate::IsFocused('),
])

# The WebAuthn off switch port-content.py added before there was an
# authenticator.
path = "%s/content/child/runtime_features.cc" % src
s = open(path).read()
off = ('#if BUILDFLAG(IS_HAIKU)\n'
       '  // No authenticator exists on this platform, and the API claims one\n'
       '  // does: sites offer a passkey and then wait for a promise that never\n'
       '  // settles. Taking the feature away removes window.PublicKeyCredential,\n'
       '  // which is what they feature-detect.\n'
       '  WebRuntimeFeatures::EnableFeatureFromString("WebAuth", false);\n'
       '#endif\n'
       '\n')
if off in s:
    open(path, "w").write(s.replace(off, "", 1))
    print("  content/child/runtime_features.cc: WebAuth switched back on")
else:
    print("  content/child/runtime_features.cc: WebAuth already on")
