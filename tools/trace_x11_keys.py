"""Instrument a disposable JUCE checkout for bounded, opt-in key diagnostics."""
import sys
from pathlib import Path

path = Path(sys.argv[1]) / "modules/juce_gui_basics/native/juce_XWindowSystem_linux.cpp"
text = path.read_text()
helper = r"""
// Do not print while dispatching events: synchronous stderr writes can hide
// the timing-sensitive failure this diagnostic is intended to observe.
struct BslKeyTrace
{
    struct Entry
    {
        const char* kind = nullptr;
        unsigned long window = 0;
        int key = 0;
        unsigned char bitmap[32] {};
    };
    static constexpr unsigned capacity = 4096;
    Entry entries[capacity];
    unsigned count = 0;
    const bool enabled = SystemStats::getEnvironmentVariable ("BSL_TRACE_X11_KEYS", {}) == "1";

    ~BslKeyTrace()
    {
        if (! enabled) return;
        const auto first = count > capacity ? count - capacity : 0;
        fprintf (stderr, "BSL-X11 deferred events=%u retained=%u\n", count, count - first);
        for (auto i = first; i < count; ++i)
        {
            const auto& entry = entries[i % capacity];
            fprintf (stderr, "BSL-X11 %u %s window=%lu key=%d bitmap=",
                     i + 1, entry.kind, entry.window, entry.key);
            for (const auto byte : entry.bitmap)
                fprintf (stderr, "%02x", (unsigned int) byte);
            fprintf (stderr, "\n");
        }
    }
};

static void bslTraceKeys (const char* kind, unsigned long window, int key)
{
    static BslKeyTrace trace;
    if (! trace.enabled) return;
    auto& entry = trace.entries[trace.count++ % BslKeyTrace::capacity];
    entry.kind = kind;
    entry.window = window;
    entry.key = key;
    memcpy (entry.bitmap, Keys::keyStates, sizeof (entry.bitmap));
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
