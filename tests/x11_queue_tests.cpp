#include <juce_gui_basics/juce_gui_basics.h>
#include <iostream>

// A synchronous Xlib reply can drain the connection into Xlib's private queue.
// JUCE must dispatch that queue without waiting for another server event.
class QueuedKeyProbe final : private juce::Timer
{
public:
    QueuedKeyProbe()
    {
        window.setBounds(40, 40, 200, 100);
        window.setWantsKeyboardFocus(true);
        window.addToDesktop(0);
        window.setVisible(true);
        window.toFront(true);
        window.grabKeyboardFocus();
        startTimer(500);
    }

    bool passed = false;

private:
    bool inject(const juce::String& command)
    {
        juce::ChildProcess child;
        return child.start("/usr/bin/xdotool " + command)
            && child.waitForProcessToFinish(2000) && child.getExitCode() == 0;
    }

    void timerCallback() override
    {
        if (! injected)
        {
            injected = true;
            if (inject("keydown Left"))
            {
                // Intentionally query before the message loop dispatches the key.
                (void) juce::ModifierKeys::getCurrentModifiersRealtime();
                startTimer(200);
                return;
            }
            std::cerr << "Failed to inject isolated key event\n";
        }
        else
        {
            passed = juce::KeyPress::isKeyCurrentlyDown(juce::KeyPress::leftKey);
            std::cout << "Queued X11 key dispatched without another server event: "
                      << (passed ? "PASS" : "FAIL") << std::endl;
        }
        passed = inject("keyup Left") && passed;
        stopTimer();
        juce::MessageManager::getInstance()->stopDispatchLoop();
    }

    juce::Component window;
    bool injected = false;
};

int main()
{
    // The runner checks the X server's process identity before setting this flag.
    if (juce::SystemStats::getEnvironmentVariable("BSL_ISOLATED_GUI_TESTS", {}) != "1")
    {
        std::cerr << "Use tools/run_editor_tests.py on an isolated Xvfb display\n";
        return 2;
    }
    juce::ScopedJuceInitialiser_GUI gui;
    QueuedKeyProbe probe;
    juce::MessageManager::getInstance()->runDispatchLoop();
    return probe.passed ? 0 : 1;
}
