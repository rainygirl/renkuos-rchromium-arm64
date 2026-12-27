// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Built with the same gcc that built libbe, not with Chromium's clang. See
// haiku_shim.h for why the BeAPI subclasses cannot live inside Chromium.
//
// The native toolbar is drawn with BControlLook (the same primitives the rest
// of Haiku draws its arrows and button frames with) rather than with BButtons
// carrying bitmaps, so it follows the user's colour scheme and decorator and
// needs no icon artwork. This matches the x86 port (rchromium-native-x86,
// chromium87_overlay/ozone/haiku_beapi_views.cc); the two were converged on
// this style by user decision on 2026-09-13.

#include "haiku_shim.h"

#include <Alert.h>
#include <Application.h>
#include <Button.h>
#include <Clipboard.h>
#include <Entry.h>
#include <ListView.h>
#include <Looper.h>
#include <Mime.h>
#include <Roster.h>
#include <Node.h>
#include <NodeInfo.h>
#include <Autolock.h>
#include <Bitmap.h>
#include <ControlLook.h>
#include <Font.h>
#include <Directory.h>
#include <File.h>
#include <FindDirectory.h>
#include <Input.h>
#include <InterfaceDefs.h>
#include <Key.h>
#include <KeyStore.h>
#include <LayoutBuilder.h>
#include <ListItem.h>
#include <Locker.h>
#include <MenuItem.h>
#include <Message.h>
#include <MessageFilter.h>
#include <Messenger.h>
#include <OS.h>
#include <OutlineListView.h>
#include <Path.h>
#include <PopUpMenu.h>
#include <Rect.h>
#include <Screen.h>
#include <ScrollView.h>
#include <String.h>
#include <SpaceLayoutItem.h>
#include <StringView.h>
#include <StringItem.h>
#include <TextControl.h>
#include <TextView.h>
#include <View.h>
#include <Window.h>

#include <image.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

// The command line, as libroot keeps it (BApplication reads these too).
extern "C" {
extern int __libc_argc;
extern char** __libc_argv;
}

#include <algorithm>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace haiku_shim {

namespace {

// The signature app_server files this team under. It has to be a valid MIME
// type or BApplication refuses to construct.
const char kAppSignature[] = "application/x-vnd.Chromium-Ozone";

sem_id g_app_ready = -1;
bool g_app_started = false;

// The application, for one thing BApplication does not do: at system
// shutdown the registrar asks it to quit ("_shutdown_"), and the plain
// BApplication answer leaves Chromium's own windows to the registrar, which
// then waits on a browser that is still tearing down. See QuitRequested(),
// defined after ShimWindow.
class ShimApplication : public BApplication {
 public:
  ShimApplication() : BApplication(kAppSignature) {}
  bool QuitRequested();
  // Links and files from other applications; see OpenFromOtherApp().
  void ArgvReceived(int32 argc, char** argv);
  void RefsReceived(BMessage* message);
};

int32 AppThreadEntry(void*) {
  // Stack-allocated and never destroyed: Run() only returns when the
  // application quits, which for this process means the whole team is going
  // away anyway.
  ShimApplication app;
  // The constructor above sets be_app, so windows can be built from this
  // point on; callers do not have to wait for Run() to reach its loop.
  release_sem(g_app_ready);
  app.Run();
  return 0;
}

const char kContentViewName[] = "ChromiumView";

class ShimView : public BView {
 public:
  ShimView(BRect frame, Delegate* delegate)
      : BView(frame,
              kContentViewName,
              B_FOLLOW_ALL_SIDES,
              B_WILL_DRAW | B_FRAME_EVENTS | B_NAVIGABLE |
                  // compositions come here, inline, not to input_server's
                  // bottom-line window
                  B_INPUT_METHOD_AWARE),
        delegate_(delegate),
        bitmap_(NULL),
        ime_rect_valid_(false),
        location_wanted_until_(0) {
    SetViewColor(B_TRANSPARENT_COLOR);
  }

  ~ShimView() { delete bitmap_; }

  // Takes ownership of a copy of the pixels so Draw() can repaint without
  // asking the compositor for another frame.
  void SetFrontBuffer(BBitmap* bitmap) {
    delete bitmap_;
    bitmap_ = bitmap;
  }

  void Draw(BRect update) {
    if (bitmap_ != NULL) {
      DrawBitmap(bitmap_, update, update);
    }
  }

  // BWindow delivers KeyDown only to its focus view. Without taking focus
  // here, a click in the page left focus on the address field (or on no view
  // at all), so typing into a web form went nowhere.
  void AttachedToWindow() {
    BView::AttachedToWindow();
    MakeFocus(true);
  }

  void MouseDown(BPoint where) {
    MakeFocus(true);
    int32 buttons = 0;
    int32 clicks = 1;
    BMessage* msg = BView::Window()->CurrentMessage();
    if (msg != NULL) {
      msg->FindInt32("buttons", &buttons);
      msg->FindInt32("clicks", &clicks);
    }
    delegate_->OnMouseDown(where.x, where.y, modifiers(), buttons, clicks);
  }

  void MouseUp(BPoint where) {
    int32 buttons = 0;
    BMessage* msg = BView::Window()->CurrentMessage();
    if (msg != NULL) {
      msg->FindInt32("buttons", &buttons);
    }
    delegate_->OnMouseUp(where.x, where.y, modifiers(), buttons);
  }

  void MouseMoved(BPoint where, uint32 transit, const BMessage*) {
    int32 buttons = 0;
    BMessage* msg = BView::Window()->CurrentMessage();
    if (msg != NULL) {
      msg->FindInt32("buttons", &buttons);
    }
    delegate_->OnMouseMoved(where.x, where.y, modifiers(), buttons, transit);
  }

  // BView has no hook for the wheel; it arrives as a message, and without
  // this case BView::MessageReceived dropped it, so neither the wheel nor
  // two-finger scrolling moved the page. The message carries no position,
  // so the pointer is read here.
  void MessageReceived(BMessage* message) {
    if (message->what == B_MOUSE_WHEEL_CHANGED) {
      float delta_x = 0.0f;
      float delta_y = 0.0f;
      message->FindFloat("be:wheel_delta_x", &delta_x);
      message->FindFloat("be:wheel_delta_y", &delta_y);
      BPoint where;
      uint32 buttons = 0;
      GetMouse(&where, &buttons, false);
      delegate_->OnMouseWheel(where.x, where.y, modifiers(), delta_x,
                              delta_y);
      return;
    }
    if (message->what == B_INPUT_METHOD_EVENT) {
      int32 opcode = 0;
      if (message->FindInt32("be:opcode", &opcode) != B_OK) {
        return;
      }
      bool direct = false;
      if (message->FindBool("koreanime:direct", &direct) == B_OK && direct) {
        // plain key presses for views that take no input method events
        return;
      }
      if (opcode == B_INPUT_METHOD_STARTED) {
        message->FindMessenger("be:reply_to", &input_method_);
      }
      if (opcode == B_INPUT_METHOD_LOCATION_REQUEST) {
        // Answered here, on the window thread, from the last rectangle
        // Chromium pushed. That one may predate the composition the request
        // follows (the page has not drawn it yet), so the next push within
        // half a second is sent as a second answer; the method moves its
        // window to the latest one.
        location_wanted_until_ = system_time() + 500000;
        ReplyLocation();
        return;
      }
      const char* text = NULL;
      if (message->FindString("be:string", &text) != B_OK || text == NULL) {
        text = "";
      }
      bool confirmed = false;
      message->FindBool("be:confirmed", &confirmed);
      bool from_key = false;
      int key_mark = -1;
      if (message->FindBool("koreanime:key", &from_key) == B_OK) {
        key_mark = from_key ? 1 : 0;
      }
      delegate_->OnInputMethod(opcode, text, confirmed, key_mark);
      if (opcode == B_INPUT_METHOD_STOPPED) {
        input_method_ = BMessenger();
      }
      return;
    }
    BView::MessageReceived(message);
  }

  // Window locked. `rect` is in this view's coordinates.
  void SetInputMethodRect(BRect rect) {
    ime_rect_ = rect;
    ime_rect_valid_ = true;
    if (system_time() < location_wanted_until_) {
      ReplyLocation();
    }
  }

  // Window locked. The answer BTextView gives: the screen position of the
  // text's top left and the line height. BTextView adds one point per
  // character; Chromium only says where the first one is, so there is one.
  void ReplyLocation() {
    if (!ime_rect_valid_ || !input_method_.IsValid()) {
      return;
    }
    BMessage reply(B_INPUT_METHOD_EVENT);
    reply.AddInt32("be:opcode", B_INPUT_METHOD_LOCATION_REQUEST);
    reply.AddPoint("be:location_reply", ConvertToScreen(ime_rect_.LeftTop()));
    reply.AddFloat("be:height_reply", ime_rect_.Height());
    input_method_.SendMessage(&reply);
  }

  // Window locked. Asks the method to forget its composition, as BTextView
  // does when the user clicks elsewhere.
  void CancelInputMethod() {
    if (!input_method_.IsValid()) {
      return;
    }
    BMessage message(B_INPUT_METHOD_EVENT);
    message.AddInt32("be:opcode", B_INPUT_METHOD_STOPPED);
    input_method_.SendMessage(&message);
    input_method_ = BMessenger();
  }

  void KeyDown(const char* bytes, int32 numBytes) {
    char raw[2];
    ShortcutKey(&bytes, &numBytes, raw);
    delegate_->OnKey(true, bytes, numBytes, modifiers());
  }

  void KeyUp(const char* bytes, int32 numBytes) {
    char raw[2];
    ShortcutKey(&bytes, &numBytes, raw);
    delegate_->OnKey(false, bytes, numBytes, modifiers());
  }

  // With Control held the keymap hands over a control character (Control+C
  // is 0x03), which names no key, so Chromium saw no key at all. For
  // Control and Command the key goes over as its unmodified character
  // ("raw_char"), which is what Chromium makes the key code from.
  void ShortcutKey(const char** bytes, int32* numBytes, char raw[2]) {
    if ((modifiers() & (B_COMMAND_KEY | B_CONTROL_KEY)) == 0)
      return;
    BMessage* message = Window() != NULL ? Window()->CurrentMessage() : NULL;
    int32 raw_char = 0;
    if (message == NULL ||
        message->FindInt32("raw_char", &raw_char) != B_OK ||
        raw_char <= 0 || raw_char >= 0x80)
      return;
    raw[0] = static_cast<char>(raw_char);
    raw[1] = '\0';
    *bytes = raw;
    *numBytes = 1;
  }

  void FrameResized(float width, float height) {
    delegate_->OnViewResized(width, height);
  }

 private:
  Delegate* delegate_;
  BBitmap* bitmap_;
  // The input method's own messenger, from B_INPUT_METHOD_STARTED.
  BMessenger input_method_;
  // See SetInputMethodRect() and ReplyLocation().
  BRect ime_rect_;
  bool ime_rect_valid_;
  bigtime_t location_wanted_until_;
};

// ------------------------------------------------------------- native toolbar

const uint32 kMsgBack = 'rchB';
const uint32 kMsgForward = 'rchF';
const uint32 kMsgReloadStop = 'rchR';
const uint32 kMsgGo = 'rchG';
const uint32 kMsgAddBookmark = 'rchA';
const uint32 kMsgOpenBookmarks = 'rchL';
const uint32 kMsgShowBookmarks = 'rchK';
const uint32 kMsgShowHistory = 'rchH';
const uint32 kMsgShowDownloads = 'rchD';
const uint32 kMsgInstall = 'rchI';
const uint32 kMsgExtensionAction = 'rchX';
const uint32 kMsgNewWindow = 'rchN';
const uint32 kMsgAddressEdited = 'rchE';
const uint32 kMsgSuggestionPicked = 'rchP';
const uint32 kMsgSaveImage = 'rchW';
const uint32 kMsgDefaultBrowser = 'rchY';
const uint32 kMsgFocusAddress = 'rchU';
const uint32 kMsgShowPasskeys = 'rchQ';

// Haiku scales its UI by the default font size, 12 pt being 1x (RENKU's
// Retina mode sets 24 pt). The toolbar follows it, or at 2x its 30-pixel
// strip clipped the address field's text in half.
float UiScale() {
  static float scale = 0.0f;
  if (scale == 0.0f) {
    scale = be_plain_font != NULL ? be_plain_font->Size() / 12.0f : 1.0f;
    if (scale < 1.0f)
      scale = 1.0f;
  }
  return scale;
}

float ChromeHeight() { return roundf(30.0f * UiScale()); }
float ButtonSize() { return roundf(24.0f * UiScale()); }
float Padding() { return roundf(3.0f * UiScale()); }

const char kChromeViewName[] = "rchromium chrome";

class ChromeButton : public BView {
 public:
  enum class Glyph { kBack, kForward, kReload, kStop, kStar, kList, kInstall };

  ChromeButton(BRect frame, const char* name, Glyph glyph, uint32 what)
      : BView(frame, name, B_FOLLOW_LEFT | B_FOLLOW_TOP, B_WILL_DRAW),
        glyph_(glyph),
        what_(what) {
    SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
  }

  void SetGlyph(Glyph glyph) {
    if (glyph_ == glyph)
      return;
    glyph_ = glyph;
    Invalidate();
  }

  void SetEnabled(bool enabled) {
    if (enabled_ == enabled)
      return;
    enabled_ = enabled;
    Invalidate();
  }

  // Drawn pressed in while set: the star on a page that is bookmarked.
  void SetLatched(bool latched) {
    if (latched_ == latched)
      return;
    latched_ = latched;
    Invalidate();
  }

  void Draw(BRect update_rect) override {
    const rgb_color base = ui_color(B_PANEL_BACKGROUND_COLOR);
    BRect rect = Bounds();
    uint32 flags = 0;
    if (!enabled_)
      flags |= BControlLook::B_DISABLED;
    if (pressed_ || latched_)
      flags |= BControlLook::B_ACTIVATED;

    be_control_look->DrawButtonFrame(this, rect, update_rect, base, base,
                                     flags);
    be_control_look->DrawButtonBackground(this, rect, update_rect, base,
                                          flags);

    // rect has been inset by the frame and background passes; centre the
    // glyph in what is left.
    switch (glyph_) {
      case Glyph::kBack:
        DrawArrow(rect, base, flags, false);
        break;
      case Glyph::kForward:
        DrawArrow(rect, base, flags, true);
        break;
      case Glyph::kReload:
        DrawReload(rect, base, flags);
        break;
      case Glyph::kStop:
        DrawStop(rect, base, flags);
        break;
      case Glyph::kInstall:
        DrawInstall(rect, base, flags);
        break;
      case Glyph::kStar:
        DrawStar(rect, base, flags);
        break;
      case Glyph::kList:
        DrawList(rect, base, flags);
        break;
    }
  }

  void MouseDown(BPoint where) override {
    if (!enabled_)
      return;
    pressed_ = true;
    SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
    Invalidate();
  }

  void MouseUp(BPoint where) override {
    if (!pressed_)
      return;
    pressed_ = false;
    Invalidate();
    if (enabled_ && Bounds().Contains(where) && Window() != NULL)
      Window()->PostMessage(what_, Parent());
  }

 private:
  // Back and forward, as Chrome draws them: Material's "arrow_back" on the
  // 24-unit grid, a shaft from x 20 to 7.83 two units thick and a head whose
  // arms run to (12, 4) and (12, 20); forward is its mirror image.
  void DrawArrow(BRect rect, const rgb_color& base, uint32 flags,
                 bool forward) {
    PushState();
    SetHighColor(Ink(base, flags));
    SetFlags(Flags() | B_SUBPIXEL_PRECISE);
    const float box = std::min(rect.Width(), rect.Height()) * 0.9f;
    const float k = box / 24.0f;
    const BPoint origin(rect.left + (rect.Width() - box) / 2.0f,
                        rect.top + (rect.Height() - box) / 2.0f);
    auto at = [&](float x, float y) {
      return BPoint(origin.x + (forward ? 24.0f - x : x) * k, origin.y + y * k);
    };
    BPoint arrow[9] = {at(20.0f, 11.0f),  at(7.83f, 11.0f), at(13.42f, 5.41f),
                       at(12.0f, 4.0f),   at(4.0f, 12.0f),  at(12.0f, 20.0f),
                       at(13.41f, 18.59f), at(7.83f, 13.0f), at(20.0f, 13.0f)};
    FillPolygon(arrow, 9);
    PopState();
  }

  // Reload, drawn as Chrome draws it (Material's "refresh", 24-unit grid):
  // a ring of radius 6 to 8 around (12, 12) that runs clockwise from just
  // below three o'clock round to half past one, and a right-angled arrow head
  // with corners (13, 11), (20, 11) and (20, 4) closing the gap at the top
  // right. There is no BControlLook primitive for it, so it is filled here.
  void DrawReload(BRect rect, const rgb_color& base, uint32 flags) {
    PushState();
    SetHighColor(Ink(base, flags));
    SetFlags(Flags() | B_SUBPIXEL_PRECISE);

    // The 24-unit grid scaled to most of the button; the glyph itself spans
    // the middle 16 units, as large as the back and forward arrows look.
    const float box = std::min(rect.Width(), rect.Height()) * 0.9f;
    const float k = box / 24.0f;
    const BPoint origin(rect.left + (rect.Width() - box) / 2.0f,
                        rect.top + (rect.Height() - box) / 2.0f);
    auto at = [&](float x, float y) {
      return BPoint(origin.x + x * k, origin.y + y * k);
    };

    // The ring: outer edge forward, inner edge back. Screen angles grow
    // clockwise (y points down); 14 to 315 degrees leaves the gap at the
    // upper right.
    const float kFrom = 14.0f, kTo = 315.0f;
    const int kSteps = 48;
    BPoint ring[2 * (kSteps + 1)];
    for (int i = 0; i <= kSteps; i++) {
      const double a = (kFrom + (kTo - kFrom) * i / kSteps) * M_PI / 180.0;
      ring[i] = at(12.0f + 8.0f * static_cast<float>(cos(a)),
                   12.0f + 8.0f * static_cast<float>(sin(a)));
      ring[2 * kSteps + 1 - i] = at(12.0f + 6.0f * static_cast<float>(cos(a)),
                                    12.0f + 6.0f * static_cast<float>(sin(a)));
    }
    FillPolygon(ring, 2 * (kSteps + 1));

    BPoint head[3] = {at(13.0f, 11.0f), at(20.0f, 11.0f), at(20.0f, 4.0f)};
    FillPolygon(head, 3);
    PopState();
  }

  // Add-bookmark. A five-pointed star, computed rather than drawn from a
  // table so it scales with the button.
  // Install: an arrow into a tray, the usual "put this on the system" glyph.
  // Drawn rather than shipped as a bitmap so it follows the control colour
  // like every other button here.
  void DrawInstall(BRect rect, const rgb_color& base, uint32 flags) {
    const float w = rect.Width();
    const float cx = rect.left + w / 2.0f;
    const float top = rect.top + w * 0.18f;
    const float stem_bottom = rect.top + w * 0.55f;
    const float head = w * 0.17f;
    const float tray = rect.top + w * 0.78f;
    const float inset = w * 0.20f;

    SetHighColor(tint_color(base, flags == 0 ? B_DARKEN_4_TINT
                                             : B_DARKEN_MAX_TINT));
    SetPenSize(1.6f);
    StrokeLine(BPoint(cx, top), BPoint(cx, stem_bottom));
    StrokeLine(BPoint(cx - head, stem_bottom - head), BPoint(cx, stem_bottom));
    StrokeLine(BPoint(cx + head, stem_bottom - head), BPoint(cx, stem_bottom));
    StrokeLine(BPoint(rect.left + inset, tray), BPoint(rect.right - inset, tray));
    SetPenSize(1.0f);
  }

  void DrawStar(BRect rect, const rgb_color& base, uint32 flags) {
    PushState();
    // The star keeps the glyph colour when the page is bookmarked: the
    // pressed-in button already says so, and a gold star on the darker
    // pressed face could hardly be seen.
    SetHighColor(Ink(base, flags));
    const BPoint center(rect.left + rect.Width() / 2.0f,
                        rect.top + rect.Height() / 2.0f);
    // About two thirds of the button across, like the other glyphs; half
    // the button filled it edge to edge.
    const float outer = std::min(rect.Width(), rect.Height()) * 0.34f;
    const float inner = outer * 0.42f;
    BPoint points[10];
    for (int i = 0; i < 10; ++i) {
      // Start at -90 degrees so a point is at the top.
      const double angle = (-90.0 + i * 36.0) * 3.14159265358979 / 180.0;
      const float radius = (i % 2 == 0) ? outer : inner;
      points[i] = BPoint(center.x + radius * static_cast<float>(cos(angle)),
                         center.y + radius * static_cast<float>(sin(angle)));
    }
    // Filled when the page is bookmarked, an outline when it is not, as
    // other browsers do.
    if (latched_) {
      FillPolygon(points, 10);
    } else {
      SetFlags(Flags() | B_SUBPIXEL_PRECISE);
      SetLineMode(B_ROUND_CAP, B_ROUND_JOIN);
      SetPenSize(std::max(1.0f, outer * 0.14f));
      StrokePolygon(points, 10, true);
    }
    PopState();
  }

  // Open the bookmark list. Three stacked rules, the usual list glyph.
  void DrawList(BRect rect, const rgb_color& base, uint32 flags) {
    PushState();
    SetHighColor(Ink(base, flags));
    SetPenSize(2.0f);
    BRect inner = rect;
    inner.InsetBy(rect.Width() * 0.22f, rect.Height() * 0.26f);
    const float step = inner.Height() / 2.0f;
    for (int i = 0; i < 3; ++i) {
      const float y = inner.top + i * step;
      StrokeLine(BPoint(inner.left, y), BPoint(inner.right, y));
    }
    PopState();
  }

  void DrawStop(BRect rect, const rgb_color& base, uint32 flags) {
    PushState();
    SetHighColor(Ink(base, flags));
    SetPenSize(2.0f);
    BRect x = rect;
    x.InsetBy(rect.Width() * 0.28f, rect.Height() * 0.28f);
    StrokeLine(BPoint(x.left, x.top), BPoint(x.right, x.bottom));
    StrokeLine(BPoint(x.left, x.bottom), BPoint(x.right, x.top));
    PopState();
  }

  static rgb_color Ink(const rgb_color& base, uint32 flags) {
    return (flags & BControlLook::B_DISABLED) != 0
               ? tint_color(base, B_DARKEN_2_TINT)
               : tint_color(base, B_DARKEN_MAX_TINT);
  }

  Glyph glyph_;
  uint32 what_;
  bool enabled_ = false;
  bool pressed_ = false;
  bool latched_ = false;
};

// ------------------------------------------------------------------ bookmarks

struct Bookmark {
  time_t when = 0;
  std::string url;
  std::string title;
};

// Bookmarks on disk, one per line, as "<unix seconds>\t<url>\t<title>". A
// settings file rather than a BFS attribute directory, so it survives being
// copied off a BFS volume. Tabs and newlines in a title become spaces. The
// format matches the x86 port so a profile is portable between the two.
// An extension's toolbar button: its icon over a ChromeButton-style frame,
// with the badge (short text on a coloured pill) in the bottom-right corner,
// as Chrome draws it. A click posts kMsgExtensionAction with the "id".
class ActionButton : public BView {
 public:
  ActionButton(BRect frame, const char* id)
      : BView(frame, "extension action", B_FOLLOW_LEFT | B_FOLLOW_TOP,
              B_WILL_DRAW),
        id_(id != NULL ? id : "") {
    SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
  }

  ~ActionButton() override { delete icon_; }

  const std::string& id() const { return id_; }

  // `argb`: width*height non-premultiplied 0xAARRGGBB pixels, or NULL.
  void Update(const unsigned int* argb,
              int width,
              int height,
              const char* badge_text,
              unsigned int badge_background,
              unsigned int badge_text_color,
              bool enabled) {
    delete icon_;
    icon_ = NULL;
    if (argb != NULL && width > 0 && height > 0) {
      icon_ = new BBitmap(BRect(0, 0, width - 1, height - 1), B_RGBA32);
      if (icon_->InitCheck() == B_OK) {
        uint8* bits = static_cast<uint8*>(icon_->Bits());
        const int32 row_bytes = icon_->BytesPerRow();
        for (int y = 0; y < height; ++y) {
          uint8* row = bits + y * row_bytes;
          for (int x = 0; x < width; ++x) {
            const unsigned int px = argb[y * width + x];
            row[x * 4 + 0] = static_cast<uint8>(px & 0xff);
            row[x * 4 + 1] = static_cast<uint8>((px >> 8) & 0xff);
            row[x * 4 + 2] = static_cast<uint8>((px >> 16) & 0xff);
            row[x * 4 + 3] = static_cast<uint8>((px >> 24) & 0xff);
          }
        }
      } else {
        delete icon_;
        icon_ = NULL;
      }
    }
    badge_text_ = badge_text != NULL ? badge_text : "";
    badge_background_ = badge_background;
    badge_text_color_ = badge_text_color;
    enabled_ = enabled;
    Invalidate();
  }

  void Draw(BRect update_rect) override {
    const rgb_color base = ui_color(B_PANEL_BACKGROUND_COLOR);
    BRect rect = Bounds();
    uint32 flags = 0;
    if (!enabled_)
      flags |= BControlLook::B_DISABLED;
    if (pressed_)
      flags |= BControlLook::B_ACTIVATED;
    be_control_look->DrawButtonFrame(this, rect, update_rect, base, base,
                                     flags);
    be_control_look->DrawButtonBackground(this, rect, update_rect, base,
                                          flags);

    if (icon_ != NULL) {
      // At most 16x16, centred.
      const BRect bounds = Bounds();
      const float side = 16.0f;
      BRect dest(0, 0, side - 1, side - 1);
      dest.OffsetTo(floorf((bounds.Width() - side + 1) / 2.0f),
                    floorf((bounds.Height() - side + 1) / 2.0f));
      SetDrawingMode(B_OP_ALPHA);
      SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
      DrawBitmap(icon_, icon_->Bounds(), dest, B_FILTER_BITMAP_BILINEAR);
      SetDrawingMode(B_OP_COPY);
    }

    if (!badge_text_.empty())
      DrawBadge();
  }

  void MouseDown(BPoint where) override {
    if (!enabled_)
      return;
    pressed_ = true;
    SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
    Invalidate();
  }

  void MouseUp(BPoint where) override {
    if (!pressed_)
      return;
    pressed_ = false;
    Invalidate();
    if (enabled_ && Bounds().Contains(where) && Window() != NULL) {
      BMessage message(kMsgExtensionAction);
      message.AddString("id", id_.c_str());
      Window()->PostMessage(&message, Parent());
    }
  }

 private:
  static rgb_color ToColor(unsigned int argb) {
    rgb_color color;
    color.alpha = (argb >> 24) & 0xff;
    color.red = (argb >> 16) & 0xff;
    color.green = (argb >> 8) & 0xff;
    color.blue = argb & 0xff;
    return color;
  }

  void DrawBadge() {
    BFont font(be_bold_font);
    font.SetSize(8.0f * UiScale());
    SetFont(&font);
    font_height metrics;
    font.GetHeight(&metrics);
    const float text_width = font.StringWidth(badge_text_.c_str());
    const float height = ceilf(metrics.ascent + metrics.descent) + 1.0f;
    const float width = std::max(height, text_width + 4.0f);
    const BRect bounds = Bounds();
    BRect pill(bounds.right - width, bounds.bottom - height, bounds.right,
               bounds.bottom);
    SetHighColor(ToColor(badge_background_));
    FillRoundRect(pill, 2.0f, 2.0f);
    SetHighColor(ToColor(badge_text_color_));
    SetLowColor(ToColor(badge_background_));
    DrawString(badge_text_.c_str(),
               BPoint(pill.left + floorf((pill.Width() - text_width) / 2.0f) +
                          1.0f,
                      pill.bottom - ceilf(metrics.descent)));
  }

  std::string id_;
  BBitmap* icon_ = NULL;
  std::string badge_text_;
  unsigned int badge_background_ = 0;
  unsigned int badge_text_color_ = 0;
  bool enabled_ = true;
  bool pressed_ = false;
};

// A list of pages with the time each was last added, kept in a settings file.
// Bookmarks and history are both one of these; history is capped.
class UrlStore {
 public:
  static UrlStore& Bookmarks() {
    static UrlStore* instance = new UrlStore("bookmarks", 0);
    return *instance;
  }

  static UrlStore& History() {
    static UrlStore* instance = new UrlStore("history", 5000);
    return *instance;
  }

  void Add(const std::string& url, const std::string& title) {
    if (url.empty())
      return;
    Bookmark entry;
    entry.when = time(NULL);
    entry.url = Sanitise(url);
    entry.title = Sanitise(title.empty() ? url : title);

    BAutolock guard(lock_);
    EnsureLoaded();
    // Adding a page again moves it to now rather than duplicating it.
    for (size_t i = 0; i < items_.size(); ++i) {
      if (items_[i].url == entry.url) {
        items_.erase(items_.begin() + i);
        break;
      }
    }
    items_.push_back(entry);
    if (limit_ > 0 && items_.size() > limit_)
      items_.erase(items_.begin(), items_.end() - limit_);
    Save();
  }

  // Gives the page its title once the page has one, without moving it.
  void SetTitle(const std::string& url, const std::string& title) {
    if (url.empty() || title.empty())
      return;
    const std::string key = Sanitise(url);
    const std::string clean = Sanitise(title);
    BAutolock guard(lock_);
    EnsureLoaded();
    for (size_t i = items_.size(); i-- > 0;) {
      if (items_[i].url == key) {
        if (items_[i].title != clean) {
          items_[i].title = clean;
          Save();
        }
        return;
      }
    }
  }

  // True when `url` is the most recently added page.
  bool IsLatest(const std::string& url) {
    const std::string key = Sanitise(url);
    BAutolock guard(lock_);
    EnsureLoaded();
    return !items_.empty() && items_.back().url == key;
  }

  void Clear() {
    BAutolock guard(lock_);
    loaded_ = true;
    items_.clear();
    Save();
  }

  bool Contains(const std::string& url) {
    if (url.empty())
      return false;
    const std::string key = Sanitise(url);
    BAutolock guard(lock_);
    EnsureLoaded();
    for (size_t i = 0; i < items_.size(); ++i) {
      if (items_[i].url == key)
        return true;
    }
    return false;
  }

  void Remove(const std::string& url) {
    const std::string key = Sanitise(url);
    BAutolock guard(lock_);
    EnsureLoaded();
    for (size_t i = 0; i < items_.size(); ++i) {
      if (items_[i].url == key) {
        items_.erase(items_.begin() + i);
        Save();
        return;
      }
    }
  }

  std::vector<Bookmark> All() {
    BAutolock guard(lock_);
    EnsureLoaded();
    return items_;
  }

 private:
  UrlStore(const char* file_name, size_t limit)
      : lock_("rchromium url store"), file_name_(file_name), limit_(limit) {}

  static std::string Sanitise(const std::string& text) {
    std::string out = text;
    for (size_t i = 0; i < out.size(); ++i) {
      if (out[i] == '\t' || out[i] == '\n' || out[i] == '\r')
        out[i] = ' ';
    }
    return out;
  }

  bool SettingsPath(BPath* path) const {
    if (find_directory(B_USER_SETTINGS_DIRECTORY, path) != B_OK)
      return false;
    if (path->Append("RChromium") != B_OK)
      return false;
    create_directory(path->Path(), 0755);
    return path->Append(file_name_) == B_OK;
  }

  void EnsureLoaded() {
    if (loaded_)
      return;
    loaded_ = true;

    BPath path;
    if (!SettingsPath(&path))
      return;
    BFile file(path.Path(), B_READ_ONLY);
    if (file.InitCheck() != B_OK)
      return;
    off_t size = 0;
    if (file.GetSize(&size) != B_OK || size <= 0)
      return;
    std::string text(static_cast<size_t>(size), '\0');
    if (file.Read(&text[0], text.size()) != static_cast<ssize_t>(text.size()))
      return;

    size_t start = 0;
    while (start < text.size()) {
      size_t end = text.find('\n', start);
      if (end == std::string::npos)
        end = text.size();
      ParseLine(text.substr(start, end - start));
      start = end + 1;
    }
  }

  void ParseLine(const std::string& line) {
    const size_t first = line.find('\t');
    if (first == std::string::npos)
      return;
    const size_t second = line.find('\t', first + 1);
    if (second == std::string::npos)
      return;
    Bookmark entry;
    entry.when = static_cast<time_t>(atoll(line.substr(0, first).c_str()));
    entry.url = line.substr(first + 1, second - first - 1);
    entry.title = line.substr(second + 1);
    if (!entry.url.empty())
      items_.push_back(entry);
  }

  void Save() {
    BPath path;
    if (!SettingsPath(&path))
      return;
    BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
    if (file.InitCheck() != B_OK)
      return;
    for (size_t i = 0; i < items_.size(); ++i) {
      char header[32];
      snprintf(header, sizeof(header), "%lld\t",
               static_cast<long long>(items_[i].when));
      std::string line = header + items_[i].url + "\t" + items_[i].title + "\n";
      file.Write(line.data(), line.size());
    }
  }

  BLocker lock_;
  const char* file_name_;
  size_t limit_;
  std::vector<Bookmark> items_;
  bool loaded_ = false;
};

// "Today", "Yesterday", or the date, by local calendar day.
std::string DateGroupLabel(time_t when) {
  const time_t now = time(NULL);
  struct tm entry;
  struct tm today;
  struct tm yesterday;
  const time_t a_day_ago = now - 24 * 60 * 60;
  if (localtime_r(&when, &entry) == NULL ||
      localtime_r(&now, &today) == NULL ||
      localtime_r(&a_day_ago, &yesterday) == NULL) {
    return "Bookmarks";
  }
  if (entry.tm_year == today.tm_year && entry.tm_yday == today.tm_yday)
    return "Today";
  if (entry.tm_year == yesterday.tm_year && entry.tm_yday == yesterday.tm_yday)
    return "Yesterday";
  char buf[32];
  strftime(buf, sizeof(buf), "%Y-%m-%d", &entry);
  return buf;
}

bool ContainsNoCase(const std::string& haystack, const std::string& needle) {
  if (needle.empty())
    return true;
  if (needle.size() > haystack.size())
    return false;
  for (size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
    size_t j = 0;
    while (j < needle.size() &&
           tolower(static_cast<unsigned char>(haystack[i + j])) ==
               tolower(static_cast<unsigned char>(needle[j]))) {
      ++j;
    }
    if (j == needle.size())
      return true;
  }
  return false;
}

class BookmarkItem : public BStringItem {
 public:
  BookmarkItem(const std::string& label, const std::string& url)
      : BStringItem(label.c_str(), 1, true), url_(url) {}

  const std::string& url() const { return url_; }

 private:
  std::string url_;
};

const uint32 kMsgBookmarkSearch = 'rchS';
const uint32 kMsgBookmarkOpen = 'rchO';
const uint32 kMsgHistoryClear = 'rchC';

// Opening a bookmark calls this back on the bookmarks-window looper thread; the
// shim Delegate hops to Chromium's UI thread itself.
class BookmarkOpener {
 public:
  virtual void OpenURL(const std::string& url) = 0;

 protected:
  ~BookmarkOpener() {}
};

// The bookmarks window, and with `history` set the history window: the same
// date-grouped, searchable list over a different store, with the time of
// each visit and a button that clears it.
class BookmarksWindow : public BWindow {
 public:
  BookmarksWindow(BookmarkOpener* opener, bool history)
      : BWindow(BRect(120, 120, 620, 520), history ? "History" : "Bookmarks",
                B_TITLED_WINDOW, B_ASYNCHRONOUS_CONTROLS),
        opener_(opener),
        store_(history ? &UrlStore::History() : &UrlStore::Bookmarks()),
        history_(history) {
    BRect bounds = Bounds();
    // The window is drawn in the panel colour; without a background view
    // the space around the controls would be left undrawn.
    BView* background =
        new BView(bounds, "background", B_FOLLOW_ALL_SIDES, B_WILL_DRAW);
    background->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
    AddChild(background);

    float list_bottom = bounds.bottom - Padding();
    if (history_) {
      BButton* clear = new BButton(BRect(0, 0, 10, 10), "clear",
                                   "Clear history" B_UTF8_ELLIPSIS,
                                   new BMessage(kMsgHistoryClear),
                                   B_FOLLOW_RIGHT | B_FOLLOW_BOTTOM);
      clear->ResizeToPreferred();
      clear->MoveTo(bounds.right - Padding() - clear->Bounds().Width(),
                    bounds.bottom - Padding() - clear->Bounds().Height());
      background->AddChild(clear);
      list_bottom = clear->Frame().top - Padding();
    }

    BRect search_frame(Padding(), Padding(), bounds.right - Padding(),
                       Padding() + roundf(22.0f * UiScale()));
    search_ = new BTextControl(search_frame, "search", NULL, "",
                               new BMessage(kMsgBookmarkSearch),
                               B_FOLLOW_LEFT_RIGHT | B_FOLLOW_TOP);
    search_->SetDivider(0.0f);
    search_->SetModificationMessage(new BMessage(kMsgBookmarkSearch));
    background->AddChild(search_);

    BRect list_frame(Padding(), search_frame.bottom + Padding(),
                     bounds.right - Padding() - B_V_SCROLL_BAR_WIDTH,
                     list_bottom);
    list_ = new BOutlineListView(list_frame, "pages", B_SINGLE_SELECTION_LIST,
                                 B_FOLLOW_ALL_SIDES);
    list_->SetInvocationMessage(new BMessage(kMsgBookmarkOpen));
    background->AddChild(new BScrollView("scroller", list_, B_FOLLOW_ALL_SIDES,
                                         0, false, true));

    Rebuild();
  }

  bool QuitRequested() override {
    Hide();
    return false;
  }

  void MessageReceived(BMessage* message) override {
    switch (message->what) {
      case kMsgBookmarkSearch:
        Rebuild();
        return;
      case kMsgBookmarkOpen:
        OpenSelection();
        return;
      case kMsgHistoryClear: {
        BAlert* alert = new BAlert("clear history",
                                   "Clear the whole browsing history?",
                                   "Cancel", "Clear", NULL, B_WIDTH_AS_USUAL,
                                   B_WARNING_ALERT);
        alert->SetShortcut(0, B_ESCAPE);
        if (alert->Go() == 1) {
          store_->Clear();
          Rebuild();
        }
        return;
      }
      default:
        BWindow::MessageReceived(message);
    }
  }

  void Refresh() {
    if (!Lock())
      return;
    Rebuild();
    Unlock();
  }

 private:
  void OpenSelection() {
    const int32 index = list_->CurrentSelection();
    if (index < 0)
      return;
    BookmarkItem* item = dynamic_cast<BookmarkItem*>(list_->ItemAt(index));
    if (item != NULL)
      opener_->OpenURL(item->url());
  }

  static bool Newer(const Bookmark& a, const Bookmark& b) {
    return a.when > b.when;
  }

  void Rebuild() {
    search_->SetTarget(this);
    list_->SetTarget(this);

    while (BListItem* item = list_->RemoveItem(int32(0)))
      delete item;

    std::vector<Bookmark> entries = store_->All();
    std::sort(entries.begin(), entries.end(), Newer);

    const std::string query =
        search_->Text() != NULL ? std::string(search_->Text()) : "";

    std::string open_group;
    for (size_t i = 0; i < entries.size(); ++i) {
      const Bookmark& entry = entries[i];
      if (!ContainsNoCase(entry.title, query) &&
          !ContainsNoCase(entry.url, query)) {
        continue;
      }
      const std::string group = DateGroupLabel(entry.when);
      if (group != open_group) {
        // History opens with its days expanded: it is read newest first.
        list_->AddItem(new BStringItem(group.c_str(), 0, history_));
        open_group = group;
      }
      std::string label =
          entry.title.empty() ? entry.url : entry.title + "  -  " + entry.url;
      if (history_) {
        char clock[16];
        struct tm local;
        if (localtime_r(&entry.when, &local) != NULL &&
            strftime(clock, sizeof(clock), "%H:%M", &local) > 0) {
          label = std::string(clock) + "  " + label;
        }
      }
      list_->AddItem(new BookmarkItem(label, entry.url));
    }
  }

  BookmarkOpener* opener_;
  UrlStore* store_;
  bool history_;
  BTextControl* search_ = NULL;
  BOutlineListView* list_ = NULL;
};

// The toolbar view: icon-only Back/Forward/Reload, the address field, then the
// add-bookmark and open-bookmarks buttons at the right edge.
// Esc in an empty address field puts the current page's URL back, so a
// field cleared by mistake does not stay empty until the next navigation.
class AddressEscapeFilter : public BMessageFilter {
 public:
  explicit AddressEscapeFilter(const std::string* url)
      : BMessageFilter(B_ANY_DELIVERY, B_ANY_SOURCE, B_KEY_DOWN), url_(url) {}

  filter_result Filter(BMessage* message, BHandler** target) override {
    const char* bytes = NULL;
    if (message->FindString("bytes", &bytes) != B_OK || bytes == NULL ||
        bytes[0] != B_ESCAPE || bytes[1] != '\0')
      return B_DISPATCH_MESSAGE;
    BTextView* view = dynamic_cast<BTextView*>(*target);
    if (view == NULL || view->TextLength() != 0 || url_->empty())
      return B_DISPATCH_MESSAGE;
    view->SetText(url_->c_str());
    view->SelectAll();
    return B_SKIP_MESSAGE;
  }

 private:
  const std::string* url_;
};

void ShowDownloadsWindow();
void RunDefaultBrowserScript();
void ShowPasskeysWindow();
const char* Tr(const char* english, const char* korean);

// Pages worth keeping in the history: not about:blank, data: or the like.
bool IsHistoryURL(const std::string& url) {
  return url.compare(0, 7, "http://") == 0 ||
         url.compare(0, 8, "https://") == 0 ||
         url.compare(0, 7, "file://") == 0;
}

// ---- Address suggestions -------------------------------------------------
//
// Pages from the history that match what is typed in the address field, in a
// list below it. Down and Up pick one, Return or a click opens it, Esc puts
// the typed text back.

// "https://www.example.com/" as people type it: without scheme and "www.".
std::string BareURL(const std::string& url) {
  std::string bare = url;
  const size_t scheme = bare.find("://");
  if (scheme != std::string::npos)
    bare.erase(0, scheme + 3);
  if (strncasecmp(bare.c_str(), "www.", 4) == 0)
    bare.erase(0, 4);
  return bare;
}

// The pages whose URL or title holds every word of `query`. URLs that start
// with it come first, then those with it in the host, then the rest; newest
// first within each.
std::vector<Bookmark> SuggestFromHistory(const std::string& query,
                                         size_t limit) {
  std::vector<std::string> words;
  size_t start = 0;
  while (start < query.size()) {
    size_t end = query.find(' ', start);
    if (end == std::string::npos)
      end = query.size();
    if (end > start)
      words.push_back(BareURL(query.substr(start, end - start)));
    start = end + 1;
  }
  std::vector<Bookmark> found[3];
  if (words.empty() || words[0].empty())
    return found[0];

  const std::vector<Bookmark> pages = UrlStore::History().All();
  for (size_t i = pages.size(); i-- > 0;) {
    const std::string bare = BareURL(pages[i].url);
    bool all = true;
    for (size_t w = 0; all && w < words.size(); ++w) {
      all = ContainsNoCase(bare, words[w]) ||
            ContainsNoCase(pages[i].title, words[w]);
    }
    if (!all)
      continue;
    int rank = 2;
    if (words.size() == 1) {
      if (strncasecmp(bare.c_str(), words[0].c_str(), words[0].size()) == 0)
        rank = 0;
      else if (ContainsNoCase(bare.substr(0, bare.find('/')), words[0]))
        rank = 1;
    }
    if (found[rank].size() < limit)
      found[rank].push_back(pages[i]);
  }
  for (int rank = 1; rank < 3; ++rank) {
    for (size_t i = 0; i < found[rank].size() && found[0].size() < limit; ++i)
      found[0].push_back(found[rank][i]);
  }
  return found[0];
}

class SuggestionItem : public BListItem {
 public:
  explicit SuggestionItem(const Bookmark& page) : page_(page) {}

  void Update(BView* owner, const BFont* font) override {
    BListItem::Update(owner, font);
    font_height height;
    font->GetHeight(&height);
    baseline_ = ceilf(height.ascent + height.leading / 2.0f) + 3.0f;
    SetHeight(baseline_ + ceilf(height.descent) + 3.0f);
  }

  void DrawItem(BView* owner, BRect frame, bool complete) override {
    const rgb_color back = ui_color(IsSelected()
                                        ? B_LIST_SELECTED_BACKGROUND_COLOR
                                        : B_LIST_BACKGROUND_COLOR);
    const rgb_color text = ui_color(IsSelected() ? B_LIST_SELECTED_ITEM_TEXT_COLOR
                                                 : B_LIST_ITEM_TEXT_COLOR);
    owner->SetHighColor(back);
    owner->SetLowColor(back);
    owner->FillRect(frame);

    BString url(page_.url.c_str());
    owner->TruncateString(&url, B_TRUNCATE_END, frame.Width() - 12.0f);
    BPoint at(frame.left + 6.0f, frame.top + baseline_);
    owner->SetHighColor(text);
    owner->DrawString(url.String(), at);

    // The title, dimmer, in what is left of the row.
    const float used = owner->StringWidth(url.String()) + 24.0f;
    if (page_.title.empty() || page_.title == page_.url ||
        frame.Width() - used < 60.0f)
      return;
    BString title(page_.title.c_str());
    owner->TruncateString(&title, B_TRUNCATE_END, frame.Width() - used - 6.0f);
    at.x += used - 6.0f;
    owner->SetHighColor(mix_color(text, back, 110));
    owner->DrawString(title.String(), at);
  }

 private:
  Bookmark page_;
  float baseline_ = 0.0f;
};

// Sends the toolbar the row that was clicked.
class SuggestionList : public BListView {
 public:
  SuggestionList(BRect frame, const BMessenger& target)
      : BListView(frame, "suggestions", B_SINGLE_SELECTION_LIST,
                  B_FOLLOW_ALL_SIDES),
        target_(target) {}

  void MouseDown(BPoint where) override {
    const int32 index = IndexOf(where);
    if (index < 0)
      return;
    Select(index);
    BMessage message(kMsgSuggestionPicked);
    message.AddInt32("index", index);
    target_.SendMessage(&message);
  }

 private:
  BMessenger target_;
};

// Takes no focus, so the address field keeps the keyboard.
class SuggestionWindow : public BWindow {
 public:
  explicit SuggestionWindow(const BMessenger& target)
      : BWindow(BRect(0, 0, 99, 99), "suggestions", B_BORDERED_WINDOW_LOOK,
                B_FLOATING_APP_WINDOW_FEEL,
                B_NOT_MOVABLE | B_NOT_CLOSABLE | B_NOT_ZOOMABLE |
                    B_NOT_MINIMIZABLE | B_NOT_RESIZABLE | B_AVOID_FOCUS |
                    B_ASYNCHRONOUS_CONTROLS) {
    list_ = new SuggestionList(Bounds(), target);
    AddChild(list_);
    // Starts the thread and drops the constructor's lock; still hidden.
    Run();
  }

  bool QuitRequested() override { return false; }

  // `field` is the address field's frame on the screen.
  void ShowPages(const std::vector<Bookmark>& pages, BRect field) {
    if (!Lock())
      return;
    Clear();
    float height = 0.0f;
    for (size_t i = 0; i < pages.size(); ++i) {
      SuggestionItem* item = new SuggestionItem(pages[i]);
      list_->AddItem(item);
      height += ceilf(item->Height());
    }
    SetWorkspaces(B_CURRENT_WORKSPACE);
    MoveTo(field.left, field.bottom + 2.0f);
    ResizeTo(field.Width(), height - 1.0f);
    if (IsHidden())
      Show();
    Unlock();
  }

  void HidePages() {
    if (!Lock())
      return;
    if (!IsHidden())
      Hide();
    Unlock();
  }

  void SelectPage(int index) {
    if (!Lock())
      return;
    if (index < 0)
      list_->DeselectAll();
    else
      list_->Select(index);
    Unlock();
  }

  void Destroy() {
    if (Lock()) {
      Clear();
      Quit();
    }
  }

 private:
  void Clear() {
    for (int32 i = 0; i < list_->CountItems(); ++i)
      delete list_->ItemAt(i);
    list_->MakeEmpty();
  }

  SuggestionList* list_;
};

// The field's side of it. Everything runs on the browser window's thread.
class AddressSuggestions {
 public:
  AddressSuggestions(BTextControl* address, const std::string* page_url)
      : address_(address), page_url_(page_url) {}

  ~AddressSuggestions() {
    if (window_ != NULL)
      window_->Destroy();
  }

  // The field's text changed: typed, or set by this program.
  void Edited() {
    const std::string text = address_->Text();
    if (!address_->TextView()->IsFocus() || text == placed_ ||
        text == *page_url_)
      return;
    placed_.clear();
    typed_ = text;
    selected_ = -1;
    pages_ = SuggestFromHistory(text, 8);
    if (pages_.empty()) {
      Hide();
      return;
    }
    if (window_ == NULL)
      window_ = new SuggestionWindow(BMessenger(address_->Parent()));
    visible_ = true;
    window_->ShowPages(pages_, address_->ConvertToScreen(address_->Bounds()));
  }

  // A key for the address field; true if it was used up here.
  bool KeyDown(char key) {
    if (!address_->TextView()->IsFocus())
      return false;
    if (key == B_RETURN) {
      // BTextControl sends its message when it loses the focus too, and not
      // for Return on unchanged text, so it has none and Return is taken here.
      address_->Window()->PostMessage(kMsgGo, address_->Parent());
      return true;
    }
    if (!visible_)
      return false;
    const int count = static_cast<int>(pages_.size());
    switch (key) {
      case B_DOWN_ARROW:
        Pick(selected_ + 1 < count ? selected_ + 1 : -1);
        return true;
      case B_UP_ARROW:
        Pick(selected_ >= 0 ? selected_ - 1 : count - 1);
        return true;
      case B_ESCAPE:
        Pick(-1);
        Hide();
        return true;
      case B_TAB:
        Hide();
        return false;
      default:
        return false;
    }
  }

  // Row `index` goes into the field; -1 is what was typed.
  void Pick(int index) {
    if (index >= static_cast<int>(pages_.size()))
      return;
    selected_ = index;
    placed_ = index < 0 ? typed_ : pages_[index].url;
    address_->SetText(placed_.c_str());
    const int32 end = address_->TextView()->TextLength();
    address_->TextView()->Select(end, end);
    window_->SelectPage(index);
  }

  void Hide() {
    if (!visible_)
      return;
    visible_ = false;
    window_->HidePages();
  }

 private:
  BTextControl* address_;
  const std::string* page_url_;
  SuggestionWindow* window_ = NULL;
  std::vector<Bookmark> pages_;
  std::string typed_;
  std::string placed_;
  int selected_ = -1;
  bool visible_ = false;
};

// Sees every message of the browser window first: keys for the list, and
// whatever should close it.
class SuggestionFilter : public BMessageFilter {
 public:
  explicit SuggestionFilter(AddressSuggestions* suggestions)
      : BMessageFilter(B_ANY_DELIVERY, B_ANY_SOURCE),
        suggestions_(suggestions) {}

  filter_result Filter(BMessage* message, BHandler** target) override {
    switch (message->what) {
      case B_KEY_DOWN: {
        const char* bytes = NULL;
        int32 modifiers = 0;
        message->FindInt32("modifiers", &modifiers);
        if ((modifiers & (B_COMMAND_KEY | B_CONTROL_KEY | B_OPTION_KEY)) == 0 &&
            message->FindString("bytes", &bytes) == B_OK && bytes != NULL &&
            bytes[0] != '\0' && bytes[1] == '\0' &&
            suggestions_->KeyDown(bytes[0]))
          return B_SKIP_MESSAGE;
        break;
      }
      case B_MOUSE_DOWN:
      case B_WINDOW_ACTIVATED:
      case B_WINDOW_MOVED:
      case B_WINDOW_RESIZED:
      case B_MINIMIZE:
      case B_WORKSPACE_ACTIVATED:
        suggestions_->Hide();
        break;
    }
    return B_DISPATCH_MESSAGE;
  }

 private:
  AddressSuggestions* suggestions_;
};

class BrowserChromeView : public BView, public BookmarkOpener {
 public:
  BrowserChromeView(BRect frame, Delegate* delegate)
      : BView(frame, kChromeViewName, B_FOLLOW_LEFT_RIGHT | B_FOLLOW_TOP,
              B_WILL_DRAW | B_FRAME_EVENTS),
        delegate_(delegate) {
    SetViewUIColor(B_PANEL_BACKGROUND_COLOR);

    float x = Padding();
    back_ = AddButton(&x, "back", ChromeButton::Glyph::kBack, kMsgBack);
    forward_ =
        AddButton(&x, "forward", ChromeButton::Glyph::kForward, kMsgForward);
    reload_ =
        AddButton(&x, "reload", ChromeButton::Glyph::kReload, kMsgReloadStop);
    reload_->SetEnabled(true);

    // Hidden until a page says it can be installed. Created here rather than
    // on demand so Layout() never has to care whether it exists.
    install_ = new ChromeButton(BRect(0, 0, ButtonSize() - 1, ButtonSize() - 1),
                                "install", ChromeButton::Glyph::kInstall,
                                kMsgInstall);
    install_->SetEnabled(true);
    install_->Hide();
    AddChild(install_);

    star_ = new ChromeButton(BRect(0, 0, ButtonSize() - 1, ButtonSize() - 1),
                             "add bookmark", ChromeButton::Glyph::kStar,
                             kMsgAddBookmark);
    star_->SetEnabled(true);
    AddChild(star_);
    bookmarks_ = new ChromeButton(BRect(0, 0, ButtonSize() - 1, ButtonSize() - 1),
                                  "bookmarks", ChromeButton::Glyph::kList,
                                  kMsgOpenBookmarks);
    bookmarks_->SetEnabled(true);
    AddChild(bookmarks_);

    address_ = new BTextControl(AddressFrame(x), "address", NULL, "",
                                NULL,
                                B_FOLLOW_LEFT_RIGHT | B_FOLLOW_TOP);
    address_->SetModificationMessage(new BMessage(kMsgAddressEdited));
    address_->SetDivider(0.0f);
    address_->TextView()->AddFilter(new AddressEscapeFilter(&current_url_));
    AddChild(address_);
    suggestions_.reset(new AddressSuggestions(address_, &current_url_));
    address_left_ = x;
    Layout(Bounds().Width());
  }

  ~BrowserChromeView() override {
    if (bookmarks_window_ != NULL)
      bookmarks_window_->PostMessage(B_QUIT_REQUESTED);
    if (history_window_ != NULL)
      history_window_->PostMessage(B_QUIT_REQUESTED);
  }

  void AttachedToWindow() override {
    BView::AttachedToWindow();
    address_->SetTarget(this);
    // The window owns the filter and deletes it.
    Window()->AddCommonFilter(new SuggestionFilter(suggestions_.get()));
  }

  void FrameResized(float width, float height) override {
    BView::FrameResized(width, height);
    Layout(width);
  }

  void MessageReceived(BMessage* message) override {
    switch (message->what) {
      case kMsgBack:
        delegate_->OnNavigateBack();
        return;
      case kMsgForward:
        delegate_->OnNavigateForward();
        return;
      case kMsgReloadStop:
        delegate_->OnReloadOrStop();
        return;
      case kMsgFocusAddress:
        // Command+L: the address, selected, ready to be typed over.
        address_->MakeFocus(true);
        address_->TextView()->SelectAll();
        return;
      case kMsgGo:
        suggestions_->Hide();
        delegate_->OnNavigateToURL(
            address_->Text() != NULL ? address_->Text() : "");
        // Hand the keyboard to the page, as other browsers do. Left in the
        // field, the next keystrokes edit the URL instead of the page, and
        // SetAddress() keeps skipping updates because the field has focus.
        if (BView* content = Window()->FindView(kContentViewName))
          content->MakeFocus(true);
        return;
      case kMsgAddressEdited:
        suggestions_->Edited();
        return;
      case kMsgSuggestionPicked: {
        int32 index = -1;
        if (message->FindInt32("index", &index) != B_OK || index < 0)
          return;
        suggestions_->Pick(index);
        Window()->PostMessage(kMsgGo, this);
        return;
      }
      case kMsgAddBookmark:
        // The star toggles: pressed in on a bookmarked page, and pressing
        // it again takes the bookmark away.
        if (UrlStore::Bookmarks().Contains(current_url_))
          UrlStore::Bookmarks().Remove(current_url_);
        else
          UrlStore::Bookmarks().Add(current_url_, current_title_);
        UpdateStar();
        if (bookmarks_window_ != NULL)
          bookmarks_window_->Refresh();
        return;
      case kMsgOpenBookmarks:
        ShowMenu();
        return;
      case kMsgShowBookmarks:
        ShowList(&bookmarks_window_, false);
        return;
      case kMsgShowHistory:
        ShowList(&history_window_, true);
        return;
      case kMsgShowDownloads:
        ShowDownloadsWindow();
        return;
      case kMsgDefaultBrowser:
        RunDefaultBrowserScript();
        return;
      case kMsgShowPasskeys:
        ShowPasskeysWindow();
        return;
      case kMsgInstall:
        if (delegate_ != NULL) {
          delegate_->OnInstall();
        }
        return;
      case kMsgExtensionAction: {
        const char* id = NULL;
        if (message->FindString("id", &id) != B_OK)
          return;
        for (ActionButton* button : actions_) {
          if (button->id() == id) {
            const BRect frame = button->ConvertToScreen(button->Bounds());
            delegate_->OnExtensionActionClicked(id, frame.left, frame.top,
                                                frame.Width() + 1,
                                                frame.Height() + 1);
            break;
          }
        }
        return;
      }
      default:
        BView::MessageReceived(message);
    }
  }

  void UpdateStar() {
    star_->SetLatched(UrlStore::Bookmarks().Contains(current_url_));
  }

  void SetAddress(const char* url) {
    current_url_ = url != NULL ? url : "";
    UpdateStar();
    // Every page the window shows goes into the history, typed or followed.
    // SetAddress() repeats for one page as it loads; only a change counts.
    if (IsHistoryURL(current_url_) &&
        !UrlStore::History().IsLatest(current_url_)) {
      UrlStore::History().Add(current_url_, std::string());
      if (history_window_ != NULL)
        history_window_->Refresh();
    }
    // Do not fight the user: a load finishing while they type must not replace
    // what is in the field.
    if (address_->TextView() != NULL && address_->TextView()->IsFocus())
      return;
    address_->SetText(url);
  }

  void SetPageTitle(const char* title) {
    current_title_ = title != NULL ? title : "";
    if (IsHistoryURL(current_url_)) {
      UrlStore::History().SetTitle(current_url_, current_title_);
      if (history_window_ != NULL)
        history_window_->Refresh();
    }
  }

  void SetLoading(bool is_loading) {
    reload_->SetGlyph(is_loading ? ChromeButton::Glyph::kStop
                                 : ChromeButton::Glyph::kReload);
  }

  void SetNav(bool can_go_back, bool can_go_forward) {
    back_->SetEnabled(can_go_back);
    forward_->SetEnabled(can_go_forward);
  }

  // Show or hide the install button, then re-lay out: the address field has
  // to give up or take back the width.
  void SetInstallable(bool installable, const char* app_name) {
    const bool showing = !install_->IsHidden();
    BString tip("Install");
    if (app_name != NULL && app_name[0] != '\0') {
      tip << " " << app_name;
    } else {
      tip << " this app";
    }
    install_->SetToolTip(tip.String());
    if (installable == showing) {
      return;
    }
    if (installable) {
      install_->Show();
    } else {
      install_->Hide();
    }
    Layout(Bounds().Width());
    Invalidate();
  }

  // Extension buttons sit left of the install/star/bookmarks block, in the
  // order they were first added.
  void SetExtensionAction(const char* id,
                          const unsigned int* argb,
                          int width,
                          int height,
                          const char* badge_text,
                          unsigned int badge_background,
                          unsigned int badge_text_color,
                          const char* tooltip,
                          bool enabled) {
    if (id == NULL)
      return;
    ActionButton* button = NULL;
    for (ActionButton* existing : actions_) {
      if (existing->id() == id)
        button = existing;
    }
    const bool added = button == NULL;
    if (added) {
      button = new ActionButton(
          BRect(0, 0, ButtonSize() - 1, ButtonSize() - 1), id);
      AddChild(button);
      actions_.push_back(button);
    }
    button->Update(argb, width, height, badge_text, badge_background,
                   badge_text_color, enabled);
    button->SetToolTip(tooltip != NULL && tooltip[0] != '\0' ? tooltip
                                                              : NULL);
    if (added) {
      Layout(Bounds().Width());
      Invalidate();
    }
  }

  void RemoveExtensionAction(const char* id) {
    if (id == NULL)
      return;
    for (auto it = actions_.begin(); it != actions_.end(); ++it) {
      if ((*it)->id() == id) {
        ActionButton* button = *it;
        actions_.erase(it);
        RemoveChild(button);
        delete button;
        Layout(Bounds().Width());
        Invalidate();
        return;
      }
    }
  }

  // BookmarkOpener: on the bookmarks-window looper thread.
  void OpenURL(const std::string& url) override {
    delegate_->OnNavigateToURL(url.c_str());
  }

 private:
  // The menu button: Bookmarks, History and Downloads, dropped below it.
  void ShowMenu() {
    BPopUpMenu* menu = new BPopUpMenu("menu", false, false);
    menu->AddItem(new BMenuItem("Bookmarks" B_UTF8_ELLIPSIS,
                                new BMessage(kMsgShowBookmarks)));
    menu->AddItem(new BMenuItem("History" B_UTF8_ELLIPSIS,
                                new BMessage(kMsgShowHistory)));
    menu->AddItem(new BMenuItem("Downloads" B_UTF8_ELLIPSIS,
                                new BMessage(kMsgShowDownloads)));
    menu->AddItem(new BMenuItem(Tr("Passkeys" B_UTF8_ELLIPSIS,
                                   "패스키" B_UTF8_ELLIPSIS),
                                new BMessage(kMsgShowPasskeys)));
    menu->AddSeparatorItem();
    menu->AddItem(new BMenuItem("Default browser" B_UTF8_ELLIPSIS,
                                new BMessage(kMsgDefaultBrowser)));
    menu->SetTargetForItems(this);
    menu->SetAsyncAutoDestruct(true);
    const BRect frame = bookmarks_->ConvertToScreen(bookmarks_->Bounds());
    // Below the button; the menu moves itself left to stay on screen.
    menu->Go(BPoint(frame.left, frame.bottom + 1), true, true, frame, true);
  }

  void ShowList(BookmarksWindow** window, bool history) {
    if (*window == NULL)
      *window = new BookmarksWindow(this, history);
    else
      (*window)->Refresh();
    if ((*window)->Lock()) {
      if ((*window)->IsHidden())
        (*window)->Show();
      (*window)->Activate(true);
      (*window)->Unlock();
    }
  }


  void Layout(float width) {
    const float top = (ChromeHeight() - ButtonSize()) / 2.0f;
    const int right_buttons = install_->IsHidden() ? 2 : 3;
    const float step = ButtonSize() + Padding();
    const float right_block = (right_buttons + actions_.size()) * step;
    bookmarks_->MoveTo(width - ButtonSize() - Padding(), top);
    star_->MoveTo(width - 2 * ButtonSize() - 2 * Padding(), top);
    install_->MoveTo(width - 3 * ButtonSize() - 3 * Padding(), top);
    float x = width - right_buttons * step;
    for (auto it = actions_.rbegin(); it != actions_.rend(); ++it) {
      x -= step;
      (*it)->MoveTo(x, top);
    }
    const float address_width = width - address_left_ - Padding() - right_block;
    // BTextControl sizes itself to its font, which left it shorter than the
    // buttons beside it (at 2x, visibly so). Give it the buttons' top and
    // height, and centre the line inside.
    address_->MoveTo(address_left_, top);
    address_->ResizeTo(address_width > 40.0f ? address_width : 40.0f,
                       ButtonSize() - 1);
    CenterAddressText();
  }

  void CenterAddressText() {
    BTextView* text = address_->TextView();
    if (text == NULL)
      return;
    // BTextControl::FrameResized() only follows a width change; the text
    // view, and the frame stroked 2 px around it, keep the old height.
    BRect frame = address_->Bounds();
    frame.InsetBy(2.0f, 2.0f);
    text->MoveTo(frame.LeftTop());
    text->ResizeTo(frame.Width(), frame.Height());
    address_->Invalidate();
    font_height fh;
    text->GetFontHeight(&fh);
    const float line = ceilf(fh.ascent + fh.descent + fh.leading);
    const float free = text->Bounds().Height() - line;
    const float inset = free > 0.0f ? floorf(free / 2.0f) : 0.0f;
    float left = 0, top = 0, right = 0, bottom = 0;
    text->GetInsets(&left, &top, &right, &bottom);
    text->SetInsets(left, inset, right, 0.0f);
    // SetInsets() only records the insets. Outside the layout system the text
    // rect moves to them in FrameResized(), which returns early for
    // BTextControl's text view because it is resizable; SetTextRect() resets
    // the rect from the insets either way.
    BRect rect = text->Bounds().OffsetToCopy(B_ORIGIN);
    rect.left += left;
    rect.top += inset;
    rect.right -= right;
    text->SetTextRect(rect);
  }

  ChromeButton* AddButton(float* x,
                          const char* name,
                          ChromeButton::Glyph glyph,
                          uint32 what) {
    const float top = (ChromeHeight() - ButtonSize()) / 2.0f;
    BRect frame(*x, top, *x + ButtonSize() - 1, top + ButtonSize() - 1);
    ChromeButton* button = new ChromeButton(frame, name, glyph, what);
    AddChild(button);
    *x += ButtonSize() + Padding();
    return button;
  }

  BRect AddressFrame(float left) const {
    return BRect(left, Padding(), Bounds().right - Padding(),
                 ChromeHeight() - Padding() - 1);
  }

  Delegate* delegate_;
  ChromeButton* back_ = NULL;
  ChromeButton* forward_ = NULL;
  ChromeButton* reload_ = NULL;
  ChromeButton* install_ = NULL;
  ChromeButton* star_ = NULL;
  ChromeButton* bookmarks_ = NULL;
  BTextControl* address_ = NULL;
  std::unique_ptr<AddressSuggestions> suggestions_;
  float address_left_ = 0.0f;
  std::string current_url_;
  std::string current_title_;
  BookmarksWindow* bookmarks_window_ = NULL;
  BookmarksWindow* history_window_ = NULL;
  std::vector<ActionButton*> actions_;
};

class ShimWindow : public BWindow, public NativeWindow {
 public:
  ShimWindow(BRect frame, bool has_frame, bool with_toolbar, Delegate* delegate)
      // Borderless is a window_look, not a window_type: the window_type enum
      // has no undecorated member, so this takes the look/feel constructor
      // and names the decoration directly.
      // `frame` is the CONTENT rect Chromium asked for. With a toolbar the
      // window is taller by ChromeHeight() so the content view gets exactly
      // that size, and every frame reported back (FrameMoved, GetWindowFrame)
      // is the content rect again -- Chromium never sees the toolbar strip.
      : BWindow(WindowFrameForContent(frame, with_toolbar),
                "Chromium",
                has_frame ? B_TITLED_WINDOW_LOOK : B_NO_BORDER_WINDOW_LOOK,
                B_NORMAL_WINDOW_FEEL,
                B_ASYNCHRONOUS_CONTROLS),
        delegate_(delegate),
        has_frame_(has_frame),
        with_toolbar_(with_toolbar) {
    // The content view is built already inset below the toolbar, so it reports
    // one correct size to Chromium instead of a mid-resize sequence. (The x86
    // port instead insets an already-shown view and had to pin it
    // B_FOLLOW_NONE during the resize to stop aura seeing intermediate bounds
    // and stalling the renderer; building inset up front avoids that.)
    BRect content = Bounds();
    if (with_toolbar) {
      BRect chrome_frame = Bounds();
      chrome_frame.bottom = chrome_frame.top + ChromeHeight() - 1;
      chrome_ = new BrowserChromeView(chrome_frame, delegate);
      AddChild(chrome_);
      content.top = ChromeHeight();
      // A new tab in other browsers; here a new window, since there are no
      // tabs. The window sees these before the page does.
      AddShortcut('N', B_COMMAND_KEY, new BMessage(kMsgNewWindow));
      AddShortcut('T', B_COMMAND_KEY, new BMessage(kMsgNewWindow));
      // As in WebPositive. In the address field BWindow gives Command+arrow
      // to the field (start and end of the line) before any shortcut.
      AddShortcut(B_LEFT_ARROW, B_COMMAND_KEY, new BMessage(kMsgBack),
                  chrome_);
      AddShortcut(B_RIGHT_ARROW, B_COMMAND_KEY, new BMessage(kMsgForward),
                  chrome_);
      AddShortcut('L', B_COMMAND_KEY, new BMessage(kMsgFocusAddress),
                  chrome_);
    }
    view_ = new ShimView(content, delegate);
    AddChild(view_);
    // Chromium places its first window at (0,0), which puts a titled
    // window's tab above the screen edge where nobody can see or grab it.
    KeepDecorOnScreen();
    // BWindow's constructor leaves the looper locked and does not start its
    // thread; Run() spawns it and drops the lock. Show() asserts the looper is
    // locked, so running here is what makes a later Show() safe.
    Run();
  }

  bool QuitRequested() {
    delegate_->OnQuitRequested();
    return false;
  }

  // For ShimApplication::QuitRequested().
  Delegate* ShimDelegate() { return delegate_; }

  void WindowActivated(bool active) { delegate_->OnActivated(active); }

  void MessageReceived(BMessage* message) {
    if (message->what == kMsgNewWindow) {
      delegate_->OnNewWindow();
      return;
    }
    if (message->what == kMsgSaveImage) {
      delegate_->OnSaveImage();
      return;
    }
    BWindow::MessageReceived(message);
  }

  // BWindow eats every key pressed with Command: it runs the shortcut, or
  // drops the key when there is none. In the page that left Command+C, V, X,
  // A and Z doing nothing -- the default B_COPY and friends went to this
  // view, which has no text of its own -- so the page gets those keys as they
  // are, and Chromium reads Command as Control. Command+Q, the window's own
  // shortcuts (W, N, T, L, the arrows) and the system's Control+Command ones
  // stay with the window.
  void DispatchMessage(BMessage* message, BHandler* target) {
    if (message->what == B_KEY_DOWN && target == view_ && view_->IsFocus() &&
        IsPageShortcut(message)) {
      view_->MessageReceived(message);
      return;
    }
    BWindow::DispatchMessage(message, target);
  }

  bool IsPageShortcut(BMessage* message) {
    int32 mods = 0;
    const char* bytes = NULL;
    if (message->FindInt32("modifiers", &mods) != B_OK ||
        (mods & B_COMMAND_KEY) == 0 || (mods & B_CONTROL_KEY) != 0 ||
        message->FindString("bytes", &bytes) != B_OK || bytes == NULL ||
        bytes[0] == '\0')
      return false;
    const uint32 key = static_cast<uint8>(bytes[0]);
    if (key == 'q' || key == 'Q' || key == B_ESCAPE || key == B_TAB)
      return false;
    switch (key) {
      case 'x': case 'X': case 'c': case 'C':
      case 'v': case 'V': case 'a': case 'A':
        return true;  // BWindow's own B_CUT, B_COPY, B_PASTE, B_SELECT_ALL
    }
    return !HasShortcut(key, mods);
  }

  void FrameMoved(BPoint origin) {
    BRect c = ContentFrame();
    delegate_->OnFrameMoved(c.left, c.top, c.Width() + 1, c.Height() + 1);
  }

  // NativeWindow:
  void ShowWindow(bool inactive) {
    if (!LockLooper()) {
      return;
    }
    BWindow::Show();
    if (inactive) {
      BWindow::Activate(false);
    }
    UnlockLooper();
  }

  void HideWindow() {
    if (!LockLooper()) {
      return;
    }
    BWindow::Hide();
    UnlockLooper();
  }

  void SetWindowBounds(float x, float y, float width, float height) {
    if (!LockLooper()) {
      return;
    }
    BRect f = WindowFrameForContent(BRect(x, y, x + width - 1, y + height - 1),
                                    with_toolbar_);
    MoveTo(f.left, f.top);
    ResizeTo(f.Width(), f.Height());
    KeepDecorOnScreen();
    UnlockLooper();
  }

  void GetWindowFrame(float out_xywh[4]) {
    out_xywh[0] = out_xywh[1] = out_xywh[2] = out_xywh[3] = 0;
    if (!LockLooper()) {
      return;
    }
    BRect c = ContentFrame();
    out_xywh[0] = c.left;
    out_xywh[1] = c.top;
    out_xywh[2] = c.Width() + 1;
    out_xywh[3] = c.Height() + 1;
    UnlockLooper();
  }

  void SetWindowTitle(const char* utf8) {
    if (!LockLooper()) {
      return;
    }
    BWindow::SetTitle(utf8);
    UnlockLooper();
  }

  void ZoomWindow() {
    if (!LockLooper()) {
      return;
    }
    BWindow::Zoom();
    UnlockLooper();
  }

  void MinimizeWindow(bool minimize) {
    if (!LockLooper()) {
      return;
    }
    BWindow::Minimize(minimize);
    UnlockLooper();
  }

  void ActivateWindow(bool active) {
    if (!LockLooper()) {
      return;
    }
    BWindow::Activate(active);
    UnlockLooper();
  }

  void PresentBitmap(BBitmap* bitmap,
                     float x,
                     float y,
                     float width,
                     float height) {
    if (!LockLooper()) {
      delete bitmap;
      return;
    }
    view_->SetFrontBuffer(bitmap);
    view_->Invalidate(BRect(x, y, x + width - 1, y + height - 1));
    UnlockLooper();
  }

  // Native toolbar state, pushed from Chromium's UI thread. Each takes the
  // window lock; no-ops when the window has no toolbar.
  void SetAddressText(const char* utf8) {
    if (chrome_ == NULL || !LockLooper()) {
      return;
    }
    chrome_->SetAddress(utf8);
    UnlockLooper();
  }

  void SetPageTitleText(const char* utf8) {
    if (chrome_ == NULL || !LockLooper()) {
      return;
    }
    chrome_->SetPageTitle(utf8);
    UnlockLooper();
  }

  void SetLoadingState(bool loading) {
    if (chrome_ == NULL || !LockLooper()) {
      return;
    }
    chrome_->SetLoading(loading);
    UnlockLooper();
  }

  void SetNavigationEnabled(bool back, bool forward) {
    if (chrome_ == NULL || !LockLooper()) {
      return;
    }
    chrome_->SetNav(back, forward);
    UnlockLooper();
  }

  void SetInstallable(bool installable, const char* app_name) {
    if (chrome_ == NULL || !LockLooper()) {
      return;
    }
    chrome_->SetInstallable(installable, app_name);
    UnlockLooper();
  }

  void SetExtensionAction(const char* id,
                          const unsigned int* argb,
                          int width,
                          int height,
                          const char* badge_text,
                          unsigned int badge_background_argb,
                          unsigned int badge_text_argb,
                          const char* tooltip,
                          bool enabled) {
    if (chrome_ == NULL || !LockLooper()) {
      return;
    }
    chrome_->SetExtensionAction(id, argb, width, height, badge_text,
                                badge_background_argb, badge_text_argb,
                                tooltip, enabled);
    UnlockLooper();
  }

  void RemoveExtensionAction(const char* id) {
    if (chrome_ == NULL || !LockLooper()) {
      return;
    }
    chrome_->RemoveExtensionAction(id);
    UnlockLooper();
  }

  void CancelInputMethodWindow() {
    if (view_ == NULL || !LockLooper()) {
      return;
    }
    view_->CancelInputMethod();
    UnlockLooper();
  }

  void SetInputMethodRectWindow(float x, float y, float width, float height) {
    if (view_ == NULL || !LockLooper()) {
      return;
    }
    view_->SetInputMethodRect(BRect(x, y, x + width, y + height));
    UnlockLooper();
  }

  void ShowImageMenuWindow(float x, float y) {
    if (view_ == NULL || !LockLooper()) {
      return;
    }
    BPopUpMenu* menu = new BPopUpMenu("image", false, false);
    menu->AddItem(new BMenuItem("Save image", new BMessage(kMsgSaveImage)));
    menu->SetTargetForItems(this);
    menu->SetAsyncAutoDestruct(true);
    const BPoint where = view_->ConvertToScreen(BPoint(x, y));
    // A click that has not moved off this spot leaves the menu open.
    const BRect click(where.x - 4, where.y - 4, where.x + 4, where.y + 4);
    menu->Go(where + BPoint(1, 1), true, true, click, true);
    UnlockLooper();
  }

  void DestroyWindow() {
    // Quit() deletes the BWindow, and with it the views and this object.
    if (LockLooper()) {
      BWindow::Quit();
    }
  }

 private:
  Delegate* delegate_;
  // Window frame (screen coords) for a content rect: the toolbar strip sits
  // above the content, inside the same window, so the frame starts
  // ChromeHeight() higher and the content keeps its own origin.
  static BRect WindowFrameForContent(BRect content, bool with_toolbar) {
    if (with_toolbar) {
      content.top -= ChromeHeight();
    }
    return content;
  }

  // The content view's rect in screen coordinates. Must hold the looper lock.
  BRect ContentFrame() {
    BRect f = Frame();
    if (with_toolbar_) {
      f.top += ChromeHeight();
    }
    return f;
  }

  // Moves a decorated window down/right so its tab and border are on screen.
  // Must hold the looper lock. FrameMoved() reports the result to Chromium.
  void KeepDecorOnScreen() {
    if (!has_frame_) {
      return;
    }
    float tab_height = 25.0f;
    float border = 5.0f;
    BMessage settings;
    if (GetDecoratorSettings(&settings) == B_OK) {
      BRect tab;
      if (settings.FindRect("tab frame", &tab) == B_OK && tab.IsValid()) {
        tab_height = tab.Height() + 1;
      }
      float b;
      if (settings.FindFloat("border width", &b) == B_OK && b > 0) {
        border = b;
      }
    }
    BRect f = Frame();
    float x = f.left < border ? border : f.left;
    float y = f.top < tab_height + border ? tab_height + border : f.top;
    if (x != f.left || y != f.top) {
      MoveTo(x, y);
    }
  }

  ShimView* view_ = NULL;
  BrowserChromeView* chrome_ = NULL;
  bool has_frame_ = false;
  bool with_toolbar_ = false;
};

// ---- Downloads ---------------------------------------------------------
//
// content_shell has no download UI of its own (its delegate asks for a save
// path only on Windows and cancels everywhere else). R Chromium saves every
// download to ~/Downloads and shows it here: one row per download with a
// progress bar, the bytes so far and the rate. When a download finishes the
// Downloads folder opens in Tracker.
//
// Chromium pushes state with HaikuShimDownloadUpdate() from its UI thread;
// that only posts a message, and everything else runs on this window's
// thread. Cancel goes back through the handler Chromium registered.

const uint32 kMsgDownloadUpdate = 'rdlU';
const uint32 kMsgDownloadCancel = 'rdlC';
const uint32 kMsgDownloadShow = 'rdlS';
const uint32 kMsgDownloadClear = 'rdlX';
const uint32 kMsgDownloadSelect = 'rdlL';

DownloadCancelHandler g_download_cancel = NULL;

std::string FormatBytes(long long bytes) {
  char buf[32];
  if (bytes < 1024)
    snprintf(buf, sizeof(buf), "%lld B", bytes);
  else if (bytes < 1024LL * 1024)
    snprintf(buf, sizeof(buf), "%.1f KB", bytes / 1024.0);
  else if (bytes < 1024LL * 1024 * 1024)
    snprintf(buf, sizeof(buf), "%.1f MB", bytes / (1024.0 * 1024));
  else
    snprintf(buf, sizeof(buf), "%.2f GB", bytes / (1024.0 * 1024 * 1024));
  return buf;
}

// Opens `path` in Tracker if it is a folder, or the folder holding it.
void ShowInTracker(const char* path) {
  if (path == NULL || path[0] == '\0' || be_roster == NULL)
    return;
  BEntry entry(path, true);
  if (entry.InitCheck() != B_OK)
    return;
  if (!entry.IsDirectory()) {
    BEntry parent;
    if (entry.GetParent(&parent) != B_OK)
      return;
    entry = parent;
  }
  entry_ref ref;
  if (entry.GetRef(&ref) == B_OK)
    be_roster->Launch(&ref);
}

class DownloadListItem : public BListItem {
 public:
  explicit DownloadListItem(unsigned int id) : id_(id) {}

  unsigned int id() const { return id_; }
  int state() const { return state_; }
  const std::string& path() const { return path_; }

  void Set(const char* name,
           const char* path,
           long long received,
           long long total,
           long long speed,
           int state) {
    name_ = name != NULL ? name : "";
    path_ = path != NULL ? path : "";
    received_ = received;
    total_ = total;
    speed_ = speed;
    state_ = state;
  }

  void Update(BView* owner, const BFont* font) override {
    BListItem::Update(owner, font);
    font_height fh;
    font->GetHeight(&fh);
    line_ = ceilf(fh.ascent + fh.descent + fh.leading);
    SetHeight(roundf(line_ * 2 + BarHeight() + Padding() * 5));
  }

  void DrawItem(BView* owner, BRect frame, bool complete) override {
    const rgb_color bg = ui_color(IsSelected() ? B_LIST_SELECTED_BACKGROUND_COLOR
                                               : B_LIST_BACKGROUND_COLOR);
    const rgb_color fg = ui_color(IsSelected() ? B_LIST_SELECTED_ITEM_TEXT_COLOR
                                               : B_LIST_ITEM_TEXT_COLOR);
    owner->SetLowColor(bg);
    owner->FillRect(frame, B_SOLID_LOW);

    font_height fh;
    owner->GetFontHeight(&fh);
    const float pad = Padding();
    const float left = frame.left + pad * 2;
    const float right = frame.right - pad * 2;

    // File name.
    owner->SetHighColor(fg);
    BString name(name_.c_str());
    owner->TruncateString(&name, B_TRUNCATE_MIDDLE, right - left);
    owner->DrawString(name.String(),
                      BPoint(left, frame.top + pad + fh.ascent));

    // Progress bar.
    BRect bar(left, frame.top + pad * 2 + line_, right,
              frame.top + pad * 2 + line_ + BarHeight());
    owner->SetHighColor(tint_color(bg, B_DARKEN_2_TINT));
    owner->StrokeRect(bar);
    bar.InsetBy(1, 1);
    owner->SetHighColor(tint_color(bg, B_DARKEN_1_TINT));
    owner->FillRect(bar);
    float fraction = 0.0f;
    if (state_ == kShimDownloadComplete)
      fraction = 1.0f;
    else if (total_ > 0)
      fraction = std::min(1.0f, static_cast<float>(received_) / total_);
    if (fraction > 0.0f) {
      BRect done = bar;
      done.right = bar.left + roundf((bar.Width()) * fraction);
      rgb_color fill = ui_color(B_STATUS_BAR_COLOR);
      if (state_ == kShimDownloadCancelled || state_ == kShimDownloadFailed)
        fill = tint_color(bg, B_DARKEN_3_TINT);
      owner->SetHighColor(fill);
      owner->FillRect(done);
    }

    // Status line.
    std::string status;
    switch (state_) {
      case kShimDownloadComplete:
        status = "Done - " + FormatBytes(received_);
        break;
      case kShimDownloadCancelled:
        status = "Cancelled";
        break;
      case kShimDownloadFailed:
        status = "Failed";
        break;
      default:
        status = FormatBytes(received_);
        if (total_ > 0)
          status += " of " + FormatBytes(total_);
        if (speed_ > 0) {
          status += "  (" + FormatBytes(speed_) + "/s";
          if (total_ > received_) {
            const long long secs = (total_ - received_) / speed_;
            char eta[32];
            if (secs >= 3600)
              snprintf(eta, sizeof(eta), ", %lld:%02lld:%02lld left",
                       secs / 3600, (secs / 60) % 60, secs % 60);
            else
              snprintf(eta, sizeof(eta), ", %lld:%02lld left", secs / 60,
                       secs % 60);
            status += eta;
          }
          status += ")";
        }
        break;
    }
    owner->SetHighColor(tint_color(fg, IsSelected() ? B_NO_TINT
                                                     : B_LIGHTEN_1_TINT));
    owner->DrawString(status.c_str(),
                      BPoint(left, bar.bottom + 1 + pad + fh.ascent));
  }

 private:
  static float BarHeight() { return roundf(10.0f * UiScale()); }

  unsigned int id_;
  std::string name_;
  std::string path_;
  long long received_ = 0;
  long long total_ = -1;
  long long speed_ = 0;
  int state_ = kShimDownloadInProgress;
  float line_ = 14.0f;
};

class DownloadsWindow : public BWindow {
 public:
  DownloadsWindow()
      : BWindow(BRect(160, 160, 160 + 420 * UiScale(), 160 + 300 * UiScale()),
                "Downloads", B_TITLED_WINDOW,
                B_ASYNCHRONOUS_CONTROLS | B_AUTO_UPDATE_SIZE_LIMITS) {
    BView* back = new BView(Bounds(), "back", B_FOLLOW_ALL_SIDES, 0);
    back->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
    AddChild(back);

    const float pad = Padding() * 2;
    BRect bounds = back->Bounds();

    cancel_ = new BButton(BRect(0, 0, 10, 10), "cancel", "Cancel",
                          new BMessage(kMsgDownloadCancel),
                          B_FOLLOW_RIGHT | B_FOLLOW_BOTTOM);
    show_ = new BButton(BRect(0, 0, 10, 10), "show", "Show in folder",
                        new BMessage(kMsgDownloadShow),
                        B_FOLLOW_RIGHT | B_FOLLOW_BOTTOM);
    clear_ = new BButton(BRect(0, 0, 10, 10), "clear", "Clear finished",
                         new BMessage(kMsgDownloadClear),
                         B_FOLLOW_LEFT | B_FOLLOW_BOTTOM);
    BButton* buttons[3] = {cancel_, show_, clear_};
    for (int i = 0; i < 3; ++i)
      buttons[i]->ResizeToPreferred();
    const float bh = cancel_->Bounds().Height();
    const float by = bounds.bottom - pad - bh;
    clear_->MoveTo(pad, by);
    cancel_->MoveTo(bounds.right - pad - cancel_->Bounds().Width(), by);
    show_->MoveTo(cancel_->Frame().left - pad - show_->Bounds().Width(), by);
    for (int i = 0; i < 3; ++i)
      back->AddChild(buttons[i]);

    BRect list_frame(pad, pad, bounds.right - pad - B_V_SCROLL_BAR_WIDTH,
                     by - pad - 2);
    list_ = new BListView(list_frame, "downloads", B_SINGLE_SELECTION_LIST,
                          B_FOLLOW_ALL_SIDES);
    list_->SetSelectionMessage(new BMessage(kMsgDownloadSelect));
    list_->SetInvocationMessage(new BMessage(kMsgDownloadShow));
    back->AddChild(new BScrollView("scroller", list_, B_FOLLOW_ALL_SIDES, 0,
                                   false, true));
    SetSizeLimits(show_->Bounds().Width() + cancel_->Bounds().Width() +
                      clear_->Bounds().Width() + pad * 5,
                  100000, bh * 4, 100000);
    UpdateButtons();
  }

  bool QuitRequested() override {
    Hide();
    return false;
  }

  void MessageReceived(BMessage* message) override {
    switch (message->what) {
      case kMsgDownloadUpdate:
        HandleUpdate(message);
        return;
      case kMsgDownloadSelect:
        UpdateButtons();
        return;
      case kMsgDownloadCancel:
        if (DownloadListItem* item = Selected()) {
          if (item->state() == kShimDownloadInProgress && g_download_cancel)
            g_download_cancel(item->id());
        }
        return;
      case kMsgDownloadShow:
        if (DownloadListItem* item = Selected())
          ShowInTracker(item->path().c_str());
        return;
      case kMsgDownloadClear:
        for (int32 i = list_->CountItems() - 1; i >= 0; --i) {
          DownloadListItem* item =
              static_cast<DownloadListItem*>(list_->ItemAt(i));
          if (item->state() != kShimDownloadInProgress)
            delete list_->RemoveItem(i);
        }
        UpdateButtons();
        return;
      default:
        BWindow::MessageReceived(message);
    }
  }

 private:
  DownloadListItem* Selected() {
    const int32 index = list_->CurrentSelection();
    return index < 0 ? NULL
                     : static_cast<DownloadListItem*>(list_->ItemAt(index));
  }

  void UpdateButtons() {
    DownloadListItem* item = Selected();
    cancel_->SetEnabled(item != NULL &&
                        item->state() == kShimDownloadInProgress);
    show_->SetEnabled(item != NULL && !item->path().empty());
  }

  void HandleUpdate(BMessage* message) {
    const unsigned int id = message->GetUInt32("id", 0);
    const int state = message->GetInt32("state", kShimDownloadInProgress);

    DownloadListItem* item = NULL;
    int32 index = -1;
    for (int32 i = 0; i < list_->CountItems(); ++i) {
      DownloadListItem* candidate =
          static_cast<DownloadListItem*>(list_->ItemAt(i));
      if (candidate->id() == id) {
        item = candidate;
        index = i;
        break;
      }
    }
    const bool is_new = item == NULL;
    if (is_new) {
      // A download the user already cleared does not come back.
      if (state != kShimDownloadInProgress)
        return;
      item = new DownloadListItem(id);
    }
    const int old_state = item->state();
    item->Set(message->GetString("name", ""), message->GetString("path", ""),
              message->GetInt64("received", 0), message->GetInt64("total", -1),
              message->GetInt64("speed", 0), state);
    if (is_new) {
      list_->AddItem(item, 0);
      list_->Select(0);
      if (IsHidden())
        Show();
      else
        Activate();
    } else {
      list_->InvalidateItem(index);
    }

    if (old_state == kShimDownloadInProgress &&
        state == kShimDownloadComplete) {
      // Give the file a MIME type now, so Tracker shows its icon and knows
      // what to open it with.
      update_mime_info(item->path().c_str(), false, true, false);
      ShowInTracker(item->path().c_str());
    }
    UpdateButtons();
  }

  BListView* list_ = NULL;
  BButton* cancel_ = NULL;
  BButton* show_ = NULL;
  BButton* clear_ = NULL;
};

BLocker g_downloads_lock("rchromium downloads");
DownloadsWindow* g_downloads_window = NULL;

// From the toolbar menu: the downloads window, empty if nothing has been
// downloaded yet.
void ShowDownloadsWindow() {
  BAutolock guard(g_downloads_lock);
  if (g_downloads_window == NULL) {
    g_downloads_window = new DownloadsWindow();
    g_downloads_window->Show();
    return;
  }
  if (g_downloads_window->Lock()) {
    if (g_downloads_window->IsHidden())
      g_downloads_window->Show();
    g_downloads_window->Activate(true);
    g_downloads_window->Unlock();
  }
}


// At system shutdown: tell every browser window to close, as its close box
// would, give Chromium 2.5 s to write its profile, then leave. Any other quit
// request is BApplication's.
bool ShimApplication::QuitRequested() {
  bool shutdown = false;
  BMessage* message = CurrentMessage();
  if (message == NULL || message->FindBool("_shutdown_", &shutdown) != B_OK
      || !shutdown) {
    return BApplication::QuitRequested();
  }
  std::vector<ShimWindow*> windows;
  for (int32 i = 0;; i++) {
    BWindow* window = WindowAt(i);
    if (window == NULL)
      break;
    ShimWindow* shim = dynamic_cast<ShimWindow*>(window);
    if (shim != NULL)
      windows.push_back(shim);
  }
  // The delegates post to Chromium's UI thread, which may need the
  // application (a window lock) to finish; this looper is not coming back.
  Unlock();
  for (size_t i = 0; i < windows.size(); i++)
    windows[i]->ShimDelegate()->OnQuitRequested();
  for (int i = 0; i < 25; i++)
    snooze(100000);
  fprintf(stderr,
          "R Chromium: still running 2.5 s into the system shutdown, exiting\n");
  _exit(0);
  return false;
}

// Links and files from other applications. With R Chromium as the default
// browser (packaging/default-browser.sh), Haiku starts the launcher with the
// link; when this profile's browser already runs, the launcher hands the link
// to it as a B_ARGV_RECEIVED message (`hey <team> _ARG ...`) and ends.
// Tracker's "Open with" and drops on the icon arrive as B_REFS_RECEIVED. Each
// address or file opens in a new window, through the handler content_shell
// sets (HaikuShimSetOpenURLHandler); until it is set they wait here.
OpenURLHandler g_open_url_handler = NULL;
BLocker& OpenURLLock() {
  static BLocker lock("open url");
  return lock;
}
std::vector<std::string>& PendingURLs() {
  static std::vector<std::string> pending;
  return pending;
}

void OpenFromOtherApp(const std::string& text) {
  OpenURLHandler handler = NULL;
  {
    BAutolock guard(OpenURLLock());
    handler = g_open_url_handler;
    if (handler == NULL) {
      PendingURLs().push_back(text);
      return;
    }
  }
  handler(text.c_str());
}

// The addresses and files of a command line: every argument after the first
// that is not a switch.
std::vector<std::string> NonSwitchArgs(int32 argc, const char* const* argv) {
  std::vector<std::string> args;
  for (int32 i = 1; i < argc; i++) {
    if (argv[i] != NULL && argv[i][0] != '\0' && argv[i][0] != '-')
      args.push_back(argv[i]);
  }
  return args;
}

void ReplyOpened(BMessage* message) {
  // The launcher waits for this answer: without it (an older browser, which
  // ignores the message) it starts a browser of its own instead.
  if (message == NULL || !message->IsSourceWaiting())
    return;
  BMessage reply(B_REPLY);
  reply.AddBool("rchromium:opened", true);
  message->SendReply(&reply);
}

bool g_startup_args_checked = false;

void ShimApplication::ArgvReceived(int32 argc, char** argv) {
  BMessage* message = CurrentMessage();
  // BApplication posts the browser's own command line to itself at start;
  // the browser opens that by itself.
  if (message == NULL || !message->IsSourceRemote())
    return;
  const char* cwd = NULL;
  if (message->FindString("cwd", &cwd) != B_OK)
    cwd = NULL;
  std::vector<std::string> items = NonSwitchArgs(argc, argv);
  // The roster can also send a browser it has just started (through the
  // launcher, which becomes the browser) the arguments it was started with.
  // Those are on the command line already: open them once.
  if (!g_startup_args_checked) {
    g_startup_args_checked = true;
    if (!items.empty() && items == NonSwitchArgs(__libc_argc, __libc_argv)) {
      ReplyOpened(message);
      return;
    }
  }
  for (size_t i = 0; i < items.size(); i++) {
    std::string item = items[i];
    // A relative file name, from a shell somewhere else.
    if (item[0] != '/' && item.find(':') == std::string::npos && cwd != NULL) {
      BPath path(cwd, item.c_str());
      if (path.InitCheck() == B_OK && BEntry(path.Path()).Exists())
        item = path.Path();
    }
    OpenFromOtherApp(item);
  }
  ReplyOpened(message);
}

void ShimApplication::RefsReceived(BMessage* message) {
  entry_ref ref;
  for (int32 i = 0; message->FindRef("refs", i, &ref) == B_OK; i++) {
    BPath path(&ref);
    if (path.InitCheck() == B_OK)
      OpenFromOtherApp(path.Path());
  }
  ReplyOpened(message);
}

int32 WaitForTeam(void* data) {
  status_t result;
  wait_for_thread(static_cast<thread_id>(reinterpret_cast<addr_t>(data)),
                  &result);
  return 0;
}

// "Default browser..." in the menu: default-browser.sh, next to the launcher
// (one directory up from bin/R Chromium in the packages), shows what R
// Chromium is and offers to make it the default web browser or to stop.
void RunDefaultBrowserScript() {
  BPath script;
  image_info info;
  int32 cookie = 0;
  while (get_next_image_info(B_CURRENT_TEAM, &cookie, &info) == B_OK) {
    if (info.type != B_APP_IMAGE)
      continue;
    BPath dir;
    if (BPath(info.name).GetParent(&dir) != B_OK)
      break;
    static const char* const kPlaces[] = {"default-browser.sh",
                                          "../default-browser.sh"};
    for (size_t i = 0; i < sizeof(kPlaces) / sizeof(kPlaces[0]); i++) {
      BPath candidate(dir.Path(), kPlaces[i], true);
      if (candidate.InitCheck() == B_OK && BEntry(candidate.Path()).Exists()) {
        script = candidate;
        break;
      }
    }
    break;
  }
  if (script.InitCheck() != B_OK) {
    BAlert* alert = new BAlert("Default browser",
                               "default-browser.sh is missing from R "
                               "Chromium's folder: reinstall the package.",
                               "OK", NULL, NULL, B_WIDTH_AS_USUAL,
                               B_STOP_ALERT);
    alert->Go(NULL);
    return;
  }
  const char* args[] = {"/bin/sh", script.Path(), "ask", NULL};
  thread_id team = load_image(3, args, const_cast<const char**>(environ));
  if (team < B_OK)
    return;
  resume_thread(team);
  // Collect its exit status, so it does not linger as a dead child.
  thread_id waiter = spawn_thread(WaitForTeam, "default browser",
                                  B_LOW_PRIORITY,
                                  reinterpret_cast<void*>(
                                      static_cast<addr_t>(team)));
  if (waiter >= B_OK)
    resume_thread(waiter);
}

// Out of memory. One alert at a time: a page that keeps running out would
// otherwise stack them up.
std::atomic<int32> g_oom_alert_up(0);

int32 OutOfMemoryAlertThread(void* data) {
  std::string* text = static_cast<std::string*>(data);
  BAlert* alert = new BAlert("Not enough memory", text->c_str(), "OK", NULL,
                             NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT);
  delete text;
  alert->SetShortcut(0, B_ESCAPE);
  alert->Go();
  g_oom_alert_up.store(0);
  return 0;
}

}  // namespace

extern "C" void HaikuShimSetDownloadCancelHandler(
    DownloadCancelHandler handler) {
  g_download_cancel = handler;
}

extern "C" void HaikuShimDownloadUpdate(unsigned int id,
                                        const char* file_name,
                                        const char* full_path,
                                        long long received,
                                        long long total,
                                        long long bytes_per_second,
                                        int state) {
  if (be_app == NULL)
    return;
  {
    BAutolock guard(g_downloads_lock);
    if (g_downloads_window == NULL) {
      g_downloads_window = new DownloadsWindow();
      // Run the looper hidden; the first download shows it.
      g_downloads_window->Hide();
      g_downloads_window->Show();
    }
  }
  BMessage message(kMsgDownloadUpdate);
  message.AddUInt32("id", id);
  message.AddString("name", file_name != NULL ? file_name : "");
  message.AddString("path", full_path != NULL ? full_path : "");
  message.AddInt64("received", received);
  message.AddInt64("total", total);
  message.AddInt64("speed", bytes_per_second);
  message.AddInt32("state", state);
  g_downloads_window->PostMessage(&message);
}

extern "C" void HaikuShimSetOpenURLHandler(OpenURLHandler handler) {
  std::vector<std::string> pending;
  {
    BAutolock guard(OpenURLLock());
    g_open_url_handler = handler;
    if (handler != NULL)
      pending.swap(PendingURLs());
  }
  for (size_t i = 0; i < pending.size(); i++)
    handler(pending[i].c_str());
}

extern "C" void HaikuShimShowInTracker(const char* path) {
  ShowInTracker(path);
}

// ------------------------------------------------------------------ clipboard

namespace {

// Hears B_CLIPBOARD_CHANGED from the registrar, on a looper of its own: the
// application's looper is not ours to extend.
class ClipboardWatcher : public BLooper {
 public:
  explicit ClipboardWatcher(ClipboardChangedHandler handler)
      : BLooper("rchromium clipboard"), handler_(handler) {}

  void MessageReceived(BMessage* message) {
    if (message->what == B_CLIPBOARD_CHANGED) {
      handler_();
      return;
    }
    BLooper::MessageReceived(message);
  }

 private:
  ClipboardChangedHandler handler_;
};

}  // namespace

extern "C" void HaikuShimClipboardWatch(ClipboardChangedHandler handler) {
  static ClipboardWatcher* watcher = NULL;
  if (watcher != NULL || handler == NULL || be_clipboard == NULL)
    return;
  watcher = new ClipboardWatcher(handler);
  watcher->Run();
  be_clipboard->StartWatching(BMessenger(watcher));
}

extern "C" unsigned int HaikuShimClipboardWrite(int count,
                                                const char* const* types,
                                                const void* const* data,
                                                const size_t* sizes) {
  if (be_clipboard == NULL || !be_clipboard->Lock())
    return 0;
  be_clipboard->Clear();
  BMessage* clip = be_clipboard->Data();
  if (clip != NULL) {
    for (int i = 0; i < count; i++) {
      clip->AddData(types[i], B_MIME_TYPE, data[i],
                    static_cast<ssize_t>(sizes[i]));
    }
  }
  unsigned int written = 0;
  if (be_clipboard->Commit() == B_OK)
    written = be_clipboard->LocalCount();
  be_clipboard->Unlock();
  return written;
}

extern "C" unsigned int HaikuShimClipboardCount() {
  return be_clipboard != NULL ? be_clipboard->SystemCount() : 0;
}

extern "C" void* HaikuShimClipboardRead(const char* type, size_t* size) {
  *size = 0;
  if (be_clipboard == NULL || !be_clipboard->Lock())
    return NULL;
  void* copy = NULL;
  const void* data = NULL;
  ssize_t length = 0;
  BMessage* clip = be_clipboard->Data();
  if (clip != NULL &&
      clip->FindData(type, B_MIME_TYPE, &data, &length) == B_OK &&
      data != NULL && length >= 0) {
    copy = malloc(length > 0 ? length : 1);
    if (copy != NULL) {
      memcpy(copy, data, length);
      *size = static_cast<size_t>(length);
    }
  }
  be_clipboard->Unlock();
  return copy;
}

extern "C" char* HaikuShimClipboardTypes(size_t* size) {
  *size = 0;
  if (be_clipboard == NULL || !be_clipboard->Lock())
    return NULL;
  std::string list;
  BMessage* clip = be_clipboard->Data();
  if (clip != NULL) {
    char* name = NULL;
    type_code type = 0;
    for (int32 i = 0; clip->GetInfo(B_MIME_TYPE, i, &name, &type) == B_OK;
         i++) {
      if (name != NULL && name[0] != '\0') {
        list += name;
        list += '\0';
      }
    }
  }
  be_clipboard->Unlock();
  if (list.empty())
    return NULL;
  char* out = static_cast<char*>(malloc(list.size()));
  if (out != NULL) {
    memcpy(out, list.data(), list.size());
    *size = list.size();
  }
  return out;
}

extern "C" void HaikuShimEnsureApp() {
  if (g_app_started) {
    return;
  }
  g_app_started = true;

  // Haiku's own semaphore rather than a Chromium primitive: this runs during
  // InitializeUI on the UI thread, where Chromium's thread restrictions
  // disallow blocking on a sync primitive.
  g_app_ready = create_sem(0, "haiku app ready");
  if (g_app_ready < B_OK) {
    return;
  }

  thread_id thread =
      spawn_thread(AppThreadEntry, "HaikuApp", B_NORMAL_PRIORITY, NULL);
  if (thread < B_OK) {
    delete_sem(g_app_ready);
    g_app_ready = -1;
    return;
  }
  resume_thread(thread);

  status_t status;
  do {
    status = acquire_sem(g_app_ready);
  } while (status == B_INTERRUPTED);
}

extern "C" NativeWindow* HaikuShimCreateWindow(float x,
                                               float y,
                                               float width,
                                               float height,
                                               bool has_frame,
                                               bool with_toolbar,
                                               Delegate* delegate) {
  BRect frame(x, y, x + width - 1, y + height - 1);
  return new ShimWindow(frame, has_frame, with_toolbar, delegate);
}

extern "C" void HaikuShimScreenFrame(float out_xywh[4]) {
  BScreen screen(B_MAIN_SCREEN_ID);
  BRect f = screen.Frame();
  out_xywh[0] = f.left;
  out_xywh[1] = f.top;
  out_xywh[2] = f.Width() + 1;
  out_xywh[3] = f.Height() + 1;
}

namespace {

// Box-filter a rectangle of the source into one destination pixel. Averaging
// rather than nearest neighbour because these are large downscales -- a
// 512x512 manifest icon into 16x16 -- and a nearest neighbour at that ratio
// keeps one pixel in a thousand and looks like noise.
unsigned int AverageIconPixels(const unsigned int* argb,
                               int width,
                               int height,
                               int x0,
                               int y0,
                               int x1,
                               int y1) {
  if (x1 <= x0) x1 = x0 + 1;
  if (y1 <= y0) y1 = y0 + 1;
  if (x1 > width) x1 = width;
  if (y1 > height) y1 = height;

  unsigned int a_sum = 0, r_sum = 0, g_sum = 0, b_sum = 0, n = 0;
  for (int y = y0; y < y1; ++y) {
    for (int x = x0; x < x1; ++x) {
      const unsigned int px = argb[y * width + x];
      const unsigned int a = (px >> 24) & 0xff;
      // Weight colour by coverage so a transparent edge does not drag the
      // average toward whatever colour happens to sit behind it.
      a_sum += a;
      r_sum += ((px >> 16) & 0xff) * a;
      g_sum += ((px >> 8) & 0xff) * a;
      b_sum += (px & 0xff) * a;
      ++n;
    }
  }
  if (n == 0 || a_sum == 0) return 0;
  const unsigned int a = a_sum / n;
  return (a << 24) | ((r_sum / a_sum) << 16) | ((g_sum / a_sum) << 8) |
         (b_sum / a_sum);
}

// B_RGBA32 is byte order B, G, R, A on a little-endian machine, premultiplied.
bool FillIconBitmap(BBitmap* bitmap,
                    const unsigned int* argb,
                    int width,
                    int height,
                    int side) {
  uint8* bits = static_cast<uint8*>(bitmap->Bits());
  if (bits == NULL) return false;
  const int32 row_bytes = bitmap->BytesPerRow();
  for (int y = 0; y < side; ++y) {
    uint8* row = bits + y * row_bytes;
    for (int x = 0; x < side; ++x) {
      const unsigned int px =
          AverageIconPixels(argb, width, height, x * width / side,
                            y * height / side, (x + 1) * width / side,
                            (y + 1) * height / side);
      const unsigned int a = (px >> 24) & 0xff;
      row[x * 4 + 0] = static_cast<uint8>(((px & 0xff) * a) / 255);
      row[x * 4 + 1] = static_cast<uint8>((((px >> 8) & 0xff) * a) / 255);
      row[x * 4 + 2] = static_cast<uint8>((((px >> 16) & 0xff) * a) / 255);
      row[x * 4 + 3] = static_cast<uint8>(a);
    }
  }
  return true;
}

}  // namespace

bool HaikuShimSetFileIcon(const char* path,
                          const unsigned int* argb,
                          int width,
                          int height) {
  if (path == NULL || argb == NULL || width <= 0 || height <= 0) return false;

  BNode node(path);
  if (node.InitCheck() != B_OK) return false;
  BNodeInfo info(&node);
  if (info.InitCheck() != B_OK) return false;

  bool any = false;
  const int sides[2] = {32, 16};
  const icon_size which[2] = {B_LARGE_ICON, B_MINI_ICON};
  for (int i = 0; i < 2; ++i) {
    BBitmap bitmap(BRect(0, 0, sides[i] - 1, sides[i] - 1), B_RGBA32);
    if (bitmap.InitCheck() != B_OK) continue;
    if (!FillIconBitmap(&bitmap, argb, width, height, sides[i])) continue;
    if (info.SetIcon(&bitmap, which[i]) == B_OK) any = true;
  }
  return any;
}

extern "C" void HaikuShimNotifyOutOfMemory(const char* page) {
  if (be_app == NULL)
    return;
  int32 expected = 0;
  if (!g_oom_alert_up.compare_exchange_strong(expected, 1))
    return;
  std::string* text = new std::string(
      "There is not enough memory to show this page, so it was stopped.");
  if (page != NULL && page[0] != '\0') {
    text->append("\n\n");
    text->append(page);
  }
  text->append(
      "\n\nClose some windows or applications to free memory, then press "
      "Reload.");
  thread_id thread = spawn_thread(OutOfMemoryAlertThread,
                                  "out of memory alert", B_NORMAL_PRIORITY,
                                  text);
  if (thread < B_OK) {
    delete text;
    g_oom_alert_up.store(0);
    return;
  }
  if (resume_thread(thread) != B_OK)
    g_oom_alert_up.store(0);
}


// ---------------------------------------------------------------- passkeys
//
// R Chromium's own platform authenticator. Chromium (content/shell/browser/
// haiku_passkeys.cc) does the cryptography and decides what to ask; this part
// keeps the keys in the Haiku KeyStore and draws the dialogs that ask for the
// R Chromium PIN.

namespace {

// Korean when it is the user's first language in the Locale preferences,
// English otherwise. Read from the preflet's settings file, as
// BLocaleRoster does, so the shim does not need liblocale.
bool PreferKorean() {
  static int cached = -1;
  if (cached < 0) {
    int korean = 0;
    BPath path;
    BFile file;
    BMessage settings;
    const char* language = NULL;
    if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) == B_OK &&
        path.Append("Locale settings") == B_OK &&
        file.SetTo(path.Path(), B_READ_ONLY) == B_OK &&
        settings.Unflatten(&file) == B_OK &&
        settings.FindString("language", 0, &language) == B_OK &&
        language != NULL && strncmp(language, "ko", 2) == 0) {
      korean = 1;
    }
    cached = korean;
  }
  return cached == 1;
}

const char* Tr(const char* english, const char* korean) {
  return PreferKorean() ? korean : english;
}

// Replaces "%1" and "%2" in `pattern`.
std::string Fill(const char* pattern, const std::string& one,
                 const std::string& two = std::string()) {
  std::string out;
  for (const char* p = pattern; *p != '\0'; ++p) {
    if (p[0] == '%' && (p[1] == '1' || p[1] == '2')) {
      out += p[1] == '1' ? one : two;
      ++p;
      continue;
    }
    out += *p;
  }
  return out;
}

// ---- KeyStore

status_t EnsureKeyring(BKeyStore& store, const char* keyring) {
  const status_t result = store.AddKeyring(keyring);
  return result == B_NAME_IN_USE ? B_OK : result;
}

int ShimKeyStoreStatus(status_t status) {
  if (status == B_OK)
    return kShimKeyStoreOk;
  if (status == B_NOT_ALLOWED)
    return kShimKeyStoreDenied;
  return kShimKeyStoreFailed;
}

void AppendLengthPrefixed(std::string* out, const void* data, size_t size) {
  const uint32 length = static_cast<uint32>(size);
  const unsigned char bytes[4] = {
      static_cast<unsigned char>(length & 0xff),
      static_cast<unsigned char>((length >> 8) & 0xff),
      static_cast<unsigned char>((length >> 16) & 0xff),
      static_cast<unsigned char>((length >> 24) & 0xff)};
  out->append(reinterpret_cast<const char*>(bytes), 4);
  if (size > 0)
    out->append(static_cast<const char*>(data), size);
}

// Finds the key called `identifier` by enumerating the keyring. GetKey would
// do it in one call, but it is a separate permission in keystore_server and
// would mean one more "Application keyring access" question for the user.
status_t FindKeyByIdentifier(BKeyStore& store, const char* keyring,
                             const char* identifier, BKey* found) {
  uint32 cookie = 0;
  while (true) {
    BKey key;
    const status_t result = store.GetNextKey(keyring, B_KEY_TYPE_ANY,
                                             B_KEY_PURPOSE_ANY, cookie, key);
    if (result != B_OK)
      return result;
    if (strcmp(key.Identifier(), identifier) == 0) {
      *found = key;
      return B_OK;
    }
  }
}

// ---- The passkey dialog

const uint32 kMsgPasskeyOk = 'rpkO';
const uint32 kMsgPasskeyCancel = 'rpkC';
const uint32 kMsgPasskeyCloseSilently = 'rpkQ';

BLocker g_passkey_prompts_lock("rchromium passkey prompts");
std::vector<std::pair<int, BMessenger> > g_passkey_prompts;

void RegisterPasskeyPrompt(int id, BWindow* window) {
  BAutolock guard(g_passkey_prompts_lock);
  g_passkey_prompts.push_back(std::make_pair(id, BMessenger(window)));
}

void UnregisterPasskeyPrompt(int id) {
  BAutolock guard(g_passkey_prompts_lock);
  for (size_t i = 0; i < g_passkey_prompts.size(); ++i) {
    if (g_passkey_prompts[i].first == id) {
      g_passkey_prompts.erase(g_passkey_prompts.begin() + i);
      return;
    }
  }
}

// Splits `text` into lines no wider than `width` in `font`: at spaces, and
// inside a word only if the word alone is too wide (whole UTF-8 characters).
// "\n" starts a new line; an empty line stays.
std::vector<std::string> WrapText(const BFont& font, const std::string& text,
                                  float width) {
  std::vector<std::string> lines;
  size_t start = 0;
  while (start <= text.size()) {
    size_t end = text.find('\n', start);
    if (end == std::string::npos)
      end = text.size();
    const std::string paragraph = text.substr(start, end - start);
    std::string line;
    size_t i = 0;
    while (i < paragraph.size()) {
      size_t space = paragraph.find(' ', i);
      if (space == std::string::npos)
        space = paragraph.size();
      std::string word = paragraph.substr(i, space - i);
      i = space + 1;
      std::string candidate = line.empty() ? word : line + " " + word;
      if (font.StringWidth(candidate.c_str()) <= width) {
        line = candidate;
        continue;
      }
      if (!line.empty()) {
        lines.push_back(line);
        line.clear();
      }
      // A word wider than the line on its own: break it by characters.
      while (font.StringWidth(word.c_str()) > width) {
        size_t cut = 0;
        size_t next = 0;
        while (next < word.size()) {
          size_t n = next + 1;
          while (n < word.size() && (word[n] & 0xc0) == 0x80)
            ++n;
          if (font.StringWidth(word.substr(0, n).c_str()) > width)
            break;
          cut = next = n;
        }
        if (cut == 0) {
          cut = 1;
          while (cut < word.size() && (word[cut] & 0xc0) == 0x80)
            ++cut;
        }
        lines.push_back(word.substr(0, cut));
        word = word.substr(cut);
      }
      line = word;
    }
    lines.push_back(line);
    if (end == text.size())
      break;
    start = end + 1;
  }
  return lines;
}

class PasskeyWindow : public BWindow {
 public:
  PasskeyWindow(int id, const PasskeyPrompt& prompt,
                PasskeyPromptHandler handler)
      : BWindow(BRect(0, 0, 100, 100),
                Tr("R Chromium passkey", "R Chromium 패스키"),
                B_TITLED_WINDOW_LOOK, B_MODAL_APP_WINDOW_FEEL,
                B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_NOT_MINIMIZABLE |
                    B_ASYNCHRONOUS_CONTROLS | B_AUTO_UPDATE_SIZE_LIMITS |
                    B_CLOSE_ON_ESCAPE),
        id_(id),
        kind_(prompt.kind),
        handler_(handler),
        min_pin_length_(prompt.min_pin_length > 0 ? prompt.min_pin_length : 4) {
    const std::string rp = prompt.rp_id != NULL ? prompt.rp_id : "";
    const std::string user = prompt.user_name != NULL ? prompt.user_name : "";
    std::string heading;
    std::string text;
    bool notice = false;
    switch (kind_) {
      case kShimPasskeySetPin:
        heading = Tr("Set a passkey PIN", "패스키 PIN 설정");
        text = Fill(Tr("R Chromium keeps passkeys on this computer, "
                       "encrypted with a PIN, and asks for it each time one "
                       "is made or used. Choose a PIN of at least %1 "
                       "characters (letters or digits) and enter it twice.",
                       "R Chromium은 패스키를 PIN으로 암호화해 이 컴퓨터에 "
                       "저장하고, 패스키를 만들거나 쓸 때마다 PIN을 묻습니다. "
                       "%1자 이상(숫자나 문자)의 PIN을 정해 두 번 입력하세요."),
                    std::to_string(min_pin_length_));
        break;
      case kShimPasskeyChangePin:
        heading = Tr("Change the passkey PIN", "패스키 PIN 변경");
        text = Fill(Tr("Enter the current R Chromium PIN, then a new one of "
                       "at least %1 characters, twice. Every saved passkey "
                       "is encrypted again with the new PIN.",
                       "현재 R Chromium PIN을 입력한 다음, %1자 이상의 새 "
                       "PIN을 두 번 입력하세요. 저장된 패스키는 모두 새 "
                       "PIN으로 다시 암호화됩니다."),
                    std::to_string(min_pin_length_));
        break;
      case kShimPasskeyPinChanged:
        notice = true;
        heading = Tr("PIN changed", "PIN 변경됨");
        text = Tr("Your passkeys are now encrypted with the new R Chromium "
                  "PIN. Use it from now on.",
                  "패스키가 새 R Chromium PIN으로 암호화되었습니다. 앞으로는 "
                  "새 PIN을 쓰세요.");
        break;
      case kShimPasskeyNoPin:
        notice = true;
        heading = Tr("No PIN yet", "아직 PIN 없음");
        text = Tr("R Chromium sets its PIN when you create the first "
                  "passkey.",
                  "R Chromium PIN은 첫 패스키를 만들 때 정합니다.");
        break;
      case kShimPasskeyCreate:
        heading = Tr("Create a passkey", "패스키 만들기");
        text = Fill(Tr("Save a passkey for %1 on %2 in R Chromium?\n"
                       "Enter your R Chromium PIN to continue.",
                       "%2의 %1 계정 패스키를 R Chromium에 저장할까요?\n"
                       "계속하려면 R Chromium PIN을 입력하세요."),
                    user.empty() ? Tr("this account", "이") : user, rp);
        break;
      case kShimPasskeyGet:
        heading = Tr("Sign in with a passkey", "패스키로 로그인");
        text = Fill(prompt.account_count > 1
                        ? Tr("Choose an account to sign in to %1 with, and "
                             "enter your R Chromium PIN.",
                             "%1에 로그인할 계정을 고르고 R Chromium PIN을 "
                             "입력하세요.")
                        : Tr("Sign in to %1 as %2?\n"
                             "Enter your R Chromium PIN to continue.",
                             "%1에 %2(으)로 로그인할까요?\n"
                             "계속하려면 R Chromium PIN을 입력하세요."),
                    rp,
                    prompt.account_count > 0 && prompt.accounts[0] != NULL
                        ? prompt.accounts[0]
                        : "");
        break;
      case kShimPasskeyNoPasskey:
        notice = true;
        heading = Tr("No passkey", "패스키 없음");
        text = Fill(Tr("R Chromium has no passkey for %1 on this computer. "
                       "Sign in another way.",
                       "이 컴퓨터의 R Chromium에는 %1의 패스키가 없습니다. "
                       "다른 방법으로 로그인하세요."),
                    rp);
        break;
      case kShimPasskeyExcluded:
        notice = true;
        heading = Tr("Passkey already saved", "이미 저장된 패스키");
        text = Fill(Tr("R Chromium already has a passkey for this account on "
                       "%1.",
                       "R Chromium에 이미 %1의 이 계정 패스키가 있습니다."),
                    rp);
        break;
      case kShimPasskeyLocked:
        notice = true;
        heading = Tr("PIN locked", "PIN 잠김");
        text = Fill(Tr("The PIN was entered wrongly too many times. Try "
                       "again in %1 minutes.",
                       "PIN을 너무 여러 번 틀렸습니다. %1분 뒤에 다시 "
                       "시도하세요."),
                    std::to_string(prompt.minutes > 0 ? prompt.minutes : 1));
        break;
      case kShimPasskeyDenied:
        notice = true;
        heading = Tr("Keyring access denied", "키링 접근 거부됨");
        text = Tr("R Chromium keeps passkeys in the \"" HAIKU_SHIM_PASSKEY_KEYRING
                  "\" keyring, and access to it was disallowed. Allow it "
                  "when the system asks, to use passkeys.",
                  "R Chromium은 패스키를 \"" HAIKU_SHIM_PASSKEY_KEYRING
                  "\" 키링에 저장하는데, 접근이 거부되었습니다. 패스키를 "
                  "쓰려면 시스템이 물을 때 허용하세요.");
        break;
      default:
        notice = true;
        heading = Tr("Passkeys unavailable", "패스키를 쓸 수 없음");
        text = Tr("R Chromium could not reach the Haiku KeyStore, where it "
                  "keeps passkeys.",
                  "R Chromium이 패스키를 저장하는 Haiku 키스토어에 접근하지 "
                  "못했습니다.");
        break;
    }

    const float scale = UiScale();
    const float width = roundf(380.0f * scale);

    BStringView* heading_view = new BStringView("heading", heading.c_str());
    BFont bold(be_bold_font);
    bold.SetSize(be_bold_font->Size() * 1.15f);
    heading_view->SetFont(&bold);

    // The message as lines of BStringViews, wrapped here: a word-wrapped
    // BTextView gets no height in a layout until it has a width, and the
    // window was sized without it.
    BGroupLayout* layout = BLayoutBuilder::Group<>(this, B_VERTICAL)
                               .SetInsets(B_USE_WINDOW_SPACING)
                               .Add(heading_view)
                               .Layout();
    // Added once the group is in the window's layout, so that the views
    // become the window's children.
    BGroupLayout* message = new BGroupLayout(B_VERTICAL, 0);
    layout->AddItem(message);
    for (const std::string& line : WrapText(*be_plain_font, text, width)) {
      message->AddView(new BStringView(NULL, line.c_str()));
    }
    layout->AddItem(
        BSpaceLayoutItem::CreateVerticalStrut(be_plain_font->Size() * 0.3f));

    if (kind_ == kShimPasskeyGet && prompt.account_count > 1) {
      accounts_ = new BListView("accounts", B_SINGLE_SELECTION_LIST);
      for (int i = 0; i < prompt.account_count; ++i) {
        accounts_->AddItem(new BStringItem(
            prompt.accounts[i] != NULL ? prompt.accounts[i] : ""));
      }
      accounts_->Select(0);
      BScrollView* scroller =
          new BScrollView("accounts scroller", accounts_, 0, false, true);
      const float row = be_plain_font->Size() * 1.6f;
      const int rows = prompt.account_count < 5 ? prompt.account_count : 5;
      scroller->SetExplicitMinSize(BSize(width, row * rows + 6));
      scroller->SetExplicitMaxSize(BSize(width, row * rows + 6));
      layout->AddView(scroller);
    }

    if (!notice) {
      const bool change = kind_ == kShimPasskeyChangePin;
      const bool new_pin = kind_ == kShimPasskeySetPin || change;
      BLayoutBuilder::Grid<> grid(B_USE_DEFAULT_SPACING, B_USE_SMALL_SPACING);
      int row = 0;
      if (change) {
        current_ = new BTextControl("current",
                                    Tr("Current PIN:", "현재 PIN:"), "", NULL);
        current_->TextView()->HideTyping(true);
        current_->TextView()->SetMaxBytes(63);
        grid.AddTextControl(current_, 0, row++);
      }
      pin_ = new BTextControl("pin", new_pin ? Tr("New PIN:", "새 PIN:")
                                             : Tr("PIN:", "PIN:"),
                              "", NULL);
      pin_->TextView()->HideTyping(true);
      pin_->TextView()->SetMaxBytes(63);
      grid.AddTextControl(pin_, 0, row++);
      if (new_pin) {
        confirm_ = new BTextControl("confirm", Tr("Confirm PIN:", "PIN 확인:"),
                                    "", NULL);
        confirm_->TextView()->HideTyping(true);
        confirm_->TextView()->SetMaxBytes(63);
        grid.AddTextControl(confirm_, 0, row++);
      }
      layout->AddItem(grid.Layout());
    }

    error_ = new BStringView("error", "");
    error_->SetHighColor(ui_color(B_FAILURE_COLOR));
    layout->AddView(error_);
    if (prompt.wrong_pin) {
      ShowError(prompt.tries_left > 0
                    ? Fill(Tr("Wrong PIN. %1 tries left before it locks.",
                              "PIN이 틀렸습니다. %1번 더 틀리면 잠깁니다."),
                           std::to_string(prompt.tries_left))
                    : std::string(Tr("Wrong PIN.", "PIN이 틀렸습니다.")));
    } else {
      error_->Hide();
    }

    BButton* ok = new BButton("ok",
                              notice ? Tr("OK", "확인")
                                     : kind_ == kShimPasskeySetPin
                                           ? Tr("Set PIN", "PIN 설정")
                                     : kind_ == kShimPasskeyChangePin
                                           ? Tr("Change PIN", "PIN 변경")
                                           : Tr("Continue", "계속"),
                              new BMessage(kMsgPasskeyOk));
    BGroupLayout* buttons = BLayoutBuilder::Group<>(B_HORIZONTAL)
                                .AddGlue()
                                .Layout();
    if (!notice) {
      buttons->AddView(new BButton("cancel", Tr("Cancel", "취소"),
                                   new BMessage(kMsgPasskeyCancel)));
    }
    buttons->AddView(ok);
    layout->AddItem(buttons);
    SetDefaultButton(ok);

    ResizeToPreferred();
    if (current_ != NULL)
      current_->MakeFocus(true);
    else if (pin_ != NULL)
      pin_->MakeFocus(true);

    RegisterPasskeyPrompt(id_, this);
    CenterOnScreen();
  }

  void MessageReceived(BMessage* message) override {
    switch (message->what) {
      case kMsgPasskeyOk:
        Accept();
        return;
      case kMsgPasskeyCancel:
        Finish(false, "", -1);
        return;
      case kMsgPasskeyCloseSilently:
        done_ = true;
        UnregisterPasskeyPrompt(id_);
        Quit();
        return;
    }
    BWindow::MessageReceived(message);
  }

  // The close box and Escape.
  bool QuitRequested() override {
    if (!done_) {
      done_ = true;
      UnregisterPasskeyPrompt(id_);
      if (handler_ != NULL)
        handler_(id_, false, "", -1);
    }
    return true;
  }

 private:
  void ShowError(const std::string& text) {
    error_->SetText(text.c_str());
    if (error_->IsHidden())
      error_->Show();
  }

  void Accept() {
    if (pin_ == NULL) {
      Finish(true, "", -1);
      return;
    }
    std::string current;
    if (current_ != NULL) {
      current = current_->Text();
      if (current.empty()) {
        ShowError(Tr("Enter the current PIN.", "현재 PIN을 입력하세요."));
        current_->MakeFocus(true);
        return;
      }
    }
    const std::string pin = pin_->Text();
    if (static_cast<int>(pin.size()) < min_pin_length_) {
      ShowError(Fill(Tr("The PIN has at least %1 characters.",
                        "PIN은 %1자 이상입니다."),
                     std::to_string(min_pin_length_)));
      pin_->MakeFocus(true);
      return;
    }
    if (confirm_ != NULL && pin != confirm_->Text()) {
      ShowError(Tr("The two PINs are not the same.",
                   "두 PIN이 서로 다릅니다."));
      confirm_->SetText("");
      confirm_->MakeFocus(true);
      return;
    }
    int account = -1;
    if (kind_ == kShimPasskeyGet) {
      account = accounts_ != NULL ? accounts_->CurrentSelection() : 0;
      if (account < 0)
        account = 0;
    }
    if (current_ != NULL) {
      // The current PIN, then the new one; `account` says where they meet.
      std::string both = current + pin;
      Finish(true, both.c_str(), static_cast<int>(current.size()));
      std::fill(both.begin(), both.end(), '\0');
      std::fill(current.begin(), current.end(), '\0');
      return;
    }
    Finish(true, pin.c_str(), account);
  }

  void Finish(bool accepted, const char* pin, int account) {
    if (done_)
      return;
    done_ = true;
    UnregisterPasskeyPrompt(id_);
    if (handler_ != NULL)
      handler_(id_, accepted, pin, account);
    if (current_ != NULL)
      current_->SetText("");
    if (pin_ != NULL)
      pin_->SetText("");
    if (confirm_ != NULL)
      confirm_->SetText("");
    Quit();
  }

  const int id_;
  const int kind_;
  PasskeyPromptHandler handler_;
  const int min_pin_length_;
  bool done_ = false;
  BTextControl* current_ = NULL;
  BTextControl* pin_ = NULL;
  BTextControl* confirm_ = NULL;
  BListView* accounts_ = NULL;
  BStringView* error_ = NULL;
};

// ---- The passkeys window (menu -> Passkeys...)

const uint32 kMsgPasskeysSelect = 'rpkS';
const uint32 kMsgPasskeysDelete = 'rpkD';
const uint32 kMsgPasskeysReset = 'rpkR';
const uint32 kMsgPasskeysChangePin = 'rpkP';

// Set by Chromium (HaikuShimSetPasskeyChangePinHandler).
PasskeyChangePinHandler g_passkey_change_pin_handler = NULL;

// One "key=hex" line of a record that content/shell/browser/
// haiku_passkeys.cc wrote.
std::string RecordField(const std::string& record, const char* name) {
  const std::string key = std::string(name) + "=";
  size_t at = 0;
  while (at < record.size()) {
    size_t end = record.find('\n', at);
    if (end == std::string::npos)
      end = record.size();
    if (record.compare(at, key.size(), key) == 0) {
      std::string out;
      for (size_t i = at + key.size(); i + 1 < end; i += 2) {
        char hex[3] = {record[i], record[i + 1], 0};
        out += static_cast<char>(strtol(hex, NULL, 16));
      }
      return out;
    }
    at = end + 1;
  }
  return std::string();
}

// The PIN record: "pin" (format 1) or "pin-<id>" (format 2).
bool IsPinRecord(const char* identifier) {
  return strcmp(identifier, "pin") == 0 || strncmp(identifier, "pin-", 4) == 0;
}

// One passkey, by credential id. A passkey can be in the keyring more than
// once for a moment -- while it is encrypted again under a new PIN, the new
// record is written before the old one is removed -- and is listed once.
class PasskeyListItem : public BStringItem {
 public:
  PasskeyListItem(const char* label, const std::string& credential)
      : BStringItem(label), credential_(credential) {}
  const std::string& credential() const { return credential_; }

 private:
  std::string credential_;
};

class PasskeysWindow : public BWindow {
 public:
  PasskeysWindow()
      : BWindow(BRect(0, 0, 100, 100), Tr("Passkeys", "패스키"),
                B_TITLED_WINDOW,
                B_ASYNCHRONOUS_CONTROLS | B_AUTO_UPDATE_SIZE_LIMITS) {
    const float scale = UiScale();
    list_ = new BListView("passkeys", B_SINGLE_SELECTION_LIST);
    list_->SetSelectionMessage(new BMessage(kMsgPasskeysSelect));
    BScrollView* scroller =
        new BScrollView("passkeys scroller", list_, 0, false, true);
    scroller->SetExplicitMinSize(BSize(roundf(420 * scale),
                                       roundf(180 * scale)));
    status_ = new BStringView("status", "");
    delete_ = new BButton("delete", Tr("Delete" B_UTF8_ELLIPSIS,
                                       "삭제" B_UTF8_ELLIPSIS),
                          new BMessage(kMsgPasskeysDelete));
    BButton* reset = new BButton(
        "reset", Tr("Forget PIN and all passkeys" B_UTF8_ELLIPSIS,
                    "PIN과 모든 패스키 지우기" B_UTF8_ELLIPSIS),
        new BMessage(kMsgPasskeysReset));
    change_pin_ = new BButton(
        "change pin", Tr("Change PIN" B_UTF8_ELLIPSIS,
                         "PIN 변경" B_UTF8_ELLIPSIS),
        new BMessage(kMsgPasskeysChangePin));
    BLayoutBuilder::Group<>(this, B_VERTICAL)
        .SetInsets(B_USE_WINDOW_SPACING)
        .Add(new BStringView(
            "about", Tr("Passkeys R Chromium keeps on this computer:",
                        "이 컴퓨터의 R Chromium에 저장된 패스키:")))
        .Add(scroller)
        .Add(status_)
        .AddGroup(B_HORIZONTAL)
            .Add(reset)
            .Add(change_pin_)
            .AddGlue()
            .Add(delete_)
        .End();
    CenterOnScreen();
    Reload();
  }

  bool QuitRequested() override;

  void Reload() {
    while (list_->CountItems() > 0)
      delete list_->RemoveItem(list_->CountItems() - 1);
    has_pin_ = false;
    BKeyStore store;
    status_t result = EnsureKeyring(store, HAIKU_SHIM_PASSKEY_KEYRING);
    uint32 cookie = 0;
    while (result == B_OK) {
      BKey key;
      result = store.GetNextKey(HAIKU_SHIM_PASSKEY_KEYRING, B_KEY_TYPE_ANY,
                                B_KEY_PURPOSE_ANY, cookie, key);
      if (result != B_OK)
        break;
      if (IsPinRecord(key.Identifier())) {
        has_pin_ = true;
        continue;
      }
      if (strncmp(key.Identifier(), "passkey-", 8) != 0)
        continue;
      const std::string record(reinterpret_cast<const char*>(key.Data()),
                               key.DataLength());
      const std::string credential = RecordField(record, "cred");
      bool listed = false;
      for (int i = 0; i < list_->CountItems(); ++i) {
        if (static_cast<PasskeyListItem*>(list_->ItemAt(i))->credential() ==
            credential) {
          listed = true;
          break;
        }
      }
      if (listed)
        continue;
      std::string name = RecordField(record, "name");
      const std::string display = RecordField(record, "display");
      if (name.empty())
        name = display;
      std::string label = RecordField(record, "rp");
      if (!name.empty())
        label += "  \xe2\x80\x94  " + name;
      list_->AddItem(new PasskeyListItem(label.c_str(), credential));
    }
    if (result == B_NOT_ALLOWED) {
      status_->SetText(Tr("Access to the keyring was disallowed.",
                          "키링 접근이 거부되었습니다."));
    } else if (result != B_OK && result != B_ENTRY_NOT_FOUND) {
      status_->SetText(Tr("The Haiku KeyStore could not be read.",
                          "Haiku 키스토어를 읽지 못했습니다."));
    } else if (list_->CountItems() == 0) {
      status_->SetText(Tr("No passkeys saved.", "저장된 패스키가 없습니다."));
    } else {
      status_->SetText("");
    }
    delete_->SetEnabled(false);
    change_pin_->SetEnabled(has_pin_ && g_passkey_change_pin_handler != NULL);
  }

  void MessageReceived(BMessage* message) override {
    switch (message->what) {
      case kMsgPasskeysSelect:
        delete_->SetEnabled(list_->CurrentSelection() >= 0);
        return;
      case kMsgPasskeysDelete: {
        PasskeyListItem* item = static_cast<PasskeyListItem*>(
            list_->ItemAt(list_->CurrentSelection()));
        if (item == NULL)
          return;
        const std::string question = Fill(
            Tr("Delete the passkey \"%1\"? You will not be able to sign in "
               "with it again.",
               "\"%1\" 패스키를 삭제할까요? 이 패스키로는 다시 로그인할 수 "
               "없습니다."),
            item->Text());
        BAlert* alert = new BAlert("delete passkey", question.c_str(),
                                   Tr("Cancel", "취소"), Tr("Delete", "삭제"),
                                   NULL, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
        alert->SetShortcut(0, B_ESCAPE);
        if (alert->Go() == 1) {
          // Every record of this credential. Removing shifts the
          // enumeration, so start over after each.
          BKeyStore store;
          for (int guard = 0; guard < 100; ++guard) {
            uint32 cookie = 0;
            bool removed = false;
            while (true) {
              BKey key;
              if (store.GetNextKey(HAIKU_SHIM_PASSKEY_KEYRING, B_KEY_TYPE_ANY,
                                   B_KEY_PURPOSE_ANY, cookie, key) != B_OK) {
                break;
              }
              if (strncmp(key.Identifier(), "passkey-", 8) != 0)
                continue;
              const std::string record(
                  reinterpret_cast<const char*>(key.Data()), key.DataLength());
              if (RecordField(record, "cred") == item->credential()) {
                removed =
                    store.RemoveKey(HAIKU_SHIM_PASSKEY_KEYRING, key) == B_OK;
                break;
              }
            }
            if (!removed)
              break;
          }
          Reload();
        }
        return;
      }
      case kMsgPasskeysChangePin:
        if (g_passkey_change_pin_handler != NULL)
          g_passkey_change_pin_handler();
        return;
      case kMsgPasskeysReset: {
        BAlert* alert = new BAlert(
            "reset passkeys",
            Tr("Forget the R Chromium PIN and delete every passkey R "
               "Chromium keeps? The next passkey you create asks for a new "
               "PIN.",
               "R Chromium PIN을 지우고 저장된 패스키를 모두 삭제할까요? "
               "다음에 패스키를 만들 때 새 PIN을 정합니다."),
            Tr("Cancel", "취소"), Tr("Delete all", "모두 삭제"), NULL,
            B_WIDTH_AS_USUAL, B_STOP_ALERT);
        alert->SetShortcut(0, B_ESCAPE);
        if (alert->Go() == 1) {
          BKeyStore store;
          // Deleting shifts the enumeration, so start over after each.
          for (int guard = 0; guard < 10000; ++guard) {
            uint32 cookie = 0;
            BKey key;
            if (store.GetNextKey(HAIKU_SHIM_PASSKEY_KEYRING, B_KEY_TYPE_ANY,
                                 B_KEY_PURPOSE_ANY, cookie, key) != B_OK ||
                store.RemoveKey(HAIKU_SHIM_PASSKEY_KEYRING, key) != B_OK) {
              break;
            }
          }
          Reload();
        }
        return;
      }
    }
    BWindow::MessageReceived(message);
  }

 private:
  BListView* list_ = NULL;
  BStringView* status_ = NULL;
  BButton* delete_ = NULL;
  BButton* change_pin_ = NULL;
  bool has_pin_ = false;
};

BLocker g_passkeys_window_lock("rchromium passkeys window");
PasskeysWindow* g_passkeys_window = NULL;

bool PasskeysWindow::QuitRequested() {
  BAutolock guard(g_passkeys_window_lock);
  g_passkeys_window = NULL;
  return true;
}

// From the toolbar menu. A new window each time it was closed, so the list is
// read again (and keystore_server's question, if any, comes up then).
void ShowPasskeysWindow() {
  BAutolock guard(g_passkeys_window_lock);
  if (g_passkeys_window == NULL) {
    g_passkeys_window = new PasskeysWindow();
    g_passkeys_window->Show();
    return;
  }
  if (g_passkeys_window->Lock()) {
    g_passkeys_window->Reload();
    g_passkeys_window->Activate(true);
    g_passkeys_window->Unlock();
  }
}

}  // namespace

extern "C" int HaikuShimKeyStoreReadAll(const char* keyring, void** out,
                                        size_t* size) {
  *out = NULL;
  *size = 0;
  BKeyStore store;
  status_t result = EnsureKeyring(store, keyring);
  if (result != B_OK)
    return ShimKeyStoreStatus(result);
  std::string buffer;
  uint32 cookie = 0;
  while (true) {
    BKey key;
    result = store.GetNextKey(keyring, B_KEY_TYPE_ANY, B_KEY_PURPOSE_ANY,
                              cookie, key);
    if (result == B_ENTRY_NOT_FOUND)
      break;
    if (result != B_OK)
      return ShimKeyStoreStatus(result);
    AppendLengthPrefixed(&buffer, key.Identifier(), strlen(key.Identifier()));
    AppendLengthPrefixed(&buffer, key.Data(), key.DataLength());
  }
  if (!buffer.empty()) {
    *out = malloc(buffer.size());
    if (*out == NULL)
      return kShimKeyStoreFailed;
    memcpy(*out, buffer.data(), buffer.size());
    *size = buffer.size();
  }
  return kShimKeyStoreOk;
}

extern "C" int HaikuShimKeyStoreAdd(const char* keyring, int purpose,
                                    const char* identifier,
                                    const char* secondary_identifier,
                                    const void* data, size_t size) {
  BKeyStore store;
  status_t result = EnsureKeyring(store, keyring);
  if (result != B_OK)
    return ShimKeyStoreStatus(result);
  BKey old;
  result = FindKeyByIdentifier(store, keyring, identifier, &old);
  if (result == B_OK) {
    result = store.RemoveKey(keyring, old);
    if (result != B_OK)
      return ShimKeyStoreStatus(result);
  } else if (result != B_ENTRY_NOT_FOUND) {
    return ShimKeyStoreStatus(result);
  }
  BKey key(purpose == kShimKeyPurposeWeb ? B_KEY_PURPOSE_WEB
                                         : B_KEY_PURPOSE_GENERIC,
           identifier, secondary_identifier,
           static_cast<const uint8*>(data), size);
  return ShimKeyStoreStatus(store.AddKey(keyring, key));
}

extern "C" int HaikuShimKeyStoreRemove(const char* keyring,
                                       const char* identifier) {
  BKeyStore store;
  status_t result = EnsureKeyring(store, keyring);
  if (result != B_OK)
    return ShimKeyStoreStatus(result);
  BKey key;
  result = FindKeyByIdentifier(store, keyring, identifier, &key);
  if (result == B_ENTRY_NOT_FOUND)
    return kShimKeyStoreOk;
  if (result != B_OK)
    return ShimKeyStoreStatus(result);
  return ShimKeyStoreStatus(store.RemoveKey(keyring, key));
}

extern "C" void HaikuShimPasskeyPrompt(int prompt_id,
                                       const PasskeyPrompt* prompt,
                                       PasskeyPromptHandler handler) {
  if (be_app == NULL || prompt == NULL) {
    if (handler != NULL)
      handler(prompt_id, false, "", -1);
    return;
  }
  PasskeyWindow* window = new PasskeyWindow(prompt_id, *prompt, handler);
  window->Show();
}

extern "C" void HaikuShimSetPasskeyChangePinHandler(
    PasskeyChangePinHandler handler) {
  g_passkey_change_pin_handler = handler;
}

extern "C" void HaikuShimPasskeyPromptClose(int prompt_id) {
  BMessenger target;
  {
    BAutolock guard(g_passkey_prompts_lock);
    for (size_t i = 0; i < g_passkey_prompts.size(); ++i) {
      if (g_passkey_prompts[i].first == prompt_id) {
        target = g_passkey_prompts[i].second;
        g_passkey_prompts.erase(g_passkey_prompts.begin() + i);
        break;
      }
    }
  }
  if (target.IsValid())
    target.SendMessage(kMsgPasskeyCloseSilently);
}

}  // namespace haiku_shim
