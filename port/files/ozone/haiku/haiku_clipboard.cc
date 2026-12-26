// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ui/ozone/platform/haiku/haiku_clipboard.h"

#include <stdlib.h>

#include <string_view>
#include <utility>
#include <vector>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/no_destructor.h"
#include "base/strings/string_split.h"
#include "base/synchronization/lock.h"
#include "ui/base/clipboard/clipboard_buffer.h"
#include "ui/ozone/platform/haiku/haiku_shim.h"

namespace ui {

namespace {

// Where the watcher thread's notice goes. The shim's handler is a plain
// function, so the instance and its thread are kept here.
struct WatcherTarget {
  base::Lock lock;
  scoped_refptr<base::SingleThreadTaskRunner> task_runner;
  base::RepeatingClosure on_changed;
};

WatcherTarget& GetWatcherTarget() {
  static base::NoDestructor<WatcherTarget> target;
  return *target;
}

// Chromium writes text under X11 target names too ("UTF8_STRING", "TEXT",
// "STRING"); Haiku applications look for MIME types only.
bool IsMimeType(std::string_view type) {
  return type.find('/') != std::string_view::npos;
}

}  // namespace

HaikuClipboard::HaikuClipboard()
    : ui_task_runner_(base::SingleThreadTaskRunner::GetCurrentDefault()) {
  {
    WatcherTarget& target = GetWatcherTarget();
    base::AutoLock lock(target.lock);
    target.task_runner = ui_task_runner_;
    target.on_changed = base::BindRepeating(
        &HaikuClipboard::OnClipboardChanged, weak_factory_.GetWeakPtr());
  }
  haiku_shim::HaikuShimClipboardWatch(
      &HaikuClipboard::OnClipboardChangedOnWatcherThread);
}

HaikuClipboard::~HaikuClipboard() {
  WatcherTarget& target = GetWatcherTarget();
  base::AutoLock lock(target.lock);
  target.task_runner = nullptr;
  target.on_changed.Reset();
}

// static
void HaikuClipboard::OnClipboardChangedOnWatcherThread() {
  WatcherTarget& target = GetWatcherTarget();
  base::AutoLock lock(target.lock);
  if (target.task_runner && !target.on_changed.is_null()) {
    target.task_runner->PostTask(FROM_HERE, target.on_changed);
  }
}

void HaikuClipboard::OnClipboardChanged() {
  if (!data_changed_callback_.is_null()) {
    data_changed_callback_.Run(ClipboardBuffer::kCopyPaste);
  }
}

void HaikuClipboard::OfferClipboardData(ClipboardBuffer buffer,
                                        const DataMap& data_map) {
  if (buffer != ClipboardBuffer::kCopyPaste) {
    return;
  }
  std::vector<const char*> types;
  std::vector<const void*> data;
  std::vector<size_t> sizes;
  for (const auto& [type, bytes] : data_map) {
    if (!bytes || !IsMimeType(type)) {
      continue;
    }
    types.push_back(type.c_str());
    data.push_back(bytes->as_vector().data());
    sizes.push_back(bytes->as_vector().size());
  }
  written_count_ = haiku_shim::HaikuShimClipboardWrite(
      static_cast<int>(types.size()), types.data(), data.data(), sizes.data());
  OnClipboardChanged();
}

void HaikuClipboard::RequestClipboardData(ClipboardBuffer buffer,
                                          const std::string& mime_type,
                                          RequestDataClosure callback) {
  if (buffer != ClipboardBuffer::kCopyPaste) {
    std::move(callback).Run(nullptr);
    return;
  }
  size_t size = 0;
  void* bytes = haiku_shim::HaikuShimClipboardRead(mime_type.c_str(), &size);
  // Chromium may ask for a parameterised type ("text/plain;charset=utf-8");
  // Haiku applications put plain "text/plain".
  const size_t separator = mime_type.find(';');
  if (bytes == nullptr && separator != std::string::npos) {
    bytes = haiku_shim::HaikuShimClipboardRead(
        mime_type.substr(0, separator).c_str(), &size);
  }
  if (bytes == nullptr) {
    std::move(callback).Run(nullptr);
    return;
  }
  // SAFETY: the shim hands back `size` bytes.
  auto result = base::MakeRefCounted<base::RefCountedBytes>(
      UNSAFE_BUFFERS(base::span(static_cast<const uint8_t*>(bytes), size)));
  free(bytes);
  std::move(callback).Run(result);
}

void HaikuClipboard::GetAvailableMimeTypes(ClipboardBuffer buffer,
                                           GetMimeTypesClosure callback) {
  std::vector<std::string> mime_types;
  if (buffer == ClipboardBuffer::kCopyPaste) {
    size_t size = 0;
    if (char* list = haiku_shim::HaikuShimClipboardTypes(&size)) {
      // SAFETY: the shim hands back `size` bytes.
      const std::string_view all = UNSAFE_BUFFERS(std::string_view(list, size));
      for (std::string_view type :
           base::SplitStringPiece(all, std::string_view("\0", 1),
                                  base::KEEP_WHITESPACE,
                                  base::SPLIT_WANT_NONEMPTY)) {
        mime_types.emplace_back(type);
      }
      free(list);
    }
  }
  std::move(callback).Run(mime_types);
}

void HaikuClipboard::IsSelectionOwner(ClipboardBuffer buffer,
                                      IsSelectionOwnerClosure callback) {
  std::move(callback).Run(buffer == ClipboardBuffer::kCopyPaste &&
                          written_count_ != 0 &&
                          haiku_shim::HaikuShimClipboardCount() ==
                              written_count_);
}

void HaikuClipboard::SetClipboardDataChangedCallback(
    ClipboardDataChangedCallback callback) {
  data_changed_callback_ = std::move(callback);
}

bool HaikuClipboard::IsSelectionBufferAvailable() const {
  return false;
}

}  // namespace ui
