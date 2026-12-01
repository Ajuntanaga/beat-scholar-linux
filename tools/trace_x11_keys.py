"""Instrument a disposable JUCE checkout for bounded, opt-in key diagnostics."""
import sys
from pathlib import Path

path = Path(sys.argv[1]) / "modules/juce_gui_basics/native/juce_XWindowSystem_linux.cpp"
text = path.read_text()
helper = r"""
static void bslTraceKeys (const char* kind, unsigned long window, int key)
{
    static const bool enabled = SystemStats::getEnvironmentVariable ("BSL_TRACE_X11_KEYS", {}) == "1";
    static int count = 0;
    if (! enabled || count >= 1000) return;
    ++count;
    fprintf (stderr, "BSL-X11 %d %s window=%lu key=%d bitmap=", count, kind, window, key);
    for (const auto byte : Keys::keyStates)
        fprintf (stderr, "%02x", (unsigned int) (unsigned char) byte);
    fprintf (stderr, "\n");
}

"""
anchor = "static void updateKeyStates (int keycode, bool press) noexcept"
assert text.count(anchor) == 1
text = text.replace(anchor, helper + anchor)
anchor = "static void updateKeyStates (int keycode, bool press) noexcept\n{"
assert text.count(anchor) == 1
text = text.replace(anchor, anchor + '\n    bslTraceKeys (press ? "state-press" : "state-release", 0, keycode);')
anchor = "void XWindowSystem::windowMessageReceive (XEvent& event)\n{"
assert text.count(anchor) == 1
text = text.replace(anchor, anchor + r"""
    if (event.type == 2 || event.type == 3 || event.type == KeymapNotify
        || event.type == FocusIn || event.type == FocusOut)
        bslTraceKeys (event.type == 2 ? "press" : event.type == 3 ? "release"
            : event.type == KeymapNotify ? "keymap" : event.type == FocusIn ? "focus-in" : "focus-out",
            event.xany.window, event.type == 2 || event.type == 3 ? (int) event.xkey.keycode : -1);
""")
anchor = "        memcpy (Keys::keyStates, keymapEvent.key_vector, 32);"
assert text.count(anchor) == 1
text = text.replace(anchor, anchor + '\n        bslTraceKeys ("keymap-applied", 0, -1);')
path.write_text(text)
