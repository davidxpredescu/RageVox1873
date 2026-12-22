#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
using namespace juce;

struct Fx { const char* id; const char* name; bool on; float amount; };
static const Fx fx[] = {
    {"tune","Autotune",true,1.0f}, {"hp","Low Cut",true,0.3f}, {"eq","Auto EQ",true,0.7f},
    {"comp","Compressor",true,0.6f}, {"dist","Distortion",true,0.3f}, {"clip","Rage Clipper",true,0.3f},
    {"phone","Phone Filter",false,1.0f}, {"chorus","Chorus Width",false,0.4f},
    {"delay","Delay 1/4",false,0.25f}, {"verb","Reverb",true,0.2f} };

class RageVox : public AudioProcessor {
public:
    RageVox() : AudioProcessor(BusesProperties().withInput("In", AudioChannelSet::stereo())
                                                .withOutput("Out", AudioChannelSet::stereo())),
                state(*this, nullptr, "STATE", layout()) {}

    static AudioProcessorValueTreeState::ParameterLayout layout() {
        AudioProcessorValueTreeState::ParameterLayout p;
        p.add(std::make_unique<AudioParameterChoice>(ParameterID{"key",1}, "Key",
              StringArray{"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"}, 0));
        p.add(std::make_unique<AudioParameterChoice>(ParameterID{"scale",1}, "Scale",
              StringArray{"Chromatic","Major","Minor"}, 0));
        p.add(std::make_unique<AudioParameterFloat>(ParameterID{"speed",1}, "Retune ms", 0.0f, 200.0f, 0.0f));
        for (auto& f : fx) {
            p.add(std::make_unique<AudioParameterBool>(ParameterID{String(f.id)+"On",1}, String(f.name)+" On", f.on));
            p.add(std::make_unique<AudioParameterFloat>(ParameterID{f.id,1}, String(f.name)+" Amount", 0.0f, 1.0f, f.amount));
        }
        p.add(std::make_unique<AudioParameterFloat>(ParameterID{"out",1}, "Output dB", -24.0f, 12.0f, 0.0f));
        return p;
    }

    bool isBusesLayoutSupported(const BusesLayout& l) const override {
        auto o = l.getMainOutputChannelSet();
        return o == l.getMainInputChannelSet() && (o == AudioChannelSet::mono() || o == AudioChannelSet::stereo());
    }

    void prepareToPlay(double rate, int block) override {
        sr = (float) rate;
        dsp::ProcessSpec s{ rate, (uint32) block, (uint32) getTotalNumOutputChannels() };
        for (auto* f : { &hp, &phoneHp, &phoneLp }) { f->prepare(s); f->reset(); }
        hp.setType(dsp::StateVariableTPTFilterType::highpass);
        phoneHp.setType(dsp::StateVariableTPTFilterType::highpass);
        phoneLp.setType(dsp::StateVariableTPTFilterType::lowpass);
        phoneHp.setCutoffFrequency(500.0f); phoneLp.setCutoffFrequency(3000.0f);
        comp.prepare(s); comp.reset(); chorus.prepare(s); chorus.reset();
        verb.prepare(s); verb.reset();
        delay.setMaximumDelayInSamples((int) (rate * 2.0)); delay.prepare(s); delay.reset();
        hist.assign(2048, 0.0f); ring.setSize(2, 8192); ring.clear();
        write = count = 0; phase = 0; ratio = target = 1;
        zeromem(lp1, sizeof(lp1)); zeromem(lp2, sizeof(lp2)); zeromem(env, sizeof(env));
    }
    void releaseResources() override {}

    float v(const String& id) const { return state.getRawParameterValue(id)->load(); }
    bool on(const char* id) const { return v(String(id) + "On") > 0.5f; }

    void detectPitch() {
        float x[2048];
        for (int i = 0; i < 2048; ++i) x[i] = hist[(size_t) ((count + i) & 2047)];
        const int lo = (int) (sr / 800), hi = jmin(1023, (int) (sr / 70));
        float sum = 0, d[1024] = {};
        int best = 0;
        for (int lag = 1; lag <= hi; ++lag) {
            float diff = 0;
            for (int i = 0; i < 1024; ++i) { float e = x[i] - x[i + lag]; diff += e * e; }
            sum += diff;
            d[lag] = sum > 0 ? diff * (float) lag / sum : 1.0f;
            if (lag > lo && d[lag-1] < 0.15f && d[lag] > d[lag-1]) { best = lag - 1; break; }
        }
        if (best == 0) { target = 1; return; }
        float a = d[best-1], b = d[best], c = d[best+1], den = a - 2*b + c;
        float period = (float) best + (den != 0 ? 0.5f * (a - c) / den : 0.0f);
        float note = 69 + 12 * std::log2(sr / period / 440.0f);
        static const int masks[] = { 0xFFF, 0xAB5, 0x5AD };
        const int mask = masks[(int) v("scale")], key = (int) v("key");
        float bestNote = note, dist = 100;
        for (int n = (int) note - 2; n <= (int) note + 3; ++n)
            if ((mask >> ((n - key + 120) % 12)) & 1)
                if (std::abs((float) n - note) < dist) { dist = std::abs((float) n - note); bestNote = (float) n; }
        target = std::pow(2.0f, (bestNote - note) / 12.0f);
    }

    void autotune(AudioBuffer<float>& buf, int chans) {
        const float W = sr * 0.03f, amt = v("tune");
        const float ms = v("speed");
        const float k = ms < 1 ? 1.0f : 1 - std::exp(-1000.0f / (ms * sr));
        const bool active = on("tune");
        for (int i = 0; i < buf.getNumSamples(); ++i) {
            hist[(size_t) (count & 2047)] = buf.getSample(0, i);
            if ((++count & 511) == 0 && active) detectPitch();
            ratio += k * ((1 + (target - 1) * amt) - ratio);
            phase += (1 - ratio) / W;
            phase -= std::floor(phase);
            for (int ch = 0; ch < chans; ++ch) {
                ring.setSample(ch, write, buf.getSample(ch, i));
                float y = 0;
                for (int t = 0; t < 2; ++t) {
                    float p = phase + 0.5f * (float) t; p -= std::floor(p);
                    float r = (float) write - p * W - 1 + 8192;
                    int r0 = (int) r; float fr = r - (float) r0;
                    float s = ring.getSample(ch, r0 & 8191) * (1 - fr) + ring.getSample(ch, (r0+1) & 8191) * fr;
                    float g = std::sin(MathConstants<float>::pi * p);
                    y += s * g * g;
                }
                if (active) buf.setSample(ch, i, y);
            }
            write = (write + 1) & 8191;
        }
    }

    // Three-band tone balancer: listens to the voice and nudges lows and highs toward a bright target.
    void autoEq(AudioBuffer<float>& buf, int chans) {
        const float a1 = 1 - std::exp(-MathConstants<float>::twoPi * 250 / sr);
        const float a2 = 1 - std::exp(-MathConstants<float>::twoPi * 4000 / sr);
        const float slow = 1 - std::exp(-1.0f / (0.8f * sr)), amt = v("eq");
        float g[3] = { 1, 1, 1 };
        if (env[1] > 1.0e-6f) {
            auto db = [this](int b) { return 10 * std::log10(env[b] + 1.0e-12f); };
            g[0] = Decibels::decibelsToGain(jlimit(-9.0f, 9.0f, (-2 - (db(0) - db(1))) * amt));
            g[2] = Decibels::decibelsToGain(jlimit(-9.0f, 9.0f, (-7 - (db(2) - db(1))) * amt));
        }
        for (int i = 0; i < buf.getNumSamples(); ++i)
            for (int ch = 0; ch < chans; ++ch) {
                float x = buf.getSample(ch, i);
                lp1[ch] += a1 * (x - lp1[ch]); lp2[ch] += a2 * (x - lp2[ch]);
                float band[3] = { lp1[ch], lp2[ch] - lp1[ch], x - lp2[ch] };
                if (std::abs(x) > 0.01f)
                    for (int b = 0; b < 3; ++b) env[b] += slow * (band[b] * band[b] - env[b]);
                buf.setSample(ch, i, band[0]*g[0] + band[1] + band[2]*g[2]);
            }
    }

    void processBlock(AudioBuffer<float>& buf, MidiBuffer&) override {
        ScopedNoDenormals noDenormals;
        const int chans = jmin(2, buf.getNumChannels()), n = buf.getNumSamples();
        dsp::AudioBlock<float> block(buf);
        dsp::ProcessContextReplacing<float> ctx(block);

        autotune(buf, chans);
        if (on("hp")) { hp.setCutoffFrequency(60 + 240 * v("hp")); hp.process(ctx); }
        if (on("eq")) autoEq(buf, chans);
        if (on("comp")) {
            float a = v("comp");
            comp.setThreshold(-10 - 25 * a); comp.setRatio(2 + 8 * a);
            comp.setAttack(3); comp.setRelease(80); comp.process(ctx);
            buf.applyGain(Decibels::decibelsToGain(12 * a));
        }
        for (int ch = 0; ch < chans; ++ch) {
            auto* d = buf.getWritePointer(ch);
            const float drive = 1 + 15 * v("dist"), push = Decibels::decibelsToGain(18 * v("clip"));
            for (int i = 0; i < n; ++i) {
                if (on("dist")) d[i] = std::tanh(d[i] * drive) / std::sqrt(drive);
                if (on("clip")) d[i] = jlimit(-0.7f, 0.7f, d[i] * push);
            }
        }
        if (on("phone")) {
            AudioBuffer<float> dry; dry.makeCopyOf(buf);
            phoneHp.process(ctx); phoneLp.process(ctx);
            float a = v("phone"); buf.applyGain(a);
            for (int ch = 0; ch < chans; ++ch) buf.addFrom(ch, 0, dry, ch, 0, n, 1 - a);
        }
        if (on("chorus")) {
            chorus.setRate(0.8f); chorus.setDepth(0.25f); chorus.setCentreDelay(12);
            chorus.setFeedback(0); chorus.setMix(v("chorus")); chorus.process(ctx);
        }
        if (on("delay")) {
            double bpm = 140;
            if (auto* head = getPlayHead())
                if (auto pos = head->getPosition())
                    if (auto t = pos->getBpm()) bpm = *t;
            const float len = jmin(sr * 1.9f, (float) (60.0 / jmax(40.0, bpm)) * sr);
            for (int ch = 0; ch < chans; ++ch) {
                auto* d = buf.getWritePointer(ch);
                for (int i = 0; i < n; ++i) {
                    float echo = delay.popSample(ch, len);
                    delay.pushSample(ch, d[i] + echo * 0.35f);
                    d[i] += echo * v("delay");
                }
            }
        }
        if (on("verb")) {
            dsp::Reverb::Parameters p;
            p.roomSize = 0.6f; p.damping = 0.4f; p.width = 1.0f;
            p.wetLevel = v("verb") * 0.6f; p.dryLevel = 0.5f;
            verb.setParameters(p); verb.process(ctx);
        }
        buf.applyGain(Decibels::decibelsToGain(v("out")));
    }

    AudioProcessorEditor* createEditor() override { return new GenericAudioProcessorEditor(*this); }
    bool hasEditor() const override { return true; }
    const String getName() const override { return "RageVox"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 4.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const String getProgramName(int) override { return {}; }
    void changeProgramName(int, const String&) override {}
    void getStateInformation(MemoryBlock& m) override {
        if (auto xml = state.copyState().createXml()) copyXmlToBinary(*xml, m);
    }
    void setStateInformation(const void* data, int size) override {
        if (auto xml = getXmlFromBinary(data, size)) state.replaceState(ValueTree::fromXml(*xml));
    }

private:
    AudioProcessorValueTreeState state;
    float sr = 44100, phase = 0, ratio = 1, target = 1, lp1[2]{}, lp2[2]{}, env[3]{};
    int write = 0, count = 0;
    std::vector<float> hist;
    AudioBuffer<float> ring;
    dsp::StateVariableTPTFilter<float> hp, phoneHp, phoneLp;
    dsp::Compressor<float> comp;
    dsp::Chorus<float> chorus;
    dsp::DelayLine<float, dsp::DelayLineInterpolationTypes::Linear> delay;
    dsp::Reverb verb;
};

AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new RageVox(); }
