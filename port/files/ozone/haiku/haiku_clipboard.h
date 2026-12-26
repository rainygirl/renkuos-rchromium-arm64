// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef UI_OZONE_PLATFORM_HAIKU_HAIKU_CLIPBOARD_H_
#define UI_OZONE_PLATFORM_HAIKU_HAIKU_CLIPBOARD_H_

#include <string>

#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/task/single_thread_task_runner.h"
#include "ui/ozone/public/platform_clipboard.h"

namespace ui {

// PlatformClipboard on Haiku's be_clipboard, through the shim
// (HaikuShimClipboard*), so that what is copied in a page can be pasted in
// other applications and the other way round. Without it Chromium kept a
// clipboard of its own that nothing else could see.
//
// be_clipboard is synchronous, so every callback runs before the call
// returns. Haiku has no primary selection: only kCopyPaste is supported.
class HaikuClipboard : public PlatformClipboard {
 public:
  HaikuClipboard();
  HaikuClipboard(const HaikuClipboard&) = delete;
  HaikuClipboard& operator=(const HaikuClipboard&) = delete;
  ~HaikuClipboard() override;

  // PlatformClipboard:
  void OfferClipboardData(ClipboardBuffer buffer,
                          const DataMap& data_map) override;
  void RequestClipboardData(ClipboardBuffer buffer,
                            const std::string& mime_type,
                            RequestDataClosure callback) override;
  void GetAvailableMimeTypes(ClipboardBuffer buffer,
                             GetMimeTypesClosure callback) override;
  void IsSelectionOwner(ClipboardBuffer buffer,
                        IsSelectionOwnerClosure callback) override;
  void SetClipboardDataChangedCallback(
      ClipboardDataChangedCallback callback) override;
  bool IsSelectionBufferAvailable() const override;

 private:
  // On the UI thread, after any change to the clipboard.
  void OnClipboardChanged();
  // On the shim's watcher thread.
  static void OnClipboardChangedOnWatcherThread();

  ClipboardDataChangedCallback data_changed_callback_;
  // The clipboard's count after our last write; while the system count is
  // still this, the data on it is ours.
  unsigned int written_count_ = 0;
  scoped_refptr<base::SingleThreadTaskRunner> ui_task_runner_;
  base::WeakPtrFactory<HaikuClipboard> weak_factory_{this};
};

}  // namespace ui

#endif  // UI_OZONE_PLATFORM_HAIKU_HAIKU_CLIPBOARD_H_
