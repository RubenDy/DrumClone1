#include "PluginProcessor.h"
#include "PluginEditor.h"

// ------------------------------------------------------------------ background analysis
class DrumCloneProcessor::Job : public juce::Thread
{
public:
    Job (DrumCloneProcessor& o, juce::File f, bool a) : juce::Thread ("DrumClone analysis"), owner (o), file (f), assign (a) {}
    void cancelAndWait() { cancel = true; stopThread (30000); }

    void run() override
    {
        owner.analysing = true; owner.progress = 0.f;
        { const juce::SpinLock::ScopedLockType sl (owner.lock); owner.error = {}; }
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (file));
        if (reader == nullptr || reader->lengthInSamples < 16384)
        {
            { const juce::SpinLock::ScopedLockType sl (owner.lock); owner.error = "Could not read that audio file."; }
            owner.analysing = false; owner.sendChangeMessage(); return;
        }
        const int n = (int) std::min<juce::int64> (reader->lengthInSamples, (juce::int64) (reader->sampleRate * 60.0 * 12.0));
        const int nCh = (int) std::min (2u, reader->numChannels);
        juce::AudioBuffer<float> buf (nCh, n);
        reader->read (&buf, 0, n, 0, true, nCh > 1);

        dc::Analyzer::Audio audio ((size_t) nCh, std::vector<float> ((size_t) n));
        for (int c = 0; c < nCh; ++c) std::copy (buf.getReadPointer (c), buf.getReadPointer (c) + n, audio[(size_t) c].begin());

        SongInfo info; info.name = file.getFileNameWithoutExtension(); info.duration = n / reader->sampleRate;
        info.peaks.assign (1400, 0.f);
        for (int i = 0; i < n; ++i)
        {
            float m = 0.f; for (int c = 0; c < nCh; ++c) m = std::max (m, std::abs (audio[(size_t) c][(size_t) i]));
            auto& p = info.peaks[(size_t) ((juce::int64) i * 1400 / n)]; p = std::max (p, m);
        }
        dc::Options opt;
        opt.sensitivity = owner.pSens->load() / 100.f;
        opt.maxPerCategory = (int) owner.pMaxVar->load();
        opt.clean = owner.pClean->load() > 0.5f;
        opt.consensus = owner.pConsensus->load() > 0.5f;

        auto res = dc::Analyzer().run (audio, reader->sampleRate, opt, [this] (float p) { owner.progress = p; }, &cancel);
        if (cancel.load() || threadShouldExit()) { owner.analysing = false; return; }
        info.markers = res.markers;
        owner.publish (std::move (res), std::move (info), assign, file);
    }

private:
    DrumCloneProcessor& owner; juce::File file; bool assign; std::atomic<bool> cancel { false };
};

// ------------------------------------------------------------------ processor
juce::AudioProcessorValueTreeState::ParameterLayout DrumCloneProcessor::createLayout()
{
    using PID = juce::ParameterID;
    juce::AudioProcessorValueTreeState::ParameterLayout l;
    l.add (std::make_unique<juce::AudioParameterFloat> (PID { "master", 1 }, "Master", juce::NormalisableRange<float> (-24.f, 12.f, 0.1f), 0.f));
    l.add (std::make_unique<juce::AudioParameterFloat> (PID { "sens", 1 }, "Detection Sensitivity", juce::NormalisableRange<float> (0.f, 100.f, 1.f), 50.f));
    l.add (std::make_unique<juce::AudioParameterInt>   (PID { "maxvar", 1 }, "Variants per Drum", 2, 12, 8));
    l.add (std::make_unique<juce::AudioParameterBool>  (PID { "clean", 1 }, "Clean (filter + trim)", true));
    l.add (std::make_unique<juce::AudioParameterBool>  (PID { "consensus", 1 }, "Consensus (remove bleed)", true));
    return l;
}

DrumCloneProcessor::DrumCloneProcessor()
    : AudioProcessor (BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "STATE", createLayout())
{
    pMaster = apvts.getRawParameterValue ("master"); pSens = apvts.getRawParameterValue ("sens");
    pMaxVar = apvts.getRawParameterValue ("maxvar"); pClean = apvts.getRawParameterValue ("clean");
    pConsensus = apvts.getRawParameterValue ("consensus");
    for (auto& p : pads) p.length = 100.f;
}

DrumCloneProcessor::~DrumCloneProcessor() { if (job) job->cancelAndWait(); }

bool DrumCloneProcessor::isBusesLayoutSupported (const BusesLayout& l) const
{
    return l.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void DrumCloneProcessor::prepareToPlay (double sr, int) { hostRate = sr; for (auto& v : voices) v.active = false; }

void DrumCloneProcessor::loadSong (const juce::File& file, bool assign)
{
    if (job) job->cancelAndWait();
    job = std::make_unique<Job> (*this, file, assign);
    job->startThread();
}

void DrumCloneProcessor::publish (dc::Result&& res, SongInfo&& info, bool assign, const juce::File& file)
{
    std::array<std::vector<std::shared_ptr<const dc::Sample>>, dc::NumCategories> nb;
    for (auto& s : res.samples) { const int c = s.category; nb[(size_t) c].push_back (std::make_shared<const dc::Sample> (std::move (s))); }
    {
        const juce::SpinLock::ScopedLockType sl (lock);
        bank = std::move (nb); songInfo = std::make_shared<const SongInfo> (std::move (info)); songFile = file;
    }
    if (assign) assignDefaultPads();
    progress = 1.f; analysing = false; sendChangeMessage();
}

void DrumCloneProcessor::assignDefaultPads()
{
    static const int counts[dc::NumCategories] = { 3, 3, 2, 3, 2, 3 };
    int pad = 0;
    for (int c = 0; c < dc::NumCategories; ++c)
        for (int v = 0; v < counts[c] && pad < kPads; ++v, ++pad) { pads[(size_t) pad].cat = c; pads[(size_t) pad].variant = v; }
}

juce::String DrumCloneProcessor::getError() const { const juce::SpinLock::ScopedLockType sl (lock); return error; }
juce::File DrumCloneProcessor::getSongFile() const { const juce::SpinLock::ScopedLockType sl (lock); return songFile; }
std::shared_ptr<const SongInfo> DrumCloneProcessor::getSongInfo() const { const juce::SpinLock::ScopedLockType sl (lock); return songInfo; }

std::shared_ptr<const dc::Sample> DrumCloneProcessor::getSample (int cat, int variant) const
{
    const juce::SpinLock::ScopedLockType sl (lock);
    if (cat < 0 || cat >= dc::NumCategories || variant < 0 || variant >= (int) bank[(size_t) cat].size()) return nullptr;
    return bank[(size_t) cat][(size_t) variant];
}

int DrumCloneProcessor::numVariants (int cat) const
{
    const juce::SpinLock::ScopedLockType sl (lock);
    return cat >= 0 && cat < dc::NumCategories ? (int) bank[(size_t) cat].size() : 0;
}

bool DrumCloneProcessor::writeWav (const dc::Sample& s, const juce::File& file)
{
    if (s.ch.empty()) return false;
    juce::WavAudioFormat wav; file.deleteFile();
    std::unique_ptr<juce::FileOutputStream> os (file.createOutputStream());
    if (os == nullptr) return false;
    std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (os.get(), s.sampleRate, (unsigned int) s.ch.size(), 24, {}, 0));
    if (w == nullptr) return false;
    os.release();                                   // the writer owns the stream now
    juce::AudioBuffer<float> b ((int) s.ch.size(), s.length());
    for (size_t c = 0; c < s.ch.size(); ++c) std::copy (s.ch[c].begin(), s.ch[c].end(), b.getWritePointer ((int) c));
    return w->writeFromAudioSampleBuffer (b, 0, b.getNumSamples());
}

// ------------------------------------------------------------------ audio
void DrumCloneProcessor::startVoice (int pad, float vel)
{
    if (pad < 0 || pad >= kPads) return;
    auto& c = pads[(size_t) pad];
    std::shared_ptr<const dc::Sample> s;
    {
        const juce::SpinLock::ScopedTryLockType tl (lock);
        if (! tl.isLocked()) return;
        const int cat = c.cat.load(), v = c.variant.load();
        if (cat < 0 || cat >= dc::NumCategories || v < 0 || v >= (int) bank[(size_t) cat].size()) return;
        s = bank[(size_t) cat][(size_t) v];
    }
    if (s == nullptr || s->length() < 4) return;

    if (s->category == dc::HatClosed)                // closed hat chokes open hat
        for (auto& v : voices) if (v.active && v.cat == dc::HatOpen && v.chokeStep == 0.f) v.chokeStep = 1.f / (float) (0.006 * hostRate);

    Voice* slot = nullptr;
    for (auto& v : voices) if (! v.active) { slot = &v; break; }
    if (slot == nullptr) { slot = &voices[0]; for (auto& v : voices) if (v.age > slot->age) slot = &v; }

    const float pan = c.pan.load(), ang = (pan + 1.f) * juce::MathConstants<float>::pi * 0.25f;
    slot->s = s; slot->pos = 0.0; slot->age = 0; slot->cat = s->category; slot->chokeGain = 1.f; slot->chokeStep = 0.f;
    slot->rate = std::pow (2.0, c.tune.load() / 12.0) * s->sampleRate / hostRate;
    slot->gl = std::cos (ang) * 1.4142f; slot->gr = std::sin (ang) * 1.4142f;
    slot->gain = juce::Decibels::decibelsToGain (c.level.load()) * (0.35f + 0.65f * vel);
    slot->attackSamples = (int) (c.attack.load() * 0.001 * hostRate);
    slot->end = std::max (8, (int) (s->length() * c.length.load() / 100.f));
    slot->fadeSamples = std::max (1.f, std::min ((float) (0.005 * hostRate), (float) slot->end * 0.25f));
    slot->active = true;
}

void DrumCloneProcessor::render (juce::AudioBuffer<float>& buffer, int from, int to, float master)
{
    if (to <= from) return;
    float* L = buffer.getWritePointer (0);
    float* R = buffer.getNumChannels() > 1 ? buffer.getWritePointer (1) : nullptr;
    for (auto& v : voices)
    {
        if (! v.active) continue;
        const auto& s = *v.s; const bool st = s.ch.size() > 1;
        for (int i = from; i < to; ++i)
        {
            const int idx = (int) v.pos;
            if (idx + 1 >= v.end) { v.active = false; break; }
            const float fr = (float) (v.pos - idx);
            float env = v.age < v.attackSamples ? (float) v.age / (float) v.attackSamples : 1.f;
            const float rem = (float) (v.end - v.pos); if (rem < v.fadeSamples) env *= rem / v.fadeSamples;
            if (v.chokeStep > 0.f) { v.chokeGain -= v.chokeStep; if (v.chokeGain <= 0.f) { v.active = false; break; } }
            const float l = s.ch[0][(size_t) idx] + (s.ch[0][(size_t) idx + 1] - s.ch[0][(size_t) idx]) * fr;
            const float r = st ? s.ch[1][(size_t) idx] + (s.ch[1][(size_t) idx + 1] - s.ch[1][(size_t) idx]) * fr : l;
            const float g = env * v.chokeGain * v.gain * master;
            L[i] += l * g * v.gl; if (R != nullptr) R[i] += r * g * v.gr;
            v.pos += v.rate; ++v.age;
        }
    }
}

void DrumCloneProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    buffer.clear();
    keyboardState.processNextMidiBuffer (midi, 0, buffer.getNumSamples(), true);
    const float master = juce::Decibels::decibelsToGain (pMaster->load());
    int pos = 0;
    for (const auto meta : midi)
    {
        render (buffer, pos, meta.samplePosition, master);
        pos = meta.samplePosition;
        const auto m = meta.getMessage();
        if (m.isNoteOn()) startVoice (m.getNoteNumber() - kFirstNote, m.getFloatVelocity());
    }
    render (buffer, pos, buffer.getNumSamples(), master);
}

// ------------------------------------------------------------------ state
void DrumCloneProcessor::getStateInformation (juce::MemoryBlock& dest)
{
    auto state = apvts.copyState();
    state.setProperty ("songPath", getSongFile().getFullPathName(), nullptr);
    auto tree = state.getOrCreateChildWithName ("PADS", nullptr); tree.removeAllChildren (nullptr);
    for (auto& p : pads)
    {
        juce::ValueTree t ("PAD");
        t.setProperty ("cat", p.cat.load(), nullptr).setProperty ("variant", p.variant.load(), nullptr)
         .setProperty ("level", p.level.load(), nullptr).setProperty ("pan", p.pan.load(), nullptr)
         .setProperty ("tune", p.tune.load(), nullptr).setProperty ("attack", p.attack.load(), nullptr)
         .setProperty ("length", p.length.load(), nullptr);
        tree.appendChild (t, nullptr);
    }
    if (auto xml = state.createXml()) copyXmlToBinary (*xml, dest);
}

void DrumCloneProcessor::setStateInformation (const void* data, int size)
{
    auto xml = getXmlFromBinary (data, size);
    if (xml == nullptr || ! xml->hasTagName (apvts.state.getType())) return;
    auto state = juce::ValueTree::fromXml (*xml);
    auto tree = state.getChildWithName ("PADS");
    for (int i = 0; i < std::min (kPads, tree.getNumChildren()); ++i)
    {
        auto t = tree.getChild (i); auto& p = pads[(size_t) i];
        p.cat = (int) t["cat"]; p.variant = (int) t["variant"]; p.level = (float) t["level"]; p.pan = (float) t["pan"];
        p.tune = (float) t["tune"]; p.attack = (float) t["attack"]; p.length = t.hasProperty ("length") ? (float) t["length"] : 100.f;
    }
    const juce::File f (state.getProperty ("songPath").toString());
    apvts.replaceState (state);
    if (f.existsAsFile()) loadSong (f, false);      // re-analysis is deterministic: same samples come back
}

juce::AudioProcessorEditor* DrumCloneProcessor::createEditor() { return new DrumCloneEditor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new DrumCloneProcessor(); }
