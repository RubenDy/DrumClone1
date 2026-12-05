#pragma once
#include "PluginProcessor.h"

namespace dcui
{
inline juce::Colour catColour (int c)
{
    static const juce::uint32 k[] = { 0xffff6a3d, 0xfff2c230, 0xff5fd16a, 0xff35d6d6, 0xff4d8dff, 0xffd45cff };
    return juce::Colour (k[juce::jlimit (0, 5, c)]);
}
inline void drawWave (juce::Graphics& g, const dc::Sample& s, juce::Rectangle<float> r, juce::Colour col)
{
    const int n = s.length(), w = (int) r.getWidth();
    if (n < 2 || w < 2) return;
    g.setColour (col);
    for (int x = 0; x < w; ++x)
    {
        const int a = (int) ((juce::int64) x * n / w), b = std::min (n, std::max (a + 1, (int) ((juce::int64) (x + 1) * n / w)));
        float mx = 0.f; for (int i = a; i < b; ++i) mx = std::max (mx, std::abs (s.ch[0][(size_t) i]));
        const float h = std::max (0.5f, mx * r.getHeight() * 0.5f);
        g.drawVerticalLine ((int) r.getX() + x, r.getCentreY() - h, r.getCentreY() + h);
    }
}
inline juce::String sampleName (int cat, int variant) { return juce::String (dc::categoryName (cat)) + " " + juce::String (variant + 1); }
}

class DrumCloneEditor : public juce::AudioProcessorEditor,
                        public juce::FileDragAndDropTarget,
                        private juce::ChangeListener,
                        private juce::Timer
{
public:
    explicit DrumCloneEditor (DrumCloneProcessor&);
    ~DrumCloneEditor() override;
    void paint (juce::Graphics&) override;
    void resized() override;
    bool isInterestedInFileDrag (const juce::StringArray&) override { return true; }
    void filesDropped (const juce::StringArray& files, int, int) override;

    void selectPad (int pad);
    int selected = 0;

private:
    class PadGrid; class WaveStrip; class SampleView;
    void changeListenerCallback (juce::ChangeBroadcaster*) override { refreshAll(); }
    void timerCallback() override;
    void refreshAll();
    void refreshPanel();
    void writeKnobs();
    void chooseSong();
    void exportPad();
    void exportAll();

    DrumCloneProcessor& proc;
    std::unique_ptr<PadGrid> padGrid; std::unique_ptr<WaveStrip> strip; std::unique_ptr<SampleView> view;
    juce::TextButton loadBtn { "Load song..." }, reBtn { "Re-analyse" }, exportBtn { "Export pad" }, exportAllBtn { "Export all" },
                     prevBtn { "<" }, nextBtn { ">" };
    juce::ComboBox catBox;
    juce::Label status, title, info, hint;
    juce::Slider knob[5];
    juce::Label knobLabel[5];
    juce::Slider sens, maxVar, master;
    juce::Label sensL, maxVarL, masterL;
    juce::ToggleButton cleanT { "Clean" }, consensusT { "Consensus" };
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> aSens, aMax, aMaster;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> aClean, aCons;
    std::unique_ptr<juce::FileChooser> chooser;
    bool updating = false;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DrumCloneEditor)
};
