// Boom808 Slots v1 — slot-triggered 808 drum machine instrument.
// 8 channels, 16-step sequencer, one fixed embedded 808 kit (real TR-808
// samples, Michael Fischer set, free). Per channel: volume + tilt EQ.
// PATTERN button: hover shows the preset list, mouse wheel steps through
// the presets — clicking never changes the pattern. FREEZE locks all
// sequencer steps + CLEAR + pattern changes, so a good pattern survives
// accidents. All patterns start blank. MIDI notes C1..D#1 (24..27)
// trigger slots A..D. "MIDI DRAG" button drags the current pattern
// out as a .mid file.
// v5 — GLOBAL SLOTS: 4 slots (A-D), each stores all 8 channels.
// Live workflow: keep Boom808 live in Studio One and edit steps in the
// plugin while the song plays; drag MIDI only at the end, once the
// pattern is final. MIDI notes 24..27 (C1..D#1 in JUCE numbering)
// trigger slots A..D, so a note on the Studio One timeline
// starts that slot's pattern, looping, for a section. One edit to a slot
// updates every section that uses that slot — no delete + re-drag.
// FREEZE blocks UI slot changes, but MIDI slot triggers still switch,
// so an arrangement keeps playing while edits stay protected.
// v6 — QUANTIZED START: PLAY arms the pattern and waits for the next
// beat from Studio One. The DAW playhead gives ppqPosition (quarter
// notes). PLAY on a beat starts at once; PLAY off a beat waits for
// ceil(ppq), then starts step 1. PLAY while Studio One stops arms
// until Studio One plays, then waits for the next beat. No playhead
// (standalone test) starts at once. The PLAY button shows WAIT while
// it waits. Once the pattern starts it runs on the internal clock
// at the DAW BPM, as in v5.
// v7 — QUANT SELECTOR + TRANSPORT FREEZE: the SYNC box picks the wait
// length — Beat, 1 Bar (default), 2 Bars, 4 Bars. A bar is 4 quarter
// notes (4/4). PLAY waits for the next boundary of that length, then
// starts step 1 on the downbeat. PAUSE FIX: when Studio One pauses
// or stops, Boom808 stops at once — the voices cut, the output goes
// silent, the step freezes. On resume it picks up at the step that
// matches the DAW playhead (step = floor(ppq * 4) % 16, next step at
// the next 16th boundary), so it stays in sync. No playhead still
// runs on the internal clock, as before.
// v7 — DROPDOWN CLICK + CUSTOM PRESETS: clicking a row in the preset
// dropdown selects it. Right-click the PATTERN button saves the live
// pattern as Custom 1, Custom 2, in order (max 8 per channel).
// Right-click a custom row in the dropdown deletes it. Customs save
// in the session.
// v7 — SAMPLES TAB: a second page, same 8 x 16 grid, that stores
// samples. Drop an audio file on a box to load it (cut to 30 s).
// Click a filled box to hear it once. On the sequencer page, click
// the drum name (kick, snare...) to pick which stored sample that
// channel plays, or the built-in kit sound. Samples save in the
// session as WAV data.
// SLOTS v1 — SLOT-TRIGGERED SIBLING: MIDI notes 24..27 (C1..D#1)
// trigger slots A..D. A note picks the slot and starts its pattern
// looping from step 1 at the next SYNC boundary. A note while stopped
// turns PLAY on. The drums sound only as part of the sequence —
// notes 36..43 no longer trigger single drums. 9 output buses:
// Mix plus one stereo pair per drum, so Studio One mixes each drum
// on its own channel.

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_dsp/juce_dsp.h>
#include <cmath>
#include <atomic>
#include <functional>
#include <vector>

#include "Boom808Samples.h"

static constexpr int kNumChannels = 8;
static constexpr int kNumSteps = 16;
static constexpr int kNumSlots = 4;
// v7 Samples tab: 16 stored samples per channel, 30 seconds max each
// (longer files are cut to 30 s on load, never rejected).
static constexpr int kMaxSamplesPerChannel = 16;
static constexpr double kMaxSampleSeconds = 30.0;
static constexpr int kSlotTriggerBase = 24; // MIDI 24..27 trigger slots A..D
static const char* kSlotNames[kNumSlots] = { "A", "B", "C", "D" };
static const char* kChannelNames[kNumChannels] =
    { "Kick", "Snare", "Clap", "Hat C", "Hat O", "Tom", "Rim", "Crash" };

// Pattern presets: index 0 = blank, 1..3 = the 3 most common patterns.
// Each row is 16 steps, "1" = hit.
static const char* kPresetPatterns[kNumChannels][4] =
{
    { "0000000000000000", "1000100010001000", "1000000000100000", "1000000100100000" }, // Kick
    { "0000000000000000", "0000000010000000", "0001000000010000", "0001000000010001" }, // Snare
    { "0000000000000000", "0001000000010000", "0000000010000000", "0010001000100010" }, // Clap
    { "0000000000000000", "1010101010101010", "1111111111111111", "0010001000100010" }, // Hat C
    { "0000000000000000", "0000000000000010", "0001000000010000", "0010000010000000" }, // Hat O
    { "0000000000000000", "0000000000000011", "0000000000001111", "1000000010000000" }, // Tom
    { "0000000000000000", "0001000000010000", "1000100010001000", "0010001000100010" }, // Rim
    { "0000000000000000", "1000000000000000", "1000000010000000", "1000100010001000" }, // Crash
};

static const char* kPresetNames[kNumChannels][3] =
{
    { "Four", "Trap", "Boom bap" },        // Kick
    { "Halftime", "Backbeat", "Trap" },    // Snare
    { "Backbeat", "Halftime", "Offbeat" }, // Clap
    { "8ths", "16ths", "Offbeat" },       // Hat C
    { "Last 16th", "Backbeat", "Offbeat" },// Hat O
    { "Pickup", "Fill", "Steady" },       // Tom
    { "Backbeat", "Four", "Offbeat" },     // Rim
    { "Downbeat", "Half", "Four" },       // Crash
};

// v7 custom presets: one saved pattern per entry, auto-named Custom N.
// `number` never reuses a deleted number, so names stay unique.
struct CustomPreset
{
    int number = 0;
    bool steps[kNumSteps] = {};
};
static constexpr int kMaxCustomPresets = 8;

// v7 stored sample: one user sample in the Samples tab. Immutable once
// decoded, so the audio thread can hold a raw pointer to it: the bank
// swaps the pointer atomically and the old object is only deleted
// 40 s later (a voice plays at most 30 s), never mid-playback.
struct StoredSample
{
    juce::String name;
    juce::AudioBuffer<float> buffer;
    double sampleRate = 44100.0;

    bool isEmpty() const { return buffer.getNumSamples() <= 0; }
};

static inline float onePoleLP (float x, float& state, float coef)
{
    state += coef * (x - state);
    return state;
}

static inline float onePoleHP (float x, float& state, float& prev, float coef)
{
    float y = coef * (state + x - prev);
    prev = x;
    state = y;
    return y;
}

struct DrumVoice
{
    bool active = false;
    double t = 0.0;      // seconds since trigger
    double samplePos = 0.0; // position in the embedded sample
    double phase = 0.0;  // oscillator phase
    float velocity = 1.0f;
    uint32_t rng = 0x9E3779B9u;
    float lpState = 0.0f, hpState = 0.0f, hpPrev = 0.0f;
    // v7: the stored sample this voice plays, captured at trigger time
    // from the bank (nullptr = the built-in kit sample). The object
    // stays alive while the voice plays (see StoredSample).
    const StoredSample* sample = nullptr;
    double sampleRateUsed = 44100.0;

    float noise()
    {
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        return (float) ((rng >> 9) & 0x7FFFFF) / 4194304.0f - 1.0f;
    }
};

class Boom808Editor;

class Boom808Processor : public juce::AudioProcessor
{
public:
    Boom808Processor()
        : AudioProcessor (BusesProperties()
                              .withOutput ("Mix", juce::AudioChannelSet::stereo(), true)
                              .withOutput ("Kick", juce::AudioChannelSet::stereo(), false)
                              .withOutput ("Snare", juce::AudioChannelSet::stereo(), false)
                              .withOutput ("Clap", juce::AudioChannelSet::stereo(), false)
                              .withOutput ("Hat Closed", juce::AudioChannelSet::stereo(), false)
                              .withOutput ("Hat Open", juce::AudioChannelSet::stereo(), false)
                              .withOutput ("Tom", juce::AudioChannelSet::stereo(), false)
                              .withOutput ("Rim", juce::AudioChannelSet::stereo(), false)
                              .withOutput ("Crash", juce::AudioChannelSet::stereo(), false)),
          apvts (*this, nullptr, "STATE", createLayout())
    {
        bpmParam = apvts.getRawParameterValue ("bpm");
        masterParam = apvts.getRawParameterValue ("master");
        playingParam = apvts.getRawParameterValue ("playing");
        quantParam = apvts.getRawParameterValue ("quant");

        for (int ch = 0; ch < kNumChannels; ++ch)
        {
            volParam[ch] = apvts.getRawParameterValue ("vol" + juce::String (ch));
            muteParam[ch] = apvts.getRawParameterValue ("mute" + juce::String (ch));
            eqParam[ch] = apvts.getRawParameterValue ("eq" + juce::String (ch));
            // v7: atomics start empty — std::atomic leaves its value
            // uninitialised, so set every slot by hand. -1 = built-in kit.
            activeSample[ch].store (-1);
            for (int sl = 0; sl < kMaxSamplesPerChannel; ++sl)
                bank[ch][sl].store (nullptr);
        }
        // All patterns start blank; the pattern button fills one in.
    }

    ~Boom808Processor() override
    {
        for (int ch = 0; ch < kNumChannels; ++ch)
            for (int sl = 0; sl < kMaxSamplesPerChannel; ++sl)
                delete bank[ch][sl].load();
        for (auto& r : retired)
            delete r.first;
    }

    void prepareToPlay (double sampleRate, int samplesPerBlock) override
    {
        sampleRateHz = sampleRate;
        loadSamples();

        auto lp = [] (double fc, double sr)
            { return (float) (1.0 - std::exp (-2.0 * juce::MathConstants<double>::pi * fc / sr)); };
        auto hp = [] (double fc, double sr)
            { return (float) std::exp (-2.0 * juce::MathConstants<double>::pi * fc / sr); };

        hpSnare = hp (1200.0, sampleRate);  lpSnare = lp (4500.0, sampleRate);
        hpClap  = hp (700.0, sampleRate);   lpClap  = lp (3200.0, sampleRate);
        hpHat   = hp (7800.0, sampleRate);
        hpRim   = hp (2500.0, sampleRate);
        hpCrash = hp (5200.0, sampleRate);

        juce::dsp::ProcessSpec spec { sampleRate, (juce::uint32) samplesPerBlock, 1 };
        for (int ch = 0; ch < kNumChannels; ++ch)
        {
            eqLow[ch].prepare (spec);
            eqHigh[ch].prepare (spec);
            eqLow[ch].reset();
            eqHigh[ch].reset();
            eqSmooth[ch] = 0.0f;
            updateEqCoefficients (ch, 0.0f);
        }

        samplesToNextStep = 0.0;
        currentStep = 0;
        pendingSlot = -1;
        wasPlaying = false;
        pendingStart = false;
        waitingForBeat = false;
        transportFrozen = false;
        wasHostPlaying = false;
        waitingFlag.store (false);
    }

    void releaseResources() override {}

    bool isBusesLayoutSupported (const BusesLayout& layouts) const override
    {
        // Slots v1: 9 output buses. The Mix must be mono or stereo;
        // each drum bus must be disabled, mono or stereo.
        auto main = layouts.getMainOutputChannelSet();
        if (main != juce::AudioChannelSet::mono() && main != juce::AudioChannelSet::stereo())
            return false;
        for (int b = 1; b < layouts.outputBuses.size(); ++b)
        {
            auto set = layouts.getChannelSet (false, b);
            if (set != juce::AudioChannelSet::disabled()
                && set != juce::AudioChannelSet::mono()
                && set != juce::AudioChannelSet::stereo())
                return false;
        }
        return true;
    }

    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override;

    const juce::String getName() const override { return "Boom808 Slots v1"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 1.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int size) override;

    void setStep (int ch, int step, bool on)
    {
        if (ch >= 0 && ch < kNumChannels && step >= 0 && step < kNumSteps)
            pattern[ch][step] = on;
    }

    void clearPattern()
    {
        for (int ch = 0; ch < kNumChannels; ++ch)
            for (int s = 0; s < kNumSteps; ++s)
                pattern[ch][s] = false;
    }

    // Wheel only: dir +1 = next preset, -1 = previous. Clicking never
    // changes the pattern, and FREEZE blocks this from the editor side.
    // v7: the wheel cycles all presets — Blank + 3 built-ins + customs.
    void stepPreset (int ch, int dir)
    {
        if (ch < 0 || ch >= kNumChannels) return;
        int count = getPresetCount (ch);
        presetIndex[ch] = (presetIndex[ch] + dir + count) % count;
        applyPreset (ch);
    }

    // v7: click a row in the preset dropdown to select it.
    void selectPreset (int ch, int idx)
    {
        if (ch < 0 || ch >= kNumChannels) return;
        if (idx < 0 || idx >= getPresetCount (ch)) return;
        presetIndex[ch] = idx;
        applyPreset (ch);
    }

    // v7: right-click the PATTERN button saves the live pattern as a
    // custom preset, auto-named Custom 1, Custom 2, in order. The new
    // preset becomes the current one. Returns false at the cap of 8.
    bool saveCurrentPatternAsCustom (int ch)
    {
        if (ch < 0 || ch >= kNumChannels) return false;
        if ((int) customPatterns[ch].size() >= kMaxCustomPresets) return false;
        CustomPreset cp;
        cp.number = ++nextCustomNumber[ch];
        for (int s = 0; s < kNumSteps; ++s)
            cp.steps[s] = pattern[ch][s];
        customPatterns[ch].push_back (cp);
        presetIndex[ch] = 4 + (int) customPatterns[ch].size() - 1;
        return true;
    }

    // v7: right-click a custom row in the dropdown deletes it. Only
    // custom presets delete — Blank and the built-ins never do. If
    // the deleted preset was current, the button goes back to PATTERN.
    void deleteCustomPreset (int ch, int idx)
    {
        if (ch < 0 || ch >= kNumChannels || idx < 4) return;
        int ci = idx - 4;
        if (ci < 0 || ci >= (int) customPatterns[ch].size()) return;
        customPatterns[ch].erase (customPatterns[ch].begin() + ci);
        if (presetIndex[ch] == idx)
            presetIndex[ch] = 0;
        else if (presetIndex[ch] > idx)
            presetIndex[ch]--;
    }

    // Preset rows for one channel: 0 Blank, 1..3 built-ins, 4+ customs.
    int getPresetCount (int ch) const
    {
        if (ch < 0 || ch >= kNumChannels) return 4;
        return 4 + (int) customPatterns[ch].size();
    }

    juce::String getPresetRowName (int ch, int idx) const
    {
        if (idx == 0) return "Blank";
        if (idx >= 1 && idx <= 3) return kPresetNames[ch][idx - 1];
        int ci = idx - 4;
        if (ch >= 0 && ch < kNumChannels && ci >= 0
            && ci < (int) customPatterns[ch].size())
            return "Custom " + juce::String (customPatterns[ch][ci].number);
        return {};
    }

    // ---- Global slots (v5) ----
    // Each slot stores the full kit pattern (all 8 channels). `pattern`
    // is always the live view of the current slot. Switching saves the
    // live pattern into the old slot, then loads the new slot.
    void selectSlot (int s)
    {
        if (s < 0 || s >= kNumSlots || s == currentSlot) return;
        for (int ch = 0; ch < kNumChannels; ++ch)
            for (int st = 0; st < kNumSteps; ++st)
                slotPatterns[currentSlot][ch][st] = pattern[ch][st];
        currentSlot = s;
        for (int ch = 0; ch < kNumChannels; ++ch)
        {
            for (int st = 0; st < kNumSteps; ++st)
                pattern[ch][st] = slotPatterns[s][ch][st];
            presetIndex[ch] = 0; // a slot pattern is custom, not a preset
        }
    }

    void stepSlot (int dir)
    {
        selectSlot ((currentSlot + dir + kNumSlots) % kNumSlots);
    }

    // Slots v1: a MIDI note triggers a slot — it picks the slot and
    // starts its pattern looping from step 1 at the next SYNC
    // boundary. A note while stopped also turns PLAY on. The switch
    // itself happens in startPatternNow, so every path (PLAY press,
    // armed start, wait expiry, pause resume) uses the same code.
    void triggerSlot (int s)
    {
        if (s < 0 || s >= kNumSlots) return;
        pendingSlot = s;
        if (playingParam == nullptr || playingParam->load() < 0.5f)
        {
            if (auto* p = apvts.getParameter ("playing"))
                p->setValueNotifyingHost (1.0f);
        }
    }

    int getCurrentSlot() const { return currentSlot; }

    void applyPreset (int ch)
    {
        if (presetIndex[ch] >= 4)
        {
            int ci = presetIndex[ch] - 4;
            if (ci >= 0 && ci < (int) customPatterns[ch].size())
                for (int s = 0; s < kNumSteps; ++s)
                    pattern[ch][s] = customPatterns[ch][ci].steps[s];
            return;
        }
        const char* p = kPresetPatterns[ch][presetIndex[ch]];
        for (int s = 0; s < kNumSteps; ++s)
            pattern[ch][s] = (p[s] == '1');
    }

    juce::String getPresetName (int ch) const
    {
        return presetIndex[ch] == 0 ? "PATTERN" : getPresetRowName (ch, presetIndex[ch]);
    }

    // ---- v7 Samples tab ----
    // Load a file into one storage slot. Decodes on the calling thread,
    // cuts the sample to 30 s, and swaps the bank pointer atomically —
    // the audio thread never touches the file. Returns false when the
    // file is not a readable audio file or holds no samples.
    bool loadSampleFromFile (int ch, int slot, const juce::File& file)
    {
        if (ch < 0 || ch >= kNumChannels || slot < 0 || slot >= kMaxSamplesPerChannel)
            return false;
        juce::AudioFormatManager formatManager;
        formatManager.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (
            formatManager.createReaderFor (file));
        if (reader == nullptr)
            return false;
        int maxSamples = (int) (kMaxSampleSeconds * reader->sampleRate);
        int toRead = juce::jmin ((int) reader->lengthInSamples, maxSamples);
        if (toRead <= 0)
            return false;
        auto* s = new StoredSample();
        s->name = file.getFileNameWithoutExtension();
        s->sampleRate = reader->sampleRate;
        s->buffer.setSize ((int) reader->numChannels, toRead);
        reader->read (&s->buffer, 0, toRead, 0, true, true);
        retire (bank[ch][slot].exchange (s, std::memory_order_acq_rel));
        return true;
    }

    // Pick the sound a channel plays: -1 = built-in kit, else a slot.
    void selectSample (int ch, int slot)
    {
        if (ch < 0 || ch >= kNumChannels) return;
        if (slot >= 0 && (slot >= kMaxSamplesPerChannel || getBankSample (ch, slot) == nullptr))
            return;
        activeSample[ch].store (slot);
    }

    int getActiveSample (int ch) const
    {
        if (ch < 0 || ch >= kNumChannels) return -1;
        return activeSample[ch].load();
    }

    // Step through the picker list (Built-in + filled slots), skipping
    // empty slots. Used by the sample popup wheel.
    void stepSample (int ch, int dir)
    {
        if (ch < 0 || ch >= kNumChannels) return;
        auto rows = getSampleRows (ch);
        if (rows.isEmpty()) return;
        int cur = getSampleRowForActive (ch);
        int next = (cur + dir + rows.size()) % rows.size();
        selectSample (ch, rows[next]);
    }

    // Picker rows for one channel: row 0 = Built-in, the rest are the
    // filled slots in slot order. Each row holds its slot number, or -1.
    juce::Array<int> getSampleRows (int ch) const
    {
        juce::Array<int> rows;
        rows.add (-1);
        for (int sl = 0; sl < kMaxSamplesPerChannel; ++sl)
            if (getBankSample (ch, sl) != nullptr)
                rows.add (sl);
        return rows;
    }

    juce::StringArray getSampleNames (int ch) const
    {
        juce::StringArray names;
        names.add ("Built-in");
        for (int sl = 0; sl < kMaxSamplesPerChannel; ++sl)
        {
            auto* s = getBankSample (ch, sl);
            if (s != nullptr)
                names.add (juce::String (sl + 1) + ": " + s->name);
        }
        return names;
    }

    int getSampleRowForActive (int ch) const
    {
        return getSampleRows (ch).indexOf (getActiveSample (ch));
    }

    juce::String getSampleSlotName (int ch, int slot) const
    {
        auto* s = getBankSample (ch, slot);
        return s != nullptr ? s->name : juce::String();
    }

    bool hasSample (int ch, int slot) const
    {
        return getBankSample (ch, slot) != nullptr;
    }

    // Click a filled box on the Samples page: the sound plays once.
    // The request crosses to the audio thread; the voice starts on
    // the next block, even while the transport is stopped.
    void triggerPreview (int ch, int slot)
    {
        if (ch < 0 || ch >= kNumChannels || slot < 0 || slot >= kMaxSamplesPerChannel)
            return;
        if (getBankSample (ch, slot) == nullptr)
            return;
        previewRequest.store (ch * kMaxSamplesPerChannel + slot);
    }

    const StoredSample* getBankSample (int ch, int slot) const
    {
        if (ch < 0 || ch >= kNumChannels || slot < 0 || slot >= kMaxSamplesPerChannel)
            return nullptr;
        return bank[ch][slot].load (std::memory_order_acquire);
    }

    // A replaced sample stays alive 40 s so any voice still playing
    // it finishes first (max sample 30 s). The editor timer calls
    // reclaimRetiredSamples; the destructor frees what is left.
    void retire (StoredSample* old)
    {
        if (old != nullptr)
            retired.push_back ({ old, juce::Time::getCurrentTime().toMilliseconds() });
    }

    void reclaimRetiredSamples()
    {
        juce::int64 now = juce::Time::getCurrentTime().toMilliseconds();
        for (int i = (int) retired.size() - 1; i >= 0; --i)
        {
            if (now - retired[i].second > 40000)
            {
                delete retired[i].first;
                retired.erase (retired.begin() + i);
            }
        }
    }

    double getBpmValue() const
    {
        return bpmParam != nullptr ? (double) bpmParam->load() : 140.0;
    }

    // v6: true while PLAY waits for the next DAW beat (editor shows WAIT).
    bool isWaitingForBeat() const { return waitingFlag.load(); }
    bool getPlayingState() const
    {
        return playingParam != nullptr && playingParam->load() > 0.5f;
    }

    // v7: SYNC choice index — 0 Beat, 1 = 1 Bar, 2 = 2 Bars, 3 = 4 Bars.
    int getQuantIndex() const
    {
        return quantParam != nullptr ? (int) quantParam->load() : 1;
    }

    bool isChannelMuted (int ch) const
    {
        return ch >= 0 && ch < kNumChannels
            && muteParam[ch] != nullptr && muteParam[ch]->load() > 0.5f;
    }

    // Build a 1-bar MIDI file from the live pattern. 16 steps = 16th notes,
    // notes 36..43 (C1..G1), velocity 100, ~90% step length. Muted channels
    // are left out. Tempo comes from the BPM parameter.
    juce::MidiFile buildPatternMidiFile() const
    {
        juce::MidiMessageSequence seq;
        double bpm = getBpmValue();
        if (bpm <= 0.0) bpm = 140.0;
        seq.addEvent (juce::MidiMessage::tempoMetaEvent ((int) (60000000.0 / bpm)), 0.0);

        const int ticksPerQuarter = 960;
        const int ticksPerStep = ticksPerQuarter / 4;
        const int noteLength = (int) (ticksPerStep * 0.9);

        for (int ch = 0; ch < kNumChannels; ++ch)
        {
            if (isChannelMuted (ch)) continue;
            for (int s = 0; s < kNumSteps; ++s)
            {
                if (! pattern[ch][s]) continue;
                double on = (double) (s * ticksPerStep);
                seq.addEvent (juce::MidiMessage::noteOn (1, 36 + ch, (juce::uint8) 100), on);
                seq.addEvent (juce::MidiMessage::noteOff (1, 36 + ch), on + noteLength);
            }
        }
        seq.updateMatchedPairs();

        juce::MidiFile file;
        file.setTicksPerQuarterNote (ticksPerQuarter);
        file.addTrack (seq);
        return file;
    }

    juce::File writePatternMidiFile() const
    {
        auto f = juce::File::getSpecialLocation (juce::File::tempDirectory)
                     .getChildFile ("boom808-pattern.mid");
        if (auto stream = f.createOutputStream())
            buildPatternMidiFile().writeTo (*stream);
        return f;
    }

    bool pattern[kNumChannels][kNumSteps] = {};
    bool slotPatterns[kNumSlots][kNumChannels][kNumSteps] = {};
    int currentSlot = 0;
    int presetIndex[kNumChannels] = {};
    // v7 custom presets per channel + the next Custom N number.
    std::vector<CustomPreset> customPatterns[kNumChannels];
    int nextCustomNumber[kNumChannels] = {};
    juce::AudioProcessorValueTreeState apvts;

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout()
    {
        juce::AudioProcessorValueTreeState::ParameterLayout layout;

        layout.add (std::make_unique<juce::AudioParameterBool> (
            juce::ParameterID { "playing", 1 }, "Playing", false));
        // v7: how long PLAY waits for — Beat, 1 Bar, 2 Bars, 4 Bars.
        // Default 1 Bar: PLAY starts step 1 on the next downbeat.
        layout.add (std::make_unique<juce::AudioParameterChoice> (
            juce::ParameterID { "quant", 1 }, "Sync",
            juce::StringArray { "Beat", "1 Bar", "2 Bars", "4 Bars" }, 1));
        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { "bpm", 1 }, "BPM",
            juce::NormalisableRange<float> (60.0f, 200.0f, 1.0f), 140.0f));
        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { "master", 1 }, "Master",
            juce::NormalisableRange<float> (0.0f, 1.0f, 0.01f), 0.8f));

        for (int ch = 0; ch < kNumChannels; ++ch)
        {
            layout.add (std::make_unique<juce::AudioParameterFloat> (
                juce::ParameterID { "vol" + juce::String (ch), 1 },
                juce::String (kChannelNames[ch]) + " Vol",
                juce::NormalisableRange<float> (0.0f, 1.0f, 0.01f), 0.8f));
            layout.add (std::make_unique<juce::AudioParameterBool> (
                juce::ParameterID { "mute" + juce::String (ch), 1 },
                juce::String (kChannelNames[ch]) + " Mute", false));
            layout.add (std::make_unique<juce::AudioParameterFloat> (
                juce::ParameterID { "eq" + juce::String (ch), 1 },
                juce::String (kChannelNames[ch]) + " EQ",
                juce::NormalisableRange<float> (-1.0f, 1.0f, 0.01f), 0.0f));
        }

        return layout;
    }

    void triggerVoice (int ch, float velocity)
    {
        if (ch == 3) voices[4].active = false; // closed hat chokes open hat
        auto& v = voices[ch];
        v.active = true;
        v.t = 0.0;
        v.samplePos = 0.0;
        v.phase = 0.0;
        v.velocity = velocity;
        v.lpState = 0.0f;
        v.hpState = 0.0f;
        v.hpPrev = 0.0f;
        // v7: capture the channel's current sound now, so a sample
        // picked mid-hit never swaps the sound under a playing voice.
        int act = activeSample[ch].load();
        v.sample = (act >= 0) ? getBankSample (ch, act) : nullptr;
        v.sampleRateUsed = (v.sample != nullptr) ? v.sample->sampleRate : sampleRates[ch];
    }

    float renderVoice (int ch, DrumVoice& v);
    float renderSample (int ch, DrumVoice& v);
    void loadSamples();

    std::atomic<float>* bpmParam = nullptr;
    std::atomic<float>* masterParam = nullptr;
    std::atomic<float>* playingParam = nullptr;
    std::atomic<float>* quantParam = nullptr;
    std::atomic<float>* volParam[kNumChannels] = {};
    std::atomic<float>* muteParam[kNumChannels] = {};
    std::atomic<float>* eqParam[kNumChannels] = {};

    // Per-channel tilt EQ: low shelf 200 Hz + high shelf 6 kHz.
    juce::dsp::IIR::Filter<float> eqLow[kNumChannels], eqHigh[kNumChannels];
    float eqSmooth[kNumChannels] = {};

    void updateEqCoefficients (int ch, float tilt)
    {
        float g = std::pow (10.0f, tilt * 12.0f / 20.0f);
        *eqLow[ch].coefficients = *juce::dsp::IIR::Coefficients<float>::makeLowShelf (
            sampleRateHz, 200.0, 0.7071, 1.0f / g);
        *eqHigh[ch].coefficients = *juce::dsp::IIR::Coefficients<float>::makeHighShelf (
            sampleRateHz, 6000.0, 0.7071, g);
    }

    DrumVoice voices[kNumChannels];
    // Embedded 808 kit (one fixed WAV per channel, BinaryData). Empty buffer
    // = sample missing -> renderVoice falls back to synthesis.
    std::array<juce::AudioBuffer<float>, kNumChannels> sampleBuffers;
    std::array<double, kNumChannels> sampleRates = {};
    // v7 sample bank: one stored sample per slot, swapped atomically.
    // The audio thread only reads; the message thread only swaps.
    std::atomic<StoredSample*> bank[kNumChannels][kMaxSamplesPerChannel];
    std::atomic<int> activeSample[kNumChannels]; // -1 = built-in kit
    std::vector<std::pair<StoredSample*, juce::int64>> retired;
    // Preview voice: click a filled box, the sound plays once.
    struct PreviewVoice
    {
        bool active = false;
        const StoredSample* sample = nullptr;
        double pos = 0.0;
        double sr = 44100.0;
    };
    PreviewVoice previewVoice;
    std::atomic<int> previewRequest { -1 }; // ch * 16 + slot, or -1
    bool samplesLoaded = false;
    double sampleRateHz = 44100.0;
    double samplesToNextStep = 0.0;
    int currentStep = 0;
    bool wasPlaying = false;

    // v6 quantized start: PLAY arms, then the pattern starts on the
    // next DAW boundary. pendingStart = PLAY on, DAW stopped, wait
    // for the transport. waitingForBeat = DAW playing, count down
    // to the next boundary (waitTargetBeat, in ppq quarter notes).
    // v7: transportFrozen = Studio One paused/stopped mid-pattern;
    // the step freezes until the transport plays again.
    bool pendingStart = false;
    bool waitingForBeat = false;
    bool transportFrozen = false;
    bool wasHostPlaying = false;
    double waitTargetBeat = 0.0;
    double samplesUntilBeat = 0.0;
    std::atomic<bool> waitingFlag { false };

    // Slots v1: a slot note queued by triggerSlot, applied in
    // startPatternNow (or on pause resume), so the new slot starts
    // at step 1. -1 = none queued.
    int pendingSlot = -1;

    // Start step 1 at once: step 0 sounds now, step 1 follows after
    // one 16th. Shared by the immediate-start path and the moment
    // a quantized wait expires.
    void startPatternNow (double samplesPerStep)
    {
        // Slots v1: a queued slot note switches the slot here, so
        // the new pattern starts at step 1.
        if (pendingSlot >= 0)
        {
            selectSlot (pendingSlot);
            pendingSlot = -1;
        }
        currentStep = 0;
        samplesToNextStep = samplesPerStep;
        pendingStart = false;
        waitingForBeat = false;
        transportFrozen = false;
        waitingFlag.store (false);
        for (int ch = 0; ch < kNumChannels; ++ch)
            if (pattern[ch][0] && muteParam[ch] != nullptr && ! muteParam[ch]->load())
                triggerVoice (ch, 1.0f);
    }

    // v7: SYNC spacing in quarter notes — Beat 1, 1 Bar 4, 2 Bars 8,
    // 4 Bars 16. A bar is 4 quarter notes (4/4).
    double quantBeats() const
    {
        switch (getQuantIndex())
        {
            case 0:  return 1.0;
            case 2:  return 8.0;
            case 3:  return 16.0;
            default: return 4.0;
        }
    }

    // Arm a quantized wait for the next SYNC boundary after ppq.
    // Returns true when the wait starts; false when ppq sits on a
    // boundary already (caller starts at once instead).
    bool armWaitForNextBoundary (double ppq, double bpm)
    {
        double spacing = quantBeats();
        double nextBeat = std::ceil (ppq / spacing - 1e-4) * spacing;
        if (nextBeat <= ppq + 1e-4)
            return false;
        waitTargetBeat = nextBeat;
        samplesUntilBeat = (nextBeat - ppq) * (60.0 / bpm) * sampleRateHz;
        waitingForBeat = true;
        pendingStart = false;
        waitingFlag.store (true);
        return true;
    }

    // v7 pause fix: pick up at the step that matches the DAW
    // playhead. step = floor(ppq * 4) % 16 (16ths in 4/4). If ppq
    // sits on a 16th boundary, that step sounds now; otherwise the
    // step already sounded before the pause, so wait for the next
    // 16th boundary without retriggering it.
    void resyncToPlayhead (double ppq, double bpm)
    {
        // Slots v1: a slot note queued during the pause switches here.
        if (pendingSlot >= 0)
        {
            selectSlot (pendingSlot);
            pendingSlot = -1;
        }
        double steps = ppq * 4.0;
        double fl = std::floor (steps + 1e-4);
        int step = (int) fl % kNumSteps;
        if (step < 0) step += kNumSteps;
        currentStep = step;
        double frac = steps - fl;
        double samplesPerStep = (60.0 / bpm / 4.0) * sampleRateHz;
        pendingStart = false;
        waitingForBeat = false;
        transportFrozen = false;
        waitingFlag.store (false);
        if (frac < 1e-3)
        {
            samplesToNextStep = samplesPerStep;
            for (int ch = 0; ch < kNumChannels; ++ch)
                if (pattern[ch][currentStep] && muteParam[ch] != nullptr
                    && ! muteParam[ch]->load())
                    triggerVoice (ch, 1.0f);
        }
        else
        {
            samplesToNextStep = (1.0 - frac) * samplesPerStep;
        }
    }

    float hpSnare = 0.0f, lpSnare = 0.0f;
    float hpClap = 0.0f, lpClap = 0.0f;
    float hpHat = 0.0f, hpRim = 0.0f, hpCrash = 0.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Boom808Processor)
};

// ---- Sound synthesis: one sample of one voice. ----
float Boom808Processor::renderVoice (int ch, DrumVoice& v)
{
    // Real sample first; synthesis is only the fallback if a sample is missing.
    // v7: a picked stored sample counts as a real sample too.
    if (v.sample != nullptr || sampleBuffers[ch].getNumSamples() > 0)
        return renderSample (ch, v);

    const double dt = 1.0 / sampleRateHz;
    const double twoPi = juce::MathConstants<double>::twoPi;
    v.t += dt;
    const float t = (float) v.t;
    float out = 0.0f;

    switch (ch)
    {
        case 0: // Kick: sine, pitch drops 150 -> 45 Hz, fast click at the start.
        {
            double freq = 45.0 + 105.0 * std::exp (-v.t / 0.03);
            v.phase += twoPi * freq * dt;
            out = std::sin ((float) v.phase) * std::exp (-t / 0.12f);
            if (t < 0.008f)
                out += v.noise() * 0.4f * std::exp (-t / 0.002f);
            if (t > 0.6f) v.active = false;
            break;
        }
        case 1: // Snare: bandpassed noise + 180 Hz body.
        {
            float bp = onePoleLP (onePoleHP (v.noise(), v.hpState, v.hpPrev, hpSnare),
                                  v.lpState, lpSnare);
            v.phase += twoPi * 180.0 * dt;
            float body = std::sin ((float) v.phase) * std::exp (-t / 0.09f);
            out = bp * std::exp (-t / 0.055f) * 0.9f + body * 0.6f;
            if (t > 0.35f) v.active = false;
            break;
        }
        case 2: // Clap: 3 noise bursts, then a tail.
        {
            float bp = onePoleLP (onePoleHP (v.noise(), v.hpState, v.hpPrev, hpClap),
                                  v.lpState, lpClap);
            float env = 0.0f;
            const float bursts[3] = { 0.0f, 0.011f, 0.022f };
            for (float b : bursts)
                if (t >= b && t < b + 0.009f)
                    env = std::max (env, std::exp (-(t - b) / 0.003f));
            if (t >= 0.031f)
                env = std::max (env, 0.7f * std::exp (-(t - 0.031f) / 0.06f));
            out = bp * env;
            if (t > 0.4f) v.active = false;
            break;
        }
        case 3: // Closed hat: highpassed noise, very short.
        {
            float hp = onePoleHP (v.noise(), v.hpState, v.hpPrev, hpHat);
            out = hp * std::exp (-t / 0.012f) * 0.8f;
            if (t > 0.12f) v.active = false;
            break;
        }
        case 4: // Open hat: same, longer decay.
        {
            float hp = onePoleHP (v.noise(), v.hpState, v.hpPrev, hpHat);
            out = hp * std::exp (-t / 0.09f) * 0.8f;
            if (t > 0.6f) v.active = false;
            break;
        }
        case 5: // Tom: sine, pitch drops 210 -> 100 Hz.
        {
            double freq = 100.0 + 110.0 * std::exp (-v.t / 0.06);
            v.phase += twoPi * freq * dt;
            out = std::sin ((float) v.phase) * std::exp (-t / 0.09f);
            if (t > 0.5f) v.active = false;
            break;
        }
        case 6: // Rim: short click, 820 Hz tone + highpassed noise.
        {
            float hp = onePoleHP (v.noise(), v.hpState, v.hpPrev, hpRim);
            v.phase += twoPi * 820.0 * dt;
            float body = std::sin ((float) v.phase);
            out = (hp * 0.7f + body * 0.5f) * std::exp (-t / 0.008f);
            if (t > 0.08f) v.active = false;
            break;
        }
        case 7: // Crash: highpassed noise, long decay.
        {
            float hp = onePoleHP (v.noise(), v.hpState, v.hpPrev, hpCrash);
            out = hp * std::exp (-t / 0.25f) * 0.7f;
            if (t > 1.2f) v.active = false;
            break;
        }
        default:
            break;
    }

    return out * v.velocity;
}

// Play one embedded sample with linear interpolation (samples are 44.1 kHz,
// the host rate may differ). Mono files, so channels are averaged if needed.
float Boom808Processor::renderSample (int ch, DrumVoice& v)
{
    // v7: a voice plays the stored sample captured at trigger time,
    // or the built-in kit sample when none is picked for the channel.
    const juce::AudioBuffer<float>* buf = nullptr;
    double sr = 44100.0;
    if (v.sample != nullptr && ! v.sample->isEmpty())
    {
        buf = &v.sample->buffer;
        sr = v.sample->sampleRate;
    }
    else
    {
        buf = &sampleBuffers[ch];
        sr = sampleRates[ch];
    }
    const int numSamples = buf->getNumSamples();
    if (numSamples <= 0)
    {
        v.active = false;
        return 0.0f;
    }

    const double inc = (sr > 0.0 ? sr : 44100.0) / sampleRateHz;
    const int pos = (int) v.samplePos;
    const float frac = (float) (v.samplePos - pos);

    auto sampleAt = [buf] (int p)
    {
        if (p < 0 || p >= buf->getNumSamples()) return 0.0f;
        float s = 0.0f;
        for (int c = 0; c < buf->getNumChannels(); ++c)
            s += buf->getSample (c, p);
        return s / (float) juce::jmax (1, buf->getNumChannels());
    };

    float out = sampleAt (pos) + frac * (sampleAt (pos + 1) - sampleAt (pos));
    v.samplePos += inc;
    if (v.samplePos >= numSamples)
        v.active = false;
    return out * v.velocity;
}

void Boom808Processor::loadSamples()
{
    if (samplesLoaded) return;
    samplesLoaded = true;

    // One fixed kit, embedded via BinaryData. No switching in v3.
    static const struct { const void* data; int size; } defs[kNumChannels] =
    {
        { Boom808Samples::kick_wav,       Boom808Samples::kick_wavSize },
        { Boom808Samples::snare_wav,      Boom808Samples::snare_wavSize },
        { Boom808Samples::clap_wav,       Boom808Samples::clap_wavSize },
        { Boom808Samples::hat_closed_wav, Boom808Samples::hat_closed_wavSize },
        { Boom808Samples::hat_open_wav,   Boom808Samples::hat_open_wavSize },
        { Boom808Samples::tom_wav,        Boom808Samples::tom_wavSize },
        { Boom808Samples::rim_wav,        Boom808Samples::rim_wavSize },
        { Boom808Samples::crash_wav,      Boom808Samples::crash_wavSize },
    };

    juce::WavAudioFormat wavFormat;
    for (int ch = 0; ch < kNumChannels; ++ch)
    {
        if (defs[ch].data == nullptr || defs[ch].size <= 0) continue;
        std::unique_ptr<juce::AudioFormatReader> reader (wavFormat.createReaderFor (
            new juce::MemoryInputStream (defs[ch].data, (size_t) defs[ch].size, false), true));
        if (reader == nullptr) continue;
        sampleBuffers[ch].setSize ((int) reader->numChannels, (int) reader->lengthInSamples);
        reader->read (&sampleBuffers[ch], 0, (int) reader->lengthInSamples, 0, true, true);
        sampleRates[ch] = reader->sampleRate;
    }
}

// ---- Audio + sequencer. ----
void Boom808Processor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    buffer.clear();

    for (const auto meta : midi)
    {
        auto msg = meta.getMessage();
        if (msg.isNoteOn())
        {
            int note = msg.getNoteNumber();
            // Slots v1: MIDI 24..27 trigger slots A..D. The note picks
            // the slot and starts its pattern looping; the drums sound
            // only as part of that sequence. No single-drum MIDI notes
            // exist in this version, and slot notes switch even when
            // the editor is frozen, so an arrangement keeps working
            // while step edits stay protected.
            if (note >= kSlotTriggerBase && note < kSlotTriggerBase + kNumSlots)
                triggerSlot (note - kSlotTriggerBase);
        }
    }

    double bpm = bpmParam->load();
    bool hasPlayhead = false, hostPlaying = false, hasPpq = false;
    double ppq = 0.0;
    if (auto* ph = getPlayHead())
    {
        if (auto pos = ph->getPosition())
        {
            hasPlayhead = true;
            hostPlaying = pos->getIsPlaying();
            if (auto b = pos->getBpm())
                bpm = *b;
            if (auto p = pos->getPpqPosition())
            {
                hasPpq = true;
                ppq = *p;
            }
        }
    }

    const double samplesPerStep = (60.0 / bpm / 4.0) * sampleRateHz;
    const float master = masterParam->load();
    const bool playing = playingParam->load() > 0.5f;

    if (! playing)
    {
        pendingStart = false;
        waitingForBeat = false;
        transportFrozen = false;
        waitingFlag.store (false);
    }
    else if (! wasPlaying)
    {
        // PLAY just pressed: start at once only on a SYNC boundary,
        // or with no DAW clock. Otherwise wait for the next boundary.
        if (! hasPlayhead || ! hasPpq)
            startPatternNow (samplesPerStep);
        else if (! hostPlaying)
        {
            pendingStart = true;
            waitingForBeat = false;
            waitingFlag.store (true);
        }
        else if (! armWaitForNextBoundary (ppq, bpm))
            startPatternNow (samplesPerStep);
    }
    else if (pendingStart)
    {
        // PLAY pressed while Studio One stopped: wait for transport,
        // then wait for the next SYNC boundary.
        if (! hasPlayhead || ! hasPpq)
            startPatternNow (samplesPerStep);
        else if (hostPlaying && ! armWaitForNextBoundary (ppq, bpm))
            startPatternNow (samplesPerStep);
    }
    else if (waitingForBeat && hasPlayhead && ! hostPlaying)
    {
        // Studio One stopped mid-wait: arm again, wait for transport.
        waitingForBeat = false;
        pendingStart = true;
    }
    else if (transportFrozen)
    {
        // v7 pause fix: frozen mid-pattern. Resume picks up at the
        // step that matches the DAW playhead. No ppq: just unfreeze
        // and keep the frozen step position on the internal clock.
        if (hasPlayhead && hostPlaying)
        {
            if (hasPpq)
                resyncToPlayhead (ppq, bpm);
            else
                transportFrozen = false;
        }
    }
    else if (hasPlayhead && wasHostPlaying && ! hostPlaying)
    {
        // Studio One paused or stopped mid-pattern: cut the voices
        // at once and freeze the step. The sample loop below stays
        // silent for the sequencer until the transport plays again.
        // Space bar stop and the transport pause button both report
        // isPlaying false — this one path covers both.
        for (int ch = 0; ch < kNumChannels; ++ch)
            voices[ch].active = false;
        transportFrozen = true;
    }
    else if (pendingSlot >= 0 && ! waitingForBeat)
    {
        // Slots v1: a slot note arrived while running — wait for the
        // next SYNC boundary, then start that slot at step 1.
        if (! hasPlayhead || ! hasPpq)
            startPatternNow (samplesPerStep);
        else if (hostPlaying && ! armWaitForNextBoundary (ppq, bpm))
            startPatternNow (samplesPerStep);
    }
    wasPlaying = playing;
    wasHostPlaying = hostPlaying;

    for (int ch = 0; ch < kNumChannels; ++ch)
    {
        float target = eqParam[ch]->load();
        if (std::abs (target - eqSmooth[ch]) > 0.001f)
        {
            eqSmooth[ch] += (target - eqSmooth[ch]) * 0.1f;
            updateEqCoefficients (ch, eqSmooth[ch]);
        }
    }

    // v7 preview: a click on a filled sample box starts the sound once,
    // on the next block, even while the transport is stopped.
    int previewReq = previewRequest.exchange (-1);
    if (previewReq >= 0)
    {
        int pch = previewReq / kMaxSamplesPerChannel;
        int psl = previewReq % kMaxSamplesPerChannel;
        auto* s = getBankSample (pch, psl);
        if (s != nullptr && ! s->isEmpty())
        {
            previewVoice.active = true;
            previewVoice.sample = s;
            previewVoice.pos = 0.0;
            previewVoice.sr = s->sampleRate;
        }
    }

    // Preview plays raw (no mute, volume or EQ): it is an audition.
    auto renderPreview = [this] () -> float
    {
        if (! previewVoice.active || previewVoice.sample == nullptr)
            return 0.0f;
        const auto& pbuf = previewVoice.sample->buffer;
        int pnum = pbuf.getNumSamples();
        if (pnum <= 0)
        {
            previewVoice.active = false;
            return 0.0f;
        }
        double pinc = (previewVoice.sr > 0.0 ? previewVoice.sr : 44100.0) / sampleRateHz;
        int ppos = (int) previewVoice.pos;
        float pfrac = (float) (previewVoice.pos - ppos);
        auto at = [&pbuf] (int p)
        {
            if (p < 0 || p >= pbuf.getNumSamples()) return 0.0f;
            float s = 0.0f;
            for (int c = 0; c < pbuf.getNumChannels(); ++c)
                s += pbuf.getSample (c, p);
            return s / (float) juce::jmax (1, pbuf.getNumChannels());
        };
        float o = at (ppos) + pfrac * (at (ppos + 1) - at (ppos));
        previewVoice.pos += pinc;
        if (previewVoice.pos >= pnum)
            previewVoice.active = false;
        return o * 0.9f;
    };

    // Slots v1: bus 0 is the Mix; buses 1..8 are the drums, one stereo
    // pair each. Map a drum bus only when it fits the passed buffer —
    // a host that disabled buses, or a 2-channel test buffer, leaves
    // it unmapped and the mix still carries the sound.
    auto* outL = buffer.getWritePointer (0);
    auto* outR = buffer.getNumChannels() > 1 ? buffer.getWritePointer (1) : nullptr;
    float* drumL[kNumChannels] = {};
    float* drumR[kNumChannels] = {};
    for (int ch = 0; ch < kNumChannels; ++ch)
    {
        int nch = getChannelCountOfBus (false, ch + 1);
        int off = getChannelIndexInProcessBlockBuffer (false, ch + 1, 0);
        if (nch > 0 && off >= 0 && off + nch <= buffer.getNumChannels())
        {
            auto* ptrs = buffer.getArrayOfWritePointers();
            drumL[ch] = ptrs[off];
            if (nch > 1)
                drumR[ch] = ptrs[off + 1];
        }
    }

    for (int s = 0; s < buffer.getNumSamples(); ++s)
    {
        if (playing)
        {
            if (waitingForBeat)
            {
                // Count down to the next SYNC boundary, then start step 1.
                if (--samplesUntilBeat <= 0.0)
                    startPatternNow (samplesPerStep);
            }
            else if (! pendingStart && ! transportFrozen)
            {
                if (--samplesToNextStep <= 0.0)
                {
                    samplesToNextStep += samplesPerStep;
                    currentStep = (currentStep + 1) % kNumSteps;
                    for (int ch = 0; ch < kNumChannels; ++ch)
                        if (pattern[ch][currentStep] && ! muteParam[ch]->load())
                            triggerVoice (ch, 1.0f);
                }
            }
            // pendingStart: PLAY is armed, Studio One stopped — silent.
            // transportFrozen: Studio One paused — step frozen, silent.
            // (Voices keep rendering below, even while the step is frozen.)
        }

        float out = 0.0f;
        for (int ch = 0; ch < kNumChannels; ++ch)
        {
            if (! voices[ch].active) continue;
            float v = renderVoice (ch, voices[ch]);
            v = eqLow[ch].processSample (v);
            v = eqHigh[ch].processSample (v);
            v *= volParam[ch]->load();
            out += v;
            // The drum bus carries the channel dry (no master, no
            // tanh), so Studio One mixes each drum on its own channel.
            if (drumL[ch] != nullptr)
            {
                drumL[ch][s] = v;
                if (drumR[ch] != nullptr)
                    drumR[ch][s] = v;
            }
        }
        out += renderPreview();

        out = std::tanh (out * master * 0.9f);
        outL[s] = out;
        if (outR != nullptr)
            outR[s] = out;
    }
}

void Boom808Processor::getStateInformation (juce::MemoryBlock& destData)
{
    auto xml = apvts.copyState().createXml();
    auto* pat = new juce::XmlElement ("PATTERN");
    for (int ch = 0; ch < kNumChannels; ++ch)
    {
        juce::String row;
        for (int s = 0; s < kNumSteps; ++s)
            row += pattern[ch][s] ? "1" : "0";
        pat->setAttribute ("ch" + juce::String (ch), row);
    }
    xml->addChildElement (pat);
    // v5: all four global slots + the current slot.
    auto* slots = new juce::XmlElement ("SLOTS");
    slots->setAttribute ("current", currentSlot);
    for (int sl = 0; sl < kNumSlots; ++sl)
    {
        for (int ch = 0; ch < kNumChannels; ++ch)
        {
            juce::String row;
            for (int s = 0; s < kNumSteps; ++s)
                row += slotPatterns[sl][ch][s] ? "1" : "0";
            // The live slot is `pattern`, not `slotPatterns[currentSlot]`
            // (that copy is only refreshed on a switch), so save the
            // live pattern for the current slot.
            if (sl == currentSlot)
            {
                row.clear();
                for (int s = 0; s < kNumSteps; ++s)
                    row += pattern[ch][s] ? "1" : "0";
            }
            slots->setAttribute ("s" + juce::String (sl) + "ch" + juce::String (ch), row);
        }
    }
    xml->addChildElement (slots);
    // v7: custom presets per channel + the next Custom N number, so
    // saved patterns and their names survive a session reload.
    auto* customs = new juce::XmlElement ("CUSTOMS");
    for (int ch = 0; ch < kNumChannels; ++ch)
    {
        customs->setAttribute ("ch" + juce::String (ch) + "next", nextCustomNumber[ch]);
        for (int i = 0; i < (int) customPatterns[ch].size(); ++i)
        {
            juce::String row;
            for (int s = 0; s < kNumSteps; ++s)
                row += customPatterns[ch][i].steps[s] ? "1" : "0";
            customs->setAttribute ("ch" + juce::String (ch) + "num" + juce::String (i),
                                   customPatterns[ch][i].number);
            customs->setAttribute ("ch" + juce::String (ch) + "pat" + juce::String (i), row);
        }
    }
    xml->addChildElement (customs);
    // v7: stored samples per channel + the picked sound per channel.
    // Each filled slot is stored as a 16-bit WAV, base64 in the XML,
    // so the samples travel with the Studio One session.
    auto* smp = new juce::XmlElement ("SAMPLES");
    for (int ch = 0; ch < kNumChannels; ++ch)
    {
        smp->setAttribute ("ch" + juce::String (ch) + "active", getActiveSample (ch));
        for (int sl = 0; sl < kMaxSamplesPerChannel; ++sl)
        {
            auto* s = getBankSample (ch, sl);
            if (s == nullptr || s->isEmpty())
                continue;
            juce::MemoryBlock mb;
            {
                juce::WavAudioFormat wav;
                // The writer owns the stream; it writes into mb.
                auto* mos = new juce::MemoryOutputStream (mb, false);
                if (auto* w = wav.createWriterFor (mos, s->sampleRate,
                        (unsigned int) s->buffer.getNumChannels(), 16, {}, 0))
                {
                    w->writeFromAudioSampleBuffer (s->buffer, 0, s->buffer.getNumSamples());
                    delete w;
                }
                else
                {
                    delete mos;
                }
            }
            if (mb.getSize() == 0)
                continue;
            juce::String key = "ch" + juce::String (ch) + "s" + juce::String (sl);
            smp->setAttribute (key + "name", s->name);
            smp->setAttribute (key + "sr", s->sampleRate);
            smp->setAttribute (key + "data",
                juce::Base64::toBase64 (mb.getData(), mb.getSize()));
        }
    }
    xml->addChildElement (smp);
    copyXmlToBinary (*xml, destData);
}

// Button that starts an external file drag of the current pattern as MIDI.
// A plain TextButton gets no drag behaviour, so this subclass fires once
// per mouse-drag and hands the .mid file to the OS drag-and-drop.
class MidiDragButton : public juce::TextButton
{
public:
    std::function<void()> onDragStart;

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (! dragStarted && onDragStart != nullptr)
        {
            dragStarted = true;
            onDragStart();
        }
        TextButton::mouseDrag (e);
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        dragStarted = false;
        TextButton::mouseUp (e);
    }

private:
    bool dragStarted = false;
};

// SLOT button: click selects that slot directly (deterministic —
// the label is the slot, so there is no surprise cycle), and the
// mouse wheel steps to the next / previous slot.
class SlotButton : public juce::TextButton
{
public:
    std::function<void (int)> onWheel; // +1 = next slot, -1 = previous

    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& wheel) override
    {
        if (onWheel != nullptr && wheel.deltaY != 0.0f)
            onWheel (wheel.deltaY > 0.0f ? 1 : -1);
    }
};

// PATTERN button: clicking never changes the pattern. The mouse wheel
// steps through the presets, and hovering shows the preset list.
// v7: right-click saves the live pattern as a custom preset.
class PatternButton : public juce::TextButton
{
public:
    std::function<void (int)> onWheel;      // +1 = next preset, -1 = previous
    std::function<void()> onHoverEnter;
    std::function<void()> onHoverExit;
    std::function<void()> onRightClick;     // v7: save as Custom N

    void mouseDown (const juce::MouseEvent& e) override
    {
        if ((e.mods.isRightButtonDown() || e.mods.isPopupMenu())
            && onRightClick != nullptr)
        {
            onRightClick();
            return;
        }
        TextButton::mouseDown (e);
    }

    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& wheel) override
    {
        if (onWheel != nullptr && wheel.deltaY != 0.0f)
            onWheel (wheel.deltaY > 0.0f ? 1 : -1);
    }

    void mouseEnter (const juce::MouseEvent& e) override
    {
        TextButton::mouseEnter (e);
        if (onHoverEnter != nullptr) onHoverEnter();
    }

    void mouseExit (const juce::MouseEvent& e) override
    {
        TextButton::mouseExit (e);
        if (onHoverExit != nullptr) onHoverExit();
    }
};

// Hover list: the presets for one channel (Blank + 3 named + customs).
// v7: CLICK a row to select it — the old list ignored clicks, so
// hovering showed the presets but none of them could be picked.
// Right-click a custom row to delete it (built-ins never delete).
// The wheel still steps through the presets, the highlight follows.
class PatternListPopup : public juce::Component
{
public:
    std::function<void (int)> onWheel;
    std::function<void()> onHoverExit;
    std::function<void (int)> onSelectRow;  // v7: click selects the preset
    std::function<void (int)> onDeleteRow;  // v7: right-click deletes a custom

    PatternListPopup()
    {
        setAlwaysOnTop (true);
        for (int i = 0; i < kMaxRows; ++i)
        {
            rows[i].setFont (juce::Font (12.0f));
            // Labels never take the click: it lands on the popup,
            // which works out the row from the mouse position.
            rows[i].setInterceptsMouseClicks (false, false);
            addAndMakeVisible (rows[i]);
        }
    }

    void showFor (int ch, int current, const juce::StringArray& names)
    {
        numRows = juce::jlimit (1, kMaxRows, names.size());
        for (int i = 0; i < kMaxRows; ++i)
        {
            rows[i].setVisible (i < numRows);
            if (i >= numRows)
                continue;
            rows[i].setText (names[i], juce::dontSendNotification);
            rows[i].setColour (juce::Label::textColourId,
                               i == current ? juce::Colours::white : juce::Colours::grey);
            rows[i].setColour (juce::Label::backgroundColourId,
                               i == current ? juce::Colour (0xFFFF7A1A)
                                            : juce::Colours::transparentBlack);
        }
        resized();
        setVisible (true);
    }

    int getNumRows() const { return numRows; }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xFF2A2A2A));
        g.setColour (juce::Colour (0xFF555555));
        g.drawRect (getLocalBounds(), 1);
    }

    void resized() override
    {
        for (int i = 0; i < numRows; ++i)
            rows[i].setBounds (4, 4 + i * 20, getWidth() - 8, 20);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        int idx = (e.y - 4) / 20;
        if (idx < 0 || idx >= numRows)
            return;
        if ((e.mods.isRightButtonDown() || e.mods.isPopupMenu())
            && onDeleteRow != nullptr)
            onDeleteRow (idx);
        else if (onSelectRow != nullptr)
            onSelectRow (idx);
    }

    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& wheel) override
    {
        if (onWheel != nullptr && wheel.deltaY != 0.0f)
            onWheel (wheel.deltaY > 0.0f ? 1 : -1);
    }

    void mouseExit (const juce::MouseEvent& e) override
    {
        Component::mouseExit (e);
        if (onHoverExit != nullptr) onHoverExit();
    }

private:
    static constexpr int kMaxRows = 4 + kMaxCustomPresets; // Blank + 3 + customs
    std::array<juce::Label, kMaxRows> rows;
    int numRows = 4;
};

// v7 Samples page: one storage box. Drop an audio file on it to load,
// click a filled box to hear the sound once.
class SampleSlotButton : public juce::TextButton,
                         public juce::FileDragAndDropTarget
{
public:
    std::function<void (const juce::StringArray&)> onDropFiles;

    bool isInterestedInFileDrag (const juce::StringArray& files) override
    {
        for (auto& f : files)
            if (juce::File (f).existsAsFile())
                return true;
        return false;
    }

    void filesDropped (const juce::StringArray& files, int, int) override
    {
        if (onDropFiles != nullptr)
            onDropFiles (files);
    }
};

// ---- Barebones editor: 8 x 16 step grid, mute + volume per row. ----
class Boom808Editor : public juce::AudioProcessorEditor,
                      private juce::Timer
{
public:
    using ButtonAttachment = juce::AudioProcessorValueTreeState::ButtonAttachment;
    using SliderAttachment = juce::AudioProcessorValueTreeState::SliderAttachment;
    using ComboBoxAttachment = juce::AudioProcessorValueTreeState::ComboBoxAttachment;

    Boom808Editor (Boom808Processor& p)
        : AudioProcessorEditor (p), processor (p)
    {
        // NOTE: setSize() is called at the END of this constructor, not here.
        // setSize triggers resized() at once, and resized() touches the step
        // buttons — which do not exist until the loop below creates them.
        // Calling it first crashed the editor on open (no UI in Studio One).

        playButton.setButtonText ("PLAY");
        playButton.setClickingTogglesState (true);
        addAndMakeVisible (playButton);
        playAttachment = std::make_unique<ButtonAttachment> (processor.apvts, "playing", playButton);

        bpmSlider.setSliderStyle (juce::Slider::LinearHorizontal);
        bpmSlider.setRange (60.0, 200.0, 1.0);
        bpmSlider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 50, 20);
        addAndMakeVisible (bpmSlider);
        bpmAttachment = std::make_unique<SliderAttachment> (processor.apvts, "bpm", bpmSlider);

        masterSlider.setSliderStyle (juce::Slider::LinearHorizontal);
        masterSlider.setRange (0.0, 1.0, 0.01);
        masterSlider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 50, 20);
        addAndMakeVisible (masterSlider);
        masterAttachment = std::make_unique<SliderAttachment> (processor.apvts, "master", masterSlider);

        clearButton.setButtonText ("CLEAR");
        clearButton.onClick = [this] { processor.clearPattern(); refreshSteps(); };
        addAndMakeVisible (clearButton);

        freezeButton.setButtonText ("FREEZE");
        freezeButton.setClickingTogglesState (true);
        freezeButton.setTooltip ("Lock the pattern: steps, CLEAR and preset changes stop until you unfreeze");
        freezeButton.onClick = [this] { setFrozen (freezeButton.getToggleState()); };
        addAndMakeVisible (freezeButton);

        // v7 tabs: SEQUENCER and SAMPLES pages. Tabs sit at the very
        // top; everything else moves down 28 px in resized().
        sequencerTabButton.setButtonText ("SEQUENCER");
        sequencerTabButton.onClick = [this] { showPage (false); };
        addAndMakeVisible (sequencerTabButton);
        samplesTabButton.setButtonText ("SAMPLES");
        samplesTabButton.onClick = [this] { showPage (true); };
        addAndMakeVisible (samplesTabButton);

        // v5 global slots: one slot stores the full kit. Click a slot to
        // select it for editing, wheel steps through slots, MIDI 24..27
        // select slots A..D from the Studio One timeline.
        slotLabel.setText ("SLOT", juce::dontSendNotification);
        slotLabel.setFont (juce::Font (11.0f).boldened());
        addAndMakeVisible (slotLabel);
        for (int sl = 0; sl < kNumSlots; ++sl)
        {
            slotButtons[sl].setButtonText (kSlotNames[sl]);
            slotButtons[sl].setTooltip ("Slot: click to select, wheel to step, MIDI note "
                                        + juce::String (kSlotTriggerBase + sl)
                                        + " selects this slot from Studio One");
            slotButtons[sl].onClick = [this, sl]
            {
                if (frozen) return;
                processor.selectSlot (sl);
                refreshSteps();
            };
            slotButtons[sl].onWheel = [this] (int dir)
            {
                if (frozen) return;
                processor.stepSlot (dir);
                refreshSteps();
            };
            addAndMakeVisible (slotButtons[sl]);
        }
        slotHint.setText ("MIDI 24-27 = A-D", juce::dontSendNotification);
        slotHint.setFont (juce::Font (11.0f));
        addAndMakeVisible (slotHint);

        // v7 SYNC: how long PLAY waits — Beat, 1 Bar, 2 Bars, 4 Bars.
        syncLabel.setText ("SYNC", juce::dontSendNotification);
        syncLabel.setFont (juce::Font (11.0f).boldened());
        addAndMakeVisible (syncLabel);
        syncBox.addItem ("Beat", 1);
        syncBox.addItem ("1 Bar", 2);
        syncBox.addItem ("2 Bars", 3);
        syncBox.addItem ("4 Bars", 4);
        syncBox.setTooltip ("How long PLAY waits: next beat, or next 1, 2 or 4 bars");
        addAndMakeVisible (syncBox);
        syncAttachment = std::make_unique<ComboBoxAttachment> (processor.apvts, "quant", syncBox);

        addAndMakeVisible (patternPopup);
        patternPopup.setVisible (false);
        patternPopup.onHoverExit = [this] { hidePatternPopupSoon(); };
        patternPopup.onSelectRow = [this] (int idx)
        {
            if (frozen) return;
            int ch = popupChannel;
            if (ch < 0) return;
            processor.selectPreset (ch, idx);
            refreshSteps();
        };
        patternPopup.onDeleteRow = [this] (int idx)
        {
            if (frozen) return;
            int ch = popupChannel;
            if (ch < 0) return;
            processor.deleteCustomPreset (ch, idx);
            refreshSteps();
            showPatternPopup (ch);
        };

        // v7 sample picker: click a drum name to pick that channel's
        // sound. The wheel steps through Built-in + filled slots.
        addAndMakeVisible (samplePopup);
        samplePopup.setVisible (false);
        samplePopup.onHoverExit = [this] { hideSamplePopupSoon(); };
        samplePopup.onSelectRow = [this] (int idx)
        {
            int ch = samplePopupChannel;
            if (ch < 0) return;
            processor.selectSample (ch, processor.getSampleRows (ch)[idx]);
            refreshSampleSlots();
        };

        midiDragButton.setButtonText ("MIDI DRAG");
        midiDragButton.setTooltip ("Drag onto a Studio One track to drop the pattern as MIDI");
        midiDragButton.onDragStart = [this] { startMidiDrag(); };
        addAndMakeVisible (midiDragButton);

        volHeader.setText ("VOL", juce::dontSendNotification);
        volHeader.setFont (juce::Font (11.0f));
        addAndMakeVisible (volHeader);
        eqHeader.setText ("EQ", juce::dontSendNotification);
        eqHeader.setFont (juce::Font (11.0f));
        addAndMakeVisible (eqHeader);

        for (int ch = 0; ch < kNumChannels; ++ch)
        {
            // v7: the drum name is a button — click it to pick which
            // stored sample this channel plays (or the built-in sound).
            labels[ch].setButtonText (kChannelNames[ch]);
            labels[ch].setTooltip ("Click to pick the sound for this channel");
            labels[ch].onClick = [this, ch] { showSamplePopup (ch); };
            addAndMakeVisible (labels[ch]);

            patternButtons[ch].setButtonText (processor.getPresetName (ch));
            patternButtons[ch].onWheel = [this, ch] (int dir)
            {
                if (frozen) return;
                processor.stepPreset (ch, dir);
                refreshSteps();
            };
            patternButtons[ch].onHoverEnter = [this, ch] { showPatternPopup (ch); };
            patternButtons[ch].onHoverExit = [this] { hidePatternPopupSoon(); };
            patternButtons[ch].onRightClick = [this, ch]
            {
                if (frozen) return;
                if (processor.saveCurrentPatternAsCustom (ch))
                {
                    refreshSteps();
                    showPatternPopup (ch);
                }
            };
            addAndMakeVisible (patternButtons[ch]);

            for (int s = 0; s < kNumSteps; ++s)
            {
                auto b = std::make_unique<juce::TextButton>();
                b->setClickingTogglesState (true);
                b->setToggleState (processor.pattern[ch][s], juce::dontSendNotification);
                b->onClick = [this, ch, s]
                {
                    processor.setStep (ch, s, stepButtons[ch][s]->getToggleState());
                    processor.presetIndex[ch] = 0;
                    updateStepColour (ch, s);
                    updatePatternButton (ch);
                };
                addAndMakeVisible (b.get());
                stepButtons[ch][s] = std::move (b);
            }

            muteButtons[ch].setButtonText ("M");
            muteButtons[ch].setClickingTogglesState (true);
            addAndMakeVisible (muteButtons[ch]);
            muteAttachments[ch] = std::make_unique<ButtonAttachment> (
                processor.apvts, "mute" + juce::String (ch), muteButtons[ch]);

            volSliders[ch].setSliderStyle (juce::Slider::LinearHorizontal);
            volSliders[ch].setRange (0.0, 1.0, 0.01);
            volSliders[ch].setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
            addAndMakeVisible (volSliders[ch]);
            volAttachments[ch] = std::make_unique<SliderAttachment> (
                processor.apvts, "vol" + juce::String (ch), volSliders[ch]);

            eqSliders[ch].setSliderStyle (juce::Slider::LinearHorizontal);
            eqSliders[ch].setRange (-1.0, 1.0, 0.01);
            eqSliders[ch].setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
            addAndMakeVisible (eqSliders[ch]);
            eqAttachments[ch] = std::make_unique<SliderAttachment> (
                processor.apvts, "eq" + juce::String (ch), eqSliders[ch]);

            // v7 Samples page: 16 storage boxes per channel. Drop a
            // file on a box to load it, click a filled box to hear it.
            for (int sl = 0; sl < kMaxSamplesPerChannel; ++sl)
            {
                auto b = std::make_unique<SampleSlotButton>();
                b->setButtonText (juce::String (sl + 1));
                b->setTooltip ("Drop a sample here. Click a filled box to hear it.");
                b->onClick = [this, ch, sl]
                {
                    if (processor.hasSample (ch, sl))
                        processor.triggerPreview (ch, sl);
                };
                b->onDropFiles = [this, ch, sl] (const juce::StringArray& files)
                {
                    for (auto& f : files)
                    {
                        if (processor.loadSampleFromFile (ch, sl, juce::File (f)))
                            break; // first readable file wins
                    }
                    refreshSampleSlots();
                };
                addAndMakeVisible (b.get());
                b->setVisible (false); // sequencer page shows first
                sampleSlotButtons[ch][sl] = std::move (b);
            }
        }

        refreshSteps();
        refreshSampleSlots();
        showPage (false);
        updateSlotButtons();
        lastSeenSlot = processor.getCurrentSlot();
        startTimer (100); // pick up slot switches from MIDI trigger notes
        setSize (1080, 468);
    }

    void paint (juce::Graphics& g) override
    {
        // The editor must paint its own background: without this the plugin
        // window can show up blank in some hosts.
        g.fillAll (juce::Colour (0xFF1B1B1B));
        g.setColour (juce::Colour (0xFFFF7A1A));
        g.fillRect (0, 0, getWidth(), 3);
    }

    void resized() override
    {
        // v7 tabs take the top 28 px; every row below shifts down.
        sequencerTabButton.setBounds (10, 4, 110, 24);
        samplesTabButton.setBounds (124, 4, 110, 24);
        slotLabel.setBounds (10, 36, 40, 24);
        for (int sl = 0; sl < kNumSlots; ++sl)
            slotButtons[sl].setBounds (55 + sl * 36, 36, 32, 24);
        slotHint.setBounds (205, 36, 120, 24);
        syncLabel.setBounds (340, 36, 45, 24);
        syncBox.setBounds (390, 36, 100, 24);

        playButton.setBounds (10, 72, 90, 30);
        bpmSlider.setBounds (150, 72, 170, 30);
        masterSlider.setBounds (390, 72, 170, 30);
        midiDragButton.setBounds (860, 72, 110, 30);
        clearButton.setBounds (980, 72, 90, 30);
        freezeButton.setBounds (700, 72, 90, 30);
        volHeader.setBounds (870, 100, 80, 16);
        eqHeader.setBounds (955, 100, 115, 16);

        for (int ch = 0; ch < kNumChannels; ++ch)
        {
            int y = 118 + ch * 42;
            labels[ch].setBounds (10, y, 50, 40);
            patternButtons[ch].setBounds (62, y, 88, 40);
            for (int s = 0; s < kNumSteps; ++s)
                if (stepButtons[ch][s] != nullptr)
                    stepButtons[ch][s]->setBounds (155 + s * 42, y, 40, 40);
            muteButtons[ch].setBounds (835, y, 30, 40);
            volSliders[ch].setBounds (870, y, 80, 40);
            eqSliders[ch].setBounds (955, y, 115, 40);
            for (int sl = 0; sl < kMaxSamplesPerChannel; ++sl)
                if (sampleSlotButtons[ch][sl] != nullptr)
                    sampleSlotButtons[ch][sl]->setBounds (155 + sl * 42, y, 40, 40);
        }
    }

    void refreshSteps()
    {
        for (int ch = 0; ch < kNumChannels; ++ch)
        {
            for (int s = 0; s < kNumSteps; ++s)
            {
                stepButtons[ch][s]->setToggleState (processor.pattern[ch][s],
                                                    juce::dontSendNotification);
                updateStepColour (ch, s);
            }
            updatePatternButton (ch);
        }
        updateSlotButtons();
    }

    void updateSlotButtons()
    {
        int cur = processor.getCurrentSlot();
        for (int sl = 0; sl < kNumSlots; ++sl)
        {
            slotButtons[sl].setColour (juce::TextButton::buttonColourId,
                sl == cur ? juce::Colour (0xFFFF7A1A) : juce::Colour (0xFF2A2A2A));
            slotButtons[sl].setColour (juce::TextButton::textColourOffId,
                sl == cur ? juce::Colours::white : juce::Colours::grey);
        }
        lastSeenSlot = cur;
    }

    // MIDI trigger notes switch slots on the audio thread, where the
    // editor cannot be told directly — poll the current slot instead.
    // v6: also poll the quantized-start wait, so PLAY reads WAIT
    // while the pattern waits for the next DAW beat.
    void timerCallback() override
    {
        if (processor.getCurrentSlot() != lastSeenSlot)
            refreshSteps();

        processor.reclaimRetiredSamples();

        juce::String want = processor.isWaitingForBeat() ? "WAIT"
            : processor.getPlayingState() ? "STOP" : "PLAY";
        if (playButton.getButtonText() != want)
            playButton.setButtonText (want);
    }

    void updatePatternButton (int ch)
    {
        patternButtons[ch].setButtonText (processor.getPresetName (ch));
        if (patternPopup.isVisible() && popupChannel == ch)
            patternPopup.showFor (ch, processor.presetIndex[ch], getPresetNames (ch));
    }

    juce::StringArray getPresetNames (int ch) const
    {
        juce::StringArray names;
        for (int i = 0; i < processor.getPresetCount (ch); ++i)
            names.add (processor.getPresetRowName (ch, i));
        return names;
    }

    // FREEZE on: steps, CLEAR and preset changes stop. Play, BPM, master,
    // mute, volume, EQ and MIDI DRAG keep working — they never change
    // the pattern itself.
    void setFrozen (bool f)
    {
        frozen = f;
        freezeButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xFFC0392B));
        freezeButton.setColour (juce::TextButton::buttonColourId,
                                f ? juce::Colour (0xFFC0392B) : juce::Colour (0xFF2A2A2A));
        clearButton.setEnabled (! f);
        for (int sl = 0; sl < kNumSlots; ++sl)
            slotButtons[sl].setEnabled (! f);
        for (int ch = 0; ch < kNumChannels; ++ch)
            for (int s = 0; s < kNumSteps; ++s)
                if (stepButtons[ch][s] != nullptr)
                    stepButtons[ch][s]->setEnabled (! f);
        if (f)
        {
            patternPopup.setVisible (false);
            popupChannel = -1;
        }
    }

    void showPatternPopup (int ch)
    {
        popupChannel = ch;
        patternPopup.onWheel = [this, ch] (int dir)
        {
            if (frozen) return;
            processor.stepPreset (ch, dir);
            refreshSteps();
        };
        int bx = patternButtons[ch].getX();
        int by = patternButtons[ch].getBottom() + 2;
        int height = 8 + processor.getPresetCount (ch) * 20;
        if (by + height > getHeight())
            by = patternButtons[ch].getY() - height - 2;
        patternPopup.setBounds (bx, by, 120, height);
        patternPopup.showFor (ch, processor.presetIndex[ch], getPresetNames (ch));
    }

    // v7 pages: sequencer controls hide on the Samples page, sample
    // boxes hide on the sequencer page. Tabs, transport and the drum
    // name buttons stay on both pages.
    void showPage (bool samples)
    {
        samplesPage = samples;
        sequencerTabButton.setColour (juce::TextButton::buttonColourId,
            samples ? juce::Colour (0xFF2A2A2A) : juce::Colour (0xFFFF7A1A));
        samplesTabButton.setColour (juce::TextButton::buttonColourId,
            samples ? juce::Colour (0xFFFF7A1A) : juce::Colour (0xFF2A2A2A));
        for (int ch = 0; ch < kNumChannels; ++ch)
        {
            patternButtons[ch].setVisible (! samples);
            for (int s = 0; s < kNumSteps; ++s)
                if (stepButtons[ch][s] != nullptr)
                    stepButtons[ch][s]->setVisible (! samples);
            muteButtons[ch].setVisible (! samples);
            volSliders[ch].setVisible (! samples);
            eqSliders[ch].setVisible (! samples);
            for (int sl = 0; sl < kMaxSamplesPerChannel; ++sl)
                if (sampleSlotButtons[ch][sl] != nullptr)
                    sampleSlotButtons[ch][sl]->setVisible (samples);
        }
        volHeader.setVisible (! samples);
        eqHeader.setVisible (! samples);
        if (samples)
        {
            patternPopup.setVisible (false);
            popupChannel = -1;
        }
        else
        {
            samplePopup.setVisible (false);
            samplePopupChannel = -1;
        }
    }

    void refreshSampleSlots()
    {
        for (int ch = 0; ch < kNumChannels; ++ch)
        {
            for (int sl = 0; sl < kMaxSamplesPerChannel; ++sl)
            {
                auto* b = sampleSlotButtons[ch][sl].get();
                if (b == nullptr) continue;
                bool filled = processor.hasSample (ch, sl);
                juce::String name = processor.getSampleSlotName (ch, sl);
                b->setButtonText (filled ? name.substring (0, 8)
                                         : juce::String (sl + 1));
                b->setTooltip (filled ? name
                                      : "Drop a sample here. Click a filled box to hear it.");
                b->setColour (juce::TextButton::buttonColourId,
                    filled ? juce::Colour (0xFF8A4B12) : juce::Colour (0xFF242424));
                // The picked sound for the channel gets white text.
                b->setColour (juce::TextButton::textColourOffId,
                    processor.getActiveSample (ch) == sl ? juce::Colours::white
                                                         : juce::Colours::grey);
            }
        }
    }

    void showSamplePopup (int ch)
    {
        samplePopupChannel = ch;
        samplePopup.onWheel = [this, ch] (int dir)
        {
            processor.stepSample (ch, dir);
            refreshSampleSlots();
        };
        int bx = labels[ch].getX();
        int by = labels[ch].getBottom() + 2;
        int height = 8 + processor.getSampleNames (ch).size() * 20;
        if (by + height > getHeight())
            by = labels[ch].getY() - height - 2;
        samplePopup.setBounds (bx, by, 140, height);
        samplePopup.showFor (ch, processor.getSampleRowForActive (ch),
                             processor.getSampleNames (ch));
    }

    void hideSamplePopupSoon()
    {
        juce::Component::SafePointer<Boom808Editor> safe (this);
        juce::Timer::callAfterDelay (120, [safe]
        {
            if (safe == nullptr || ! safe->samplePopup.isVisible())
                return;
            int ch = safe->samplePopupChannel;
            if (ch < 0)
                return;
            bool overButton = safe->labels[ch].isMouseOver (true);
            bool overPopup = safe->samplePopup.isMouseOver (true);
            if (! overButton && ! overPopup)
            {
                safe->samplePopup.setVisible (false);
                safe->samplePopupChannel = -1;
            }
        });
    }

    // Hide only once the mouse has left both the button and the list,
    // so moving between them never flickers the list away.
    void hidePatternPopupSoon()
    {
        juce::Component::SafePointer<Boom808Editor> safe (this);
        juce::Timer::callAfterDelay (120, [safe]
        {
            if (safe == nullptr || ! safe->patternPopup.isVisible())
                return;
            int ch = safe->popupChannel;
            if (ch < 0)
                return;
            bool overButton = safe->patternButtons[ch].isMouseOver (true);
            bool overPopup = safe->patternPopup.isMouseOver (true);
            if (! overButton && ! overPopup)
            {
                safe->patternPopup.setVisible (false);
                safe->popupChannel = -1;
            }
        });
    }

    // Write the live pattern to a temp .mid file and hand it to the OS drag,
    // so Studio One accepts the drop onto an instrument track.
    void startMidiDrag()
    {
        auto file = processor.writePatternMidiFile();
        if (file.existsAsFile())
            juce::DragAndDropContainer::performExternalDragDropOfFiles (
                { file.getFullPathName() }, false, this);
    }

    void updateStepColour (int ch, int s)
    {
        auto* b = stepButtons[ch][s].get();
        bool downbeat = (s % 4 == 0);
        b->setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xFFFF7A1A));
        b->setColour (juce::TextButton::buttonColourId,
                      downbeat ? juce::Colour (0xFF3A3A3A) : juce::Colour (0xFF242424));
        b->setColour (juce::TextButton::textColourOnId, juce::Colours::white);
        b->setColour (juce::TextButton::textColourOffId, juce::Colours::grey);
    }

private:
    Boom808Processor& processor;
    juce::Label volHeader, eqHeader, slotLabel, slotHint, syncLabel;
    juce::ComboBox syncBox;
    juce::TextButton playButton, clearButton, freezeButton;
    juce::TextButton sequencerTabButton, samplesTabButton;
    bool samplesPage = false;
    std::array<SlotButton, kNumSlots> slotButtons;
    int lastSeenSlot = 0;
    MidiDragButton midiDragButton;
    PatternListPopup patternPopup;
    int popupChannel = -1;
    PatternListPopup samplePopup;
    int samplePopupChannel = -1;
    bool frozen = false;
    juce::Slider bpmSlider, masterSlider;
    std::array<juce::TextButton, kNumChannels> labels;
    std::array<PatternButton, kNumChannels> patternButtons;
    std::array<std::array<std::unique_ptr<juce::TextButton>, kNumSteps>, kNumChannels> stepButtons;
    std::array<std::array<std::unique_ptr<SampleSlotButton>, kMaxSamplesPerChannel>, kNumChannels> sampleSlotButtons;
    std::array<juce::TextButton, kNumChannels> muteButtons;
    std::array<juce::Slider, kNumChannels> volSliders, eqSliders;
    std::unique_ptr<ButtonAttachment> playAttachment;
    std::unique_ptr<ComboBoxAttachment> syncAttachment;
    std::unique_ptr<SliderAttachment> bpmAttachment, masterAttachment;
    std::array<std::unique_ptr<ButtonAttachment>, kNumChannels> muteAttachments;
    std::array<std::unique_ptr<SliderAttachment>, kNumChannels> volAttachments, eqAttachments;
};

juce::AudioProcessorEditor* Boom808Processor::createEditor()
{
    return new Boom808Editor (*this);
}

void Boom808Processor::setStateInformation (const void* data, int size)
{
    if (auto xml = getXmlFromBinary (data, size))
    {
        if (xml->hasTagName (apvts.state.getType()))
            apvts.replaceState (juce::ValueTree::fromXml (*xml));

        if (auto* slots = xml->getChildByName ("SLOTS"))
        {
            for (int sl = 0; sl < kNumSlots; ++sl)
            {
                for (int ch = 0; ch < kNumChannels; ++ch)
                {
                    auto row = slots->getStringAttribute (
                        "s" + juce::String (sl) + "ch" + juce::String (ch));
                    for (int s = 0; s < kNumSteps && s < row.length(); ++s)
                        slotPatterns[sl][ch][s] = (row[s] == '1');
                }
            }
            int sl = slots->getIntAttribute ("current", 0);
            currentSlot = 0;
            for (int ch = 0; ch < kNumChannels; ++ch)
            {
                for (int s = 0; s < kNumSteps; ++s)
                    pattern[ch][s] = slotPatterns[juce::jlimit (0, kNumSlots - 1, sl)][ch][s];
                presetIndex[ch] = 0;
            }
            currentSlot = juce::jlimit (0, kNumSlots - 1, sl);
        }
        else if (auto* pat = xml->getChildByName ("PATTERN"))
        {
            // v4 sessions have no SLOTS: the old pattern becomes slot A.
            for (int ch = 0; ch < kNumChannels; ++ch)
            {
                auto row = pat->getStringAttribute ("ch" + juce::String (ch));
                for (int s = 0; s < kNumSteps && s < row.length(); ++s)
                {
                    pattern[ch][s] = (row[s] == '1');
                    slotPatterns[0][ch][s] = pattern[ch][s];
                }
            }
            currentSlot = 0;
        }

        // v7: custom presets. Old sessions have no CUSTOMS: the lists
        // reset to empty. A fresh state replaces the old customs.
        for (int ch = 0; ch < kNumChannels; ++ch)
        {
            customPatterns[ch].clear();
            nextCustomNumber[ch] = 0;
        }
        if (auto* customs = xml->getChildByName ("CUSTOMS"))
        {
            for (int ch = 0; ch < kNumChannels; ++ch)
            {
                nextCustomNumber[ch] = customs->getIntAttribute (
                    "ch" + juce::String (ch) + "next", 0);
                for (int i = 0; i < kMaxCustomPresets; ++i)
                {
                    juce::String key = "ch" + juce::String (ch) + "pat" + juce::String (i);
                    if (! customs->hasAttribute (key))
                        break;
                    CustomPreset cp;
                    cp.number = customs->getIntAttribute (
                        "ch" + juce::String (ch) + "num" + juce::String (i), i + 1);
                    auto row = customs->getStringAttribute (key);
                    for (int s = 0; s < kNumSteps && s < row.length(); ++s)
                        cp.steps[s] = (row[s] == '1');
                    customPatterns[ch].push_back (cp);
                }
            }
        }

        // v7: stored samples. Old sessions have no SAMPLES: the bank
        // resets to empty and every channel plays the built-in kit.
        for (int ch = 0; ch < kNumChannels; ++ch)
        {
            activeSample[ch].store (-1);
            for (int sl = 0; sl < kMaxSamplesPerChannel; ++sl)
                retire (bank[ch][sl].exchange (nullptr, std::memory_order_acq_rel));
        }
        if (auto* smp = xml->getChildByName ("SAMPLES"))
        {
            for (int ch = 0; ch < kNumChannels; ++ch)
            {
                int act = smp->getIntAttribute ("ch" + juce::String (ch) + "active", -1);
                if (act >= 0 && act < kMaxSamplesPerChannel)
                    activeSample[ch].store (act);
                for (int sl = 0; sl < kMaxSamplesPerChannel; ++sl)
                {
                    juce::String key = "ch" + juce::String (ch) + "s" + juce::String (sl);
                    if (! smp->hasAttribute (key + "data"))
                        continue;
                    juce::MemoryBlock mb;
                    {
                        juce::MemoryOutputStream mos (mb, false);
                        if (! juce::Base64::convertFromBase64 (
                                mos, smp->getStringAttribute (key + "data")))
                            continue;
                    }
                    juce::MemoryInputStream* mis = new juce::MemoryInputStream (
                        mb.getData(), mb.getSize(), false);
                    juce::WavAudioFormat wav;
                    // The reader owns the stream: it deletes it, so the
                    // stream must be heap-allocated, never a stack object.
                    std::unique_ptr<juce::AudioFormatReader> reader (
                        wav.createReaderFor (mis, true));
                    if (reader == nullptr)
                        continue;
                    auto* s = new StoredSample();
                    s->name = smp->getStringAttribute (key + "name");
                    s->sampleRate = smp->getDoubleAttribute (key + "sr", reader->sampleRate);
                    s->buffer.setSize ((int) reader->numChannels,
                                       (int) reader->lengthInSamples);
                    reader->read (&s->buffer, 0, (int) reader->lengthInSamples, 0, true, true);
                    if (s->isEmpty())
                    {
                        delete s;
                        continue;
                    }
                    retire (bank[ch][sl].exchange (s, std::memory_order_acq_rel));
                }
            }
        }

        if (auto* ed = dynamic_cast<Boom808Editor*> (getActiveEditor()))
        {
            ed->refreshSteps();
            ed->refreshSampleSlots();
        }
    }
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new Boom808Processor();
}
