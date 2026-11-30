#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "core/Model.h"

namespace bsl::ui {

namespace colour {
inline constexpr auto background = 0xff0e0e2dU;
inline constexpr auto panel = 0xff131332U;
inline constexpr auto panelRaised = 0xff202052U;
inline constexpr auto header = 0xff272761U;
inline constexpr auto grid = 0xff191937U;
inline constexpr auto border = 0xff343474U;
inline constexpr auto borderBright = 0xff7778bcU;
inline constexpr auto text = 0xffe7e7f7U;
inline constexpr auto textMuted = 0xff9292bdU;
inline constexpr auto accent = 0xff6668baU;
inline constexpr auto accentBright = 0xff8588ecU;
inline constexpr auto magenta = 0xffbf316bU;
inline constexpr auto green = 0xff24c86aU;
inline constexpr auto meter = 0xffa7f000U;
} // namespace colour

struct Palette
{
    juce::uint32 background = colour::background;
    juce::uint32 panel = colour::panel;
    juce::uint32 panelRaised = colour::panelRaised;
    juce::uint32 header = colour::header;
    juce::uint32 lowerHeader = 0xff232357U;
    juce::uint32 lowerBorder = 0xff323262U;
    juce::uint32 lowerBodyCentre = 0xff2b2b54U;
    juce::uint32 lowerBodyEdge = 0xff0f0f31U;
    juce::uint32 lowerBodyFrame = 0x6644447aU;
    juce::uint32 gridBandCentre = 0xff3a3476U;
    juce::uint32 gridBandEdge = 0xff12113bU;
    juce::uint32 grid = colour::grid;
    juce::uint32 border = colour::border;
    juce::uint32 patternCanvas = 0xff14142fU;
    juce::uint32 barHeaderDivider = 0xff303055U;
    juce::uint32 laneControlIdle = 0xff141430U;
    juce::uint32 laneControlBorder = 0xff282850U;
    juce::uint32 laneControlText = 0xffc4c4c4U;
    juce::uint32 arrangementCard = 0xff232357U;
    juce::uint32 verticalScrollGutter = 0xff141428U;
    juce::uint32 horizontalScrollThumb = 0xff323264U;
    juce::uint32 zoomRail = 0xff343463U;
    juce::uint32 zoomThumb = 0xffd7dbf6U;
    juce::uint32 emptyBeatOutline = 0xff3c3c64U;
    juce::uint32 populatedBeatOutline = 0xffc8c8f0U;
    juce::uint32 borderBright = colour::borderBright;
    juce::uint32 text = colour::text;
    juce::uint32 textMuted = colour::textMuted;
    juce::uint32 accent = colour::accent;
    juce::uint32 accentBright = colour::accentBright;
    juce::uint32 magenta = colour::magenta;
    juce::uint32 green = colour::green;
    juce::uint32 meter = colour::meter;
};

[[nodiscard]] juce::Font font(float height, bool heavy = false);
void drawInstrumentGlyph(juce::Graphics&, juce::Rectangle<float> icon, int pad,
                         juce::Colour tint, float stroke, bool kitTile = false);

class BeatScholarLookAndFeel final : public juce::LookAndFeel_V4
{
public:
    explicit BeatScholarLookAndFeel(bool factorySampleMenu = false);
    void setDarkMode(bool);
    [[nodiscard]] const juce::Drawable* privateDrumArtwork(std::size_t pad) const noexcept
    {
        return pad < privateDrumArtwork_.size() ? privateDrumArtwork_[pad].get() : nullptr;
    }
    [[nodiscard]] const Palette& palette() const noexcept { return palette_; }

    juce::Font getTextButtonFont(juce::TextButton&, int buttonHeight) override;
    juce::Font getLabelFont(juce::Label&) override;
    juce::Font getPopupMenuFont() override;
    juce::Font getBarMeterFont();

    void drawButtonBackground(juce::Graphics&, juce::Button&, const juce::Colour&,
                              bool isMouseOverButton, bool isButtonDown) override;
    void drawButtonText(juce::Graphics&, juce::TextButton&, bool isMouseOverButton,
                        bool isButtonDown) override;
    void drawRotarySlider(juce::Graphics&, int x, int y, int width, int height,
                          float sliderPos, float rotaryStartAngle, float rotaryEndAngle,
                          juce::Slider&) override;
    juce::Slider::SliderLayout getSliderLayout(juce::Slider&) override;
    void drawLinearSlider(juce::Graphics&, int x, int y, int width, int height,
                          float sliderPos, float minSliderPos, float maxSliderPos,
                          juce::Slider::SliderStyle, juce::Slider&) override;
    void drawComboBox(juce::Graphics&, int width, int height, bool isButtonDown,
                      int buttonX, int buttonY, int buttonW, int buttonH,
                      juce::ComboBox&) override;
    void positionComboBoxText(juce::ComboBox&, juce::Label&) override;
    void drawPopupMenuBackground(juce::Graphics&, int width, int height) override;
    void getIdealPopupMenuSectionHeaderSizeWithOptions(const juce::String&, int,
        int& idealWidth, int& idealHeight, const juce::PopupMenu::Options&) override;
    void drawPopupMenuSectionHeader(juce::Graphics&, const juce::Rectangle<int>&,
                                    const juce::String&) override;
    void drawPopupMenuItem(juce::Graphics&, const juce::Rectangle<int>& area,
                           bool isSeparator, bool isActive, bool isHighlighted,
                           bool isTicked, bool hasSubMenu, const juce::String& text,
                           const juce::String& shortcutKeyText,
                           const juce::Drawable* icon, const juce::Colour* textColour) override;

private:
    Palette palette_;
    const bool factorySampleMenu_;
    std::unique_ptr<juce::Drawable> privateAboutArtwork_;
    std::array<std::unique_ptr<juce::Drawable>, bsl::padCount> privateDrumArtwork_;
    bool darkMode_ = false;
    static void drawTriangle(juce::Graphics&, juce::Rectangle<float>, bool pointsRight,
                             juce::Colour);
    void drawDice(juce::Graphics&, juce::Rectangle<float>, juce::Colour);
    static void drawUndo(juce::Graphics&, juce::Rectangle<float>, bool clockwise,
                         juce::Colour);
};

} // namespace bsl::ui
