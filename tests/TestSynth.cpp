#include <juce_audio_utils/juce_audio_utils.h>
class Synth : public juce::AudioProcessor {
public:
    Synth() : AudioProcessor (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo(), true))
    { addParameter (level = new juce::AudioParameterFloat ({ "level", 1 }, "Level", 0.0f, 1.0f, 0.5f)); }
    const juce::String getName() const override { return "SF1 Test Synth"; }
    void prepareToPlay (double sr, int) override { rate = sr; }
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer& midi) override
    {
        b.clear();
        int pos = 0;
        auto render = [&] (int end) {
            for (; pos < end; ++pos) {
                if (note < 0) continue;
                auto s = (float) std::sin (phase) * level->get() * 0.4f;
                phase += juce::MathConstants<double>::twoPi * juce::MidiMessage::getMidiNoteInHertz (note) / rate;
                for (int c = 0; c < b.getNumChannels(); ++c) b.setSample (c, pos, s);
            }
        };
        for (auto m : midi) {
            render (m.samplePosition);
            auto msg = m.getMessage();
            if (msg.isNoteOn()) note = msg.getNoteNumber();
            else if ((msg.isNoteOff() && msg.getNoteNumber() == note) || msg.isAllNotesOff()) note = -1;
        }
        render (b.getNumSamples());
    }
    juce::AudioProcessorEditor* createEditor() override { return new juce::GenericAudioProcessorEditor (*this); }
    bool hasEditor() const override { return true; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock& d) override { juce::MemoryOutputStream (d, false).writeFloat (level->get()); }
    void setStateInformation (const void* d, int n) override { *level = juce::MemoryInputStream (d, (size_t) n, false).readFloat(); }
private:
    juce::AudioParameterFloat* level;
    double rate = 44100, phase = 0;
    int note = -1;
};
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Synth(); }
