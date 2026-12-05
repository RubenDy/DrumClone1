#include "PluginEditor.h"
using namespace dcui;

// ------------------------------------------------------------------ pad grid
class DrumCloneEditor::PadGrid : public juce::Component
{
public:
    PadGrid (DrumCloneProcessor& p, DrumCloneEditor& e) : proc (p), ed (e) {}

    juce::Rectangle<float> padRect (int i) const
    {
        const float gap = 8.f, w = (getWidth() - gap * 5.f) / 4.f, h = (getHeight() - gap * 5.f) / 4.f;
        const int col = i % 4, row = 3 - i / 4;                       // pad 1 is bottom-left, like an MPC
        return { gap + col * (w + gap), gap + row * (h + gap), w, h };
    }
    int hit (juce::Point<float> p) const { for (int i = 0; i < DrumCloneProcessor::kPads; ++i) if (padRect (i).contains (p)) return i; return -1; }

    void paint (juce::Graphics& g) override
    {
        for (int i = 0; i < DrumCloneProcessor::kPads; ++i)
        {
            auto r = padRect (i); auto& cfg = proc.pads[(size_t) i];
            const int cat = cfg.cat.load(), var = cfg.variant.load();
            auto s = proc.getSample (cat, var); const auto col = catColour (cat);
            g.setColour (s ? col.withAlpha (0.16f) : juce::Colour (0xff23262e)); g.fillRoundedRectangle (r, 8.f);
            g.setColour (i == ed.selected ? juce::Colours::white : (s ? col.withAlpha (0.7f) : juce::Colour (0xff3a3e48)));
            g.drawRoundedRectangle (r, 8.f, i == ed.selected ? 2.5f : 1.5f);
            if (s) { drawWave (g, *s, r.reduced (8.f, 18.f), col); g.setColour (col); g.setFont (12.f);
                     g.drawText (sampleName (cat, var), r.reduced (8.f, 4.f).withHeight (14.f), juce::Justification::topLeft); }
            g.setColour (juce::Colours::white.withAlpha (0.35f)); g.setFont (10.f);
            g.drawText (juce::String (DrumCloneProcessor::kFirstNote + i), r.reduced (8.f, 4.f), juce::Justification::bottomRight);
        }
    }
    void mouseDown (const juce::MouseEvent& e) override
    {
        dragging = false; down = hit (e.position);
        if (down >= 0) { ed.selectPad (down); proc.keyboardState.noteOn (1, DrumCloneProcessor::kFirstNote + down, 0.9f); }
    }
    void mouseUp (const juce::MouseEvent&) override
    {
        if (down >= 0) proc.keyboardState.noteOff (1, DrumCloneProcessor::kFirstNote + down, 0.f);
    }
    void mouseDrag (const juce::MouseEvent& e) override   // drag a pad straight into the DAW timeline / sampler
    {
        if (down < 0 || dragging || e.getDistanceFromDragStart() < 12) return;
        auto& cfg = proc.pads[(size_t) down]; auto s = proc.getSample (cfg.cat.load(), cfg.variant.load());
        if (s == nullptr) return;
        auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("DrumClone"); dir.createDirectory();
        auto f = dir.getChildFile (sampleName (cfg.cat.load(), cfg.variant.load()).replace (" ", "_") + ".wav");
        if (DrumCloneProcessor::writeWav (*s, f)) { dragging = true; juce::StringArray files; files.add (f.getFullPathName()); juce::DragAndDropContainer::performExternalDragDropOfFiles (files, false, this); }
    }
private:
    DrumCloneProcessor& proc; DrumCloneEditor& ed; int down = -1; bool dragging = false;
};

// ------------------------------------------------------------------ song overview with hit markers
class DrumCloneEditor::WaveStrip : public juce::Component
{
public:
    WaveStrip (DrumCloneProcessor& p, DrumCloneEditor& e) : proc (p), ed (e) {}
    void paint (juce::Graphics& g) override
    {
        auto r = getLocalBounds().toFloat();
        g.setColour (juce::Colour (0xff1b1e25)); g.fillRoundedRectangle (r, 8.f);
        auto si = proc.getSongInfo();
        if (si == nullptr)
        {
            g.setColour (juce::Colours::white.withAlpha (0.5f)); g.setFont (15.f);
            g.drawText (proc.isAnalysing() ? "Analysing..." : "Drop a song here (wav / mp3 / flac / aiff) or press Load song...", r, juce::Justification::centred);
            return;
        }
        const auto inner = r.reduced (8.f, 6.f); const int n = (int) si->peaks.size();
        g.setColour (juce::Colour (0xff5a6070));
        for (int x = 0; x < (int) inner.getWidth(); ++x)
        {
            const float p = si->peaks[(size_t) ((juce::int64) x * n / std::max (1, (int) inner.getWidth()))], h = std::max (1.f, p * inner.getHeight() * 0.5f);
            g.drawVerticalLine ((int) inner.getX() + x, inner.getCentreY() - h, inner.getCentreY() + h);
        }
        for (auto& m : si->markers)
        {
            const float x = inner.getX() + (float) (m.timeSec / si->duration) * inner.getWidth();
            g.setColour (catColour (m.category).withAlpha (0.85f)); g.drawVerticalLine ((int) x, inner.getY(), inner.getBottom());
        }
        auto& cfg = proc.pads[(size_t) ed.selected];
        if (auto s = proc.getSample (cfg.cat.load(), cfg.variant.load()))
        {
            const float x = inner.getX() + (float) (s->timeSec / si->duration) * inner.getWidth();
            g.setColour (juce::Colours::white); g.fillRect (x - 1.5f, inner.getY(), 3.f, inner.getHeight());
        }
    }
private:
    DrumCloneProcessor& proc; DrumCloneEditor& ed;
};

// ------------------------------------------------------------------ selected sample
class DrumCloneEditor::SampleView : public juce::Component
{
public:
    SampleView (DrumCloneProcessor& p, DrumCloneEditor& e) : proc (p), ed (e) {}
    void paint (juce::Graphics& g) override
    {
        auto r = getLocalBounds().toFloat();
        g.setColour (juce::Colour (0xff15171c)); g.fillRoundedRectangle (r, 8.f);
        auto& cfg = proc.pads[(size_t) ed.selected];
        if (auto s = proc.getSample (cfg.cat.load(), cfg.variant.load()))
        {
            drawWave (g, *s, r.reduced (8.f, 8.f), catColour (s->category));
            g.setColour (juce::Colours::white.withAlpha (0.55f)); g.setFont (12.f);
            g.drawText (juce::String ((int) (1000.0 * s->length() / s->sampleRate)) + " ms", r.reduced (10.f, 6.f), juce::Justification::topRight);
        }
    }
private:
    DrumCloneProcessor& proc; DrumCloneEditor& ed;
};

// ------------------------------------------------------------------ editor
DrumCloneEditor::DrumCloneEditor (DrumCloneProcessor& p) : AudioProcessorEditor (&p), proc (p)
{
    padGrid = std::make_unique<PadGrid> (proc, *this); strip = std::make_unique<WaveStrip> (proc, *this); view = std::make_unique<SampleView> (proc, *this);
    for (juce::Component* c : { (juce::Component*) padGrid.get(), (juce::Component*) strip.get(), (juce::Component*) view.get() }) addAndMakeVisible (c);
    for (auto* b : { &loadBtn, &reBtn, &exportBtn, &exportAllBtn, &prevBtn, &nextBtn }) addAndMakeVisible (b);
    for (int c = 0; c < dc::NumCategories; ++c) catBox.addItem (dc::categoryName (c), c + 1);
    addAndMakeVisible (catBox);
    for (auto* l : { &status, &title, &info, &hint }) { addAndMakeVisible (l); l->setColour (juce::Label::textColourId, juce::Colours::white); }
    status.setFont (juce::Font (juce::FontOptions (14.f))); title.setFont (juce::Font (juce::FontOptions (20.f, juce::Font::bold)));
    info.setColour (juce::Label::textColourId, juce::Colours::white.withAlpha (0.6f));
    hint.setColour (juce::Label::textColourId, juce::Colours::white.withAlpha (0.45f));
    hint.setText ("Click a pad to hear it  |  drag a pad into your DAW  |  MIDI notes 36-51", juce::dontSendNotification);

    static const char* names[5] = { "LEVEL", "PAN", "TUNE", "ATTACK", "LENGTH" };
    static const double lo[5] = { -24, -1, -12, 0, 10 }, hi[5] = { 12, 1, 12, 50, 100 }, step[5] = { 0.1, 0.01, 0.01, 0.1, 1 };
    for (int i = 0; i < 5; ++i)
    {
        knob[i].setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag); knob[i].setTextBoxStyle (juce::Slider::TextBoxBelow, false, 70, 18);
        knob[i].setRange (lo[i], hi[i], step[i]); knob[i].setDoubleClickReturnValue (true, i == 4 ? 100.0 : 0.0);
        knob[i].setColour (juce::Slider::rotarySliderFillColourId, juce::Colour (0xffff7a3d));
        knob[i].onValueChange = [this] { if (! updating) writeKnobs(); };
        addAndMakeVisible (knob[i]);
        knobLabel[i].setText (names[i], juce::dontSendNotification); knobLabel[i].setJustificationType (juce::Justification::centred);
        knobLabel[i].setFont (juce::Font (juce::FontOptions (11.f))); knobLabel[i].setColour (juce::Label::textColourId, juce::Colours::white.withAlpha (0.6f));
        addAndMakeVisible (knobLabel[i]);
    }
    for (auto* s : { &sens, &maxVar, &master }) { s->setSliderStyle (juce::Slider::LinearHorizontal); s->setTextBoxStyle (juce::Slider::TextBoxRight, false, 52, 18); addAndMakeVisible (s); }
    sensL.setText ("Sensitivity", juce::dontSendNotification); maxVarL.setText ("Variants", juce::dontSendNotification); masterL.setText ("Master", juce::dontSendNotification);
    for (auto* l : { &sensL, &maxVarL, &masterL }) { addAndMakeVisible (l); l->setColour (juce::Label::textColourId, juce::Colours::white.withAlpha (0.7f)); }
    addAndMakeVisible (cleanT); addAndMakeVisible (consensusT);
    aSens = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (proc.apvts, "sens", sens);
    aMax = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (proc.apvts, "maxvar", maxVar);
    aMaster = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (proc.apvts, "master", master);
    aClean = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (proc.apvts, "clean", cleanT);
    aCons = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (proc.apvts, "consensus", consensusT);

    loadBtn.onClick = [this] { chooseSong(); };
    reBtn.onClick = [this] { proc.reanalyse(); };
    exportBtn.onClick = [this] { exportPad(); };
    exportAllBtn.onClick = [this] { exportAll(); };
    prevBtn.onClick = [this] { auto& c = proc.pads[(size_t) selected]; c.variant = std::max (0, c.variant.load() - 1); refreshAll(); };
    nextBtn.onClick = [this] { auto& c = proc.pads[(size_t) selected]; c.variant = std::min (std::max (0, proc.numVariants (c.cat.load()) - 1), c.variant.load() + 1); refreshAll(); };
    catBox.onChange = [this] { if (updating) return; auto& c = proc.pads[(size_t) selected]; c.cat = catBox.getSelectedId() - 1; c.variant = 0; refreshAll(); };

    setSize (980, 664);                      // after the children exist: setSize() calls resized()
    proc.addChangeListener (this); startTimerHz (10); refreshAll();
}

DrumCloneEditor::~DrumCloneEditor() { proc.removeChangeListener (this); }

void DrumCloneEditor::paint (juce::Graphics& g) { g.fillAll (juce::Colour (0xff111318)); }

void DrumCloneEditor::resized()
{
    auto a = getLocalBounds().reduced (16, 12);
    auto top = a.removeFromTop (36);
    loadBtn.setBounds (top.removeFromLeft (130)); top.removeFromLeft (8); reBtn.setBounds (top.removeFromLeft (100));
    exportAllBtn.setBounds (top.removeFromRight (100)); top.removeFromRight (8); exportBtn.setBounds (top.removeFromRight (100));
    status.setBounds (top.reduced (12, 0));
    a.removeFromTop (8); strip->setBounds (a.removeFromTop (104)); a.removeFromTop (10);
    auto bottom = a.removeFromBottom (44);
    auto left = a.removeFromLeft (480); padGrid->setBounds (left);
    auto right = a.withTrimmedLeft (28).withTrimmedRight (8);
    title.setBounds (right.removeFromTop (34)); view->setBounds (right.removeFromTop (150)); right.removeFromTop (8);
    auto row = right.removeFromTop (30);
    catBox.setBounds (row.removeFromLeft (150)); row.removeFromLeft (8); prevBtn.setBounds (row.removeFromLeft (36)); nextBtn.setBounds (row.removeFromLeft (36));
    row.removeFromLeft (8); info.setBounds (row);
    right.removeFromTop (14);
    auto kr = right.removeFromTop (130); const int kw = kr.getWidth() / 5;
    for (int i = 0; i < 5; ++i) { auto k = kr.removeFromLeft (kw); knobLabel[i].setBounds (k.removeFromTop (16)); knob[i].setBounds (k.reduced (4, 0)); }
    hint.setBounds (right.removeFromBottom (22));
    auto b = bottom; sensL.setBounds (b.removeFromLeft (80)); sens.setBounds (b.removeFromLeft (170)); b.removeFromLeft (10);
    maxVarL.setBounds (b.removeFromLeft (60)); maxVar.setBounds (b.removeFromLeft (150)); b.removeFromLeft (10);
    cleanT.setBounds (b.removeFromLeft (70)); consensusT.setBounds (b.removeFromLeft (100)); b.removeFromLeft (10);
    masterL.setBounds (b.removeFromLeft (56)); master.setBounds (b);
}

void DrumCloneEditor::timerCallback() { if (proc.isAnalysing()) refreshAll(); }

void DrumCloneEditor::selectPad (int pad) { selected = pad; refreshAll(); }

void DrumCloneEditor::refreshAll()
{
    if (proc.isAnalysing()) status.setText ("Analysing... " + juce::String ((int) (proc.getProgress() * 100.f)) + "%", juce::dontSendNotification);
    else if (proc.getError().isNotEmpty()) status.setText (proc.getError(), juce::dontSendNotification);
    else if (auto si = proc.getSongInfo())
    {
        juce::String t = si->name + "  -  " + juce::String (si->markers.size()) + " hits:";
        for (int c = 0; c < dc::NumCategories; ++c) t << " " << dc::categoryName (c) << " " << proc.numVariants (c) << (c < 5 ? "," : "");
        status.setText (t, juce::dontSendNotification);
    }
    else status.setText ("No song loaded", juce::dontSendNotification);
    refreshPanel(); padGrid->repaint(); strip->repaint(); view->repaint();
}

void DrumCloneEditor::refreshPanel()
{
    updating = true;
    auto& c = proc.pads[(size_t) selected]; const int cat = c.cat.load(), var = c.variant.load();
    catBox.setSelectedId (cat + 1, juce::dontSendNotification);
    knob[0].setValue (c.level.load(), juce::dontSendNotification); knob[1].setValue (c.pan.load(), juce::dontSendNotification);
    knob[2].setValue (c.tune.load(), juce::dontSendNotification);  knob[3].setValue (c.attack.load(), juce::dontSendNotification);
    knob[4].setValue (c.length.load(), juce::dontSendNotification);
    const int n = proc.numVariants (cat);
    title.setText ("Pad " + juce::String (selected + 1) + "  -  " + sampleName (cat, var), juce::dontSendNotification);
    title.setColour (juce::Label::textColourId, catColour (cat));
    if (auto s = proc.getSample (cat, var))
        info.setText (juce::String (var + 1) + " / " + juce::String (n) + "   cleanliness " + juce::String ((int) std::round (juce::jlimit (0.f, 1.f, s->score * 5.f) * 100.f)) + "%   ("
                      + juce::String (s->merged) + " hit(s) merged)", juce::dontSendNotification);
    else info.setText ("empty", juce::dontSendNotification);
    updating = false;
}

void DrumCloneEditor::writeKnobs()
{
    auto& c = proc.pads[(size_t) selected];
    c.level = (float) knob[0].getValue(); c.pan = (float) knob[1].getValue(); c.tune = (float) knob[2].getValue();
    c.attack = (float) knob[3].getValue(); c.length = (float) knob[4].getValue();
}

void DrumCloneEditor::filesDropped (const juce::StringArray& files, int, int)
{
    if (files.size() > 0) proc.loadSong (juce::File (files[0]), true);
}

void DrumCloneEditor::chooseSong()
{
    chooser = std::make_unique<juce::FileChooser> ("Choose a song", juce::File(), "*.wav;*.mp3;*.flac;*.aif;*.aiff;*.ogg;*.m4a");
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [this] (const juce::FileChooser& fc) { auto f = fc.getResult(); if (f.existsAsFile()) proc.loadSong (f, true); });
}

void DrumCloneEditor::exportPad()
{
    auto& c = proc.pads[(size_t) selected]; auto s = proc.getSample (c.cat.load(), c.variant.load()); if (s == nullptr) return;
    const auto name = sampleName (c.cat.load(), c.variant.load()).replace (" ", "_") + ".wav";
    chooser = std::make_unique<juce::FileChooser> ("Export sample", juce::File::getSpecialLocation (juce::File::userDesktopDirectory).getChildFile (name), "*.wav");
    chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting,
                          [s] (const juce::FileChooser& fc) { auto f = fc.getResult(); if (f != juce::File()) DrumCloneProcessor::writeWav (*s, f.withFileExtension ("wav")); });
}

void DrumCloneEditor::exportAll()
{
    chooser = std::make_unique<juce::FileChooser> ("Choose a folder for all samples", juce::File::getSpecialLocation (juce::File::userDesktopDirectory));
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
        [this] (const juce::FileChooser& fc)
        {
            auto dir = fc.getResult(); if (dir == juce::File()) return;
            auto si = proc.getSongInfo(); dir = dir.getChildFile ((si ? si->name : juce::String ("DrumClone")) + "_drums"); dir.createDirectory();
            for (int cat = 0; cat < dc::NumCategories; ++cat)
                for (int v = 0; v < proc.numVariants (cat); ++v)
                    if (auto s = proc.getSample (cat, v)) DrumCloneProcessor::writeWav (*s, dir.getChildFile (sampleName (cat, v).replace (" ", "_") + ".wav"));
            dir.revealToUser();
        });
}
