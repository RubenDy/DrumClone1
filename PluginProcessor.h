#pragma once
#include <juce_audio_utils/juce_audio_utils.h>
#include <array>
#include <memory>
#include <atomic>
#include "DrumAnalyzer.h"

struct SongInfo
{
    juce::String name;
    double duration = 0.0;
    std::vector<float> peaks;            // overview waveform (0..1)
    std::vector<dc::Marker> markers;     // every detected hit
};

struct PadCfg
{
    std::atomic<int>   cat { 0 }, variant { 0 };
    std::atomic<float> level { 0.f }, pan { 0.f }, tune { 0.f }, attack { 0.f }, length { 100.f };
};

class DrumCloneProcessor : public juce::AudioProcessor, public juce::ChangeBroadcaster
{
public:
    static constexpr int kPads = 16, kFirstNote = 36;

    DrumCloneProcessor();
    ~DrumCloneProcessor() override;

    // song analysis
    void loadSong (const juce::File& file, bool assignDefaults);
    void reanalyse() { auto f = getSongFile(); if (f.existsAsFile()) loadSong (f, false); }
    bool isAnalysing() const { return analysing.load(); }
    float getProgress() const { return progress.load(); }
    juce::String getError() const;
    juce::File getSongFile() const;
    std::shared_ptr<const SongInfo> getSongInfo() const;
    std::shared_ptr<const dc::Sample> getSample (int cat, int variant) const;
    int numVariants (int cat) const;
    static bool writeWav (const dc::Sample& s, const juce::File& file);

    // AudioProcessor
    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout&) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "ClaneDrumk1"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 3.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;

    juce::AudioProcessorValueTreeState apvts;
    juce::MidiKeyboardState keyboardState;
    std::array<PadCfg, kPads> pads;

private:
    class Job;
    friend class Job;
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();
    void publish (dc::Result&& res, SongInfo&& info, bool assign, const juce::File& file);
    void assignDefaultPads();
    void startVoice (int pad, float velocity);
    void render (juce::AudioBuffer<float>&, int from, int to, float master);

    struct Voice
    {
        std::shared_ptr<const dc::Sample> s;
        double pos = 0.0, rate = 1.0; float gl = 1.f, gr = 1.f, gain = 1.f, fadeSamples = 1.f;
        float chokeGain = 1.f, chokeStep = 0.f; int age = 0, attackSamples = 0, end = 0, cat = 0; bool active = false;
    };
    std::array<Voice, 32> voices;
    double hostRate = 44100.0;

    mutable juce::SpinLock lock;
    std::array<std::vector<std::shared_ptr<const dc::Sample>>, dc::NumCategories> bank;
    std::shared_ptr<const SongInfo> songInfo;
    juce::File songFile; juce::String error;
    std::atomic<bool> analysing { false }; std::atomic<float> progress { 0.f };
    std::unique_ptr<Job> job;

    std::atomic<float> *pMaster, *pSens, *pMaxVar, *pClean, *pConsensus;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DrumCloneProcessor)
};
