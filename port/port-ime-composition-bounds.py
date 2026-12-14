#!/usr/bin/env python3
"""Tell the input method when the composition's character bounds arrive.

The renderer sends the composition's character rectangles after the
composition text is set (WidgetBase::UpdateCompositionInfo ->
ImeCompositionRangeChanged), but RenderWidgetHostViewAura does not observe
TextInputManager::OnImeCompositionRangeChanged -- only the Mac and Android
views do. So InputMethodHaiku::OnCaretBoundsChanged ran while the bounds were
still empty and could only report the caret: koreanime's Hanja list opened
under the end of the word instead of its start (114 does not have this gap).

On Haiku the Aura view now forwards that notification as a caret-bounds change,
so the input method re-reads GetCompositionCharacterBounds(0) and answers the
location request with the first character of the composition.

Usage: port-ime-composition-bounds.py <chromium src>. Idempotent.
"""
import sys

src = sys.argv[1]
MARK = "RCH ime composition bounds"


def patch(path, old, new):
    full = "%s/%s" % (src, path)
    s = open(full).read()
    if MARK in s:
        print("  %s: already applied" % path)
        return
    n = s.count(old)
    if n != 1:
        print("  %s: DRIFTED (%r found %d times)" % (path, old[:60], n))
        sys.exit(1)
    open(full, "w").write(s.replace(old, new, 1))
    print("  %s: patched" % path)


patch("content/browser/renderer_host/render_widget_host_view_aura.h",
      "  void OnSelectionBoundsChanged(\n"
      "      TextInputManager* text_input_manager,\n"
      "      RenderWidgetHostViewBase* updated_view) override;\n",
      "  void OnSelectionBoundsChanged(\n"
      "      TextInputManager* text_input_manager,\n"
      "      RenderWidgetHostViewBase* updated_view) override;\n"
      "#if BUILDFLAG(IS_HAIKU)\n"
      "  // RCH ime composition bounds: see port-ime-composition-bounds.py.\n"
      "  void OnImeCompositionRangeChanged(\n"
      "      TextInputManager* text_input_manager,\n"
      "      RenderWidgetHostViewBase* updated_view,\n"
      "      bool character_bounds_changed) override;\n"
      "#endif\n")

patch("content/browser/renderer_host/render_widget_host_view_aura.cc",
      "void RenderWidgetHostViewAura::OnTextSelectionChanged(\n",
      "#if BUILDFLAG(IS_HAIKU)\n"
      "// RCH ime composition bounds: the character rectangles of the composition\n"
      "// arrive after the composition itself; let the input method re-read them.\n"
      "void RenderWidgetHostViewAura::OnImeCompositionRangeChanged(\n"
      "    TextInputManager* text_input_manager,\n"
      "    RenderWidgetHostViewBase* updated_view,\n"
      "    bool character_bounds_changed) {\n"
      "  if (character_bounds_changed && GetInputMethod()) {\n"
      "    GetInputMethod()->OnCaretBoundsChanged(this);\n"
      "  }\n"
      "}\n"
      "#endif\n"
      "\n"
      "void RenderWidgetHostViewAura::OnTextSelectionChanged(\n")
