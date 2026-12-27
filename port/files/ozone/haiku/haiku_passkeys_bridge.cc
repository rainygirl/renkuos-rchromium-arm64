// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ui/ozone/platform/haiku/haiku_passkeys_bridge.h"

#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <map>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "base/task/single_thread_task_runner.h"
#include "base/thread_annotations.h"
#include "ui/ozone/platform/haiku/haiku_shim.h"

namespace ui {

const char kHaikuPasskeyKeyring[] = HAIKU_SHIM_PASSKEY_KEYRING;

HaikuPasskeyPrompt::HaikuPasskeyPrompt() = default;
HaikuPasskeyPrompt::HaikuPasskeyPrompt(const HaikuPasskeyPrompt&) = default;
HaikuPasskeyPrompt::~HaikuPasskeyPrompt() = default;

namespace {

HaikuKeyStoreResult ToResult(int shim_result) {
  switch (shim_result) {
    case haiku_shim::kShimKeyStoreOk:
      return HaikuKeyStoreResult::kOk;
    case haiku_shim::kShimKeyStoreDenied:
      return HaikuKeyStoreResult::kDenied;
    default:
      return HaikuKeyStoreResult::kFailed;
  }
}

uint32_t ReadLength(base::span<const uint8_t> p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

struct PendingPrompt {
  scoped_refptr<base::SingleThreadTaskRunner> task_runner;
  HaikuPasskeyPromptCallback callback;
};

struct PromptTable {
  base::Lock lock;
  int next_id GUARDED_BY(lock) = 1;
  std::map<int, PendingPrompt> pending GUARDED_BY(lock);
};

PromptTable& Prompts() {
  static base::NoDestructor<PromptTable> table;
  return *table;
}

// Runs on the dialog's own thread.
void OnShimPrompt(int id, bool accepted, const char* pin, int account) {
  PendingPrompt prompt;
  {
    PromptTable& table = Prompts();
    base::AutoLock guard(table.lock);
    auto it = table.pending.find(id);
    if (it == table.pending.end()) {
      return;
    }
    prompt = std::move(it->second);
    table.pending.erase(it);
  }
  prompt.task_runner->PostTask(
      FROM_HERE, base::BindOnce(std::move(prompt.callback), accepted,
                                std::string(pin != nullptr ? pin : ""),
                                account));
}

int ShimKind(HaikuPasskeyPrompt::Kind kind) {
  switch (kind) {
    case HaikuPasskeyPrompt::Kind::kSetPin:
      return haiku_shim::kShimPasskeySetPin;
    case HaikuPasskeyPrompt::Kind::kCreate:
      return haiku_shim::kShimPasskeyCreate;
    case HaikuPasskeyPrompt::Kind::kGet:
      return haiku_shim::kShimPasskeyGet;
    case HaikuPasskeyPrompt::Kind::kNoPasskey:
      return haiku_shim::kShimPasskeyNoPasskey;
    case HaikuPasskeyPrompt::Kind::kExcluded:
      return haiku_shim::kShimPasskeyExcluded;
    case HaikuPasskeyPrompt::Kind::kLocked:
      return haiku_shim::kShimPasskeyLocked;
    case HaikuPasskeyPrompt::Kind::kDenied:
      return haiku_shim::kShimPasskeyDenied;
    case HaikuPasskeyPrompt::Kind::kFailed:
      return haiku_shim::kShimPasskeyFailed;
    case HaikuPasskeyPrompt::Kind::kChangePin:
      return haiku_shim::kShimPasskeyChangePin;
    case HaikuPasskeyPrompt::Kind::kPinChanged:
      return haiku_shim::kShimPasskeyPinChanged;
    case HaikuPasskeyPrompt::Kind::kNoPin:
      return haiku_shim::kShimPasskeyNoPin;
  }
  return haiku_shim::kShimPasskeyFailed;
}

struct ChangePinTarget {
  base::Lock lock;
  scoped_refptr<base::SingleThreadTaskRunner> task_runner GUARDED_BY(lock);
  base::RepeatingClosure callback GUARDED_BY(lock);
};

ChangePinTarget& GetChangePinTarget() {
  static base::NoDestructor<ChangePinTarget> target;
  return *target;
}

// Runs on the Passkeys window's thread.
void OnShimChangePin() {
  ChangePinTarget& target = GetChangePinTarget();
  base::AutoLock guard(target.lock);
  if (target.task_runner && target.callback) {
    target.task_runner->PostTask(FROM_HERE, target.callback);
  }
}

}  // namespace

HaikuKeyStoreResult HaikuKeyStoreReadAll(
    const std::string& keyring,
    std::vector<HaikuKeyStoreEntry>* entries) {
  entries->clear();
  void* buffer = nullptr;
  size_t size = 0;
  const int result =
      haiku_shim::HaikuShimKeyStoreReadAll(keyring.c_str(), &buffer, &size);
  if (result != haiku_shim::kShimKeyStoreOk) {
    free(buffer);
    return ToResult(result);
  }
  if (buffer == nullptr) {
    return HaikuKeyStoreResult::kOk;
  }
  // SAFETY: the shim hands back `size` bytes at `buffer`.
  base::span<uint8_t> all =
      UNSAFE_BUFFERS(base::span(static_cast<uint8_t*>(buffer), size));
  base::span<const uint8_t> rest = all;
  while (rest.size() >= 4) {
    const uint32_t id_length = ReadLength(rest);
    rest = rest.subspan(4u);
    if (id_length > rest.size()) {
      break;
    }
    HaikuKeyStoreEntry entry;
    entry.identifier.assign(rest.begin(), rest.begin() + id_length);
    rest = rest.subspan(id_length);
    if (rest.size() < 4) {
      break;
    }
    const uint32_t data_length = ReadLength(rest);
    rest = rest.subspan(4u);
    if (data_length > rest.size()) {
      break;
    }
    entry.data.assign(rest.begin(), rest.begin() + data_length);
    rest = rest.subspan(data_length);
    entries->push_back(std::move(entry));
  }
  // The private keys went through this buffer.
  std::ranges::fill(all, 0);
  free(buffer);
  return HaikuKeyStoreResult::kOk;
}

HaikuKeyStoreResult HaikuKeyStoreAdd(const std::string& keyring,
                                     HaikuKeyPurpose purpose,
                                     const std::string& identifier,
                                     const std::string& secondary_identifier,
                                     const std::vector<uint8_t>& data) {
  return ToResult(haiku_shim::HaikuShimKeyStoreAdd(
      keyring.c_str(),
      purpose == HaikuKeyPurpose::kWeb ? haiku_shim::kShimKeyPurposeWeb
                                       : haiku_shim::kShimKeyPurposeGeneric,
      identifier.c_str(), secondary_identifier.c_str(), data.data(),
      data.size()));
}

HaikuKeyStoreResult HaikuKeyStoreRemove(const std::string& keyring,
                                        const std::string& identifier) {
  return ToResult(haiku_shim::HaikuShimKeyStoreRemove(keyring.c_str(),
                                                      identifier.c_str()));
}

int HaikuPasskeyPromptShow(const HaikuPasskeyPrompt& prompt,
                           HaikuPasskeyPromptCallback callback) {
  int id;
  {
    PromptTable& table = Prompts();
    base::AutoLock guard(table.lock);
    id = table.next_id++;
    table.pending[id] = PendingPrompt{
        base::SingleThreadTaskRunner::GetCurrentDefault(), std::move(callback)};
  }
  std::vector<const char*> accounts;
  for (const std::string& account : prompt.accounts) {
    accounts.push_back(account.c_str());
  }
  haiku_shim::PasskeyPrompt shim_prompt = {};
  shim_prompt.kind = ShimKind(prompt.kind);
  shim_prompt.rp_id = prompt.rp_id.c_str();
  shim_prompt.user_name = prompt.user_name.c_str();
  shim_prompt.accounts = accounts.empty() ? nullptr : accounts.data();
  shim_prompt.account_count = static_cast<int>(accounts.size());
  shim_prompt.wrong_pin = prompt.wrong_pin;
  shim_prompt.tries_left = prompt.tries_left;
  shim_prompt.minutes = prompt.minutes;
  shim_prompt.min_pin_length = prompt.min_pin_length;
  haiku_shim::HaikuShimPasskeyPrompt(id, &shim_prompt, &OnShimPrompt);
  return id;
}

void HaikuPasskeyPromptClose(int id) {
  {
    PromptTable& table = Prompts();
    base::AutoLock guard(table.lock);
    if (table.pending.erase(id) == 0) {
      return;
    }
  }
  haiku_shim::HaikuShimPasskeyPromptClose(id);
}

void HaikuPasskeySetChangePinCallback(base::RepeatingClosure callback) {
  ChangePinTarget& target = GetChangePinTarget();
  {
    base::AutoLock guard(target.lock);
    target.task_runner = base::SingleThreadTaskRunner::GetCurrentDefault();
    target.callback = std::move(callback);
  }
  haiku_shim::HaikuShimSetPasskeyChangePinHandler(&OnShimChangePin);
}

}  // namespace ui
