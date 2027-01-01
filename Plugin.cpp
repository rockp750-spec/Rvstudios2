#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
using namespace juce;

// YIN pitch tracker + pitch-synchronous delay-line shifter
struct Tuner {
    static constexpr int N = 8192, W = 512, ML = 360;
    float ring[N] {}, ds[W + ML] {};
    double sr = 48000; int pos = 0, dec = 2, dc = 0, hop = 0, off = 0;
    float acc = 0, c = 60, held = 0, slow = 0, ratio = 1, target = 1, win = 960, winT = 960, ph = .5f;
    bool voiced = false; float note = 0;

    void prepare (double s) { sr = s; dec = jmax (1, roundToInt (s / 24000.0)); }

    float detect() {
        const double r = sr / dec; const int maxL = jmin (ML - 2, int (r / 70)), minL = int (r / 900);
        float d[ML] {}, sum = 0, energy = 0;
        for (int i = 0; i < W; ++i) energy += ds[i] * ds[i];
        if (energy / W < 1.0e-5f) return 0;
        d[0] = 1;
        for (int t = 1; t <= maxL + 1; ++t) {
            float v = 0;
            for (int i = 0; i < W; ++i) { float x = ds[i] - ds[i + t]; v += x * x; }
            sum += v; d[t] = sum > 0 ? v * t / sum : 1;
        }
        for (int t = minL; t <= maxL; ++t)
            if (d[t] < .15f) {
                while (t < maxL && d[t + 1] < d[t]) ++t;
                float den = d[t-1] - 2 * d[t] + d[t+1];
                float f = t + (den != 0 ? .5f * (d[t-1] - d[t+1]) / den : 0);
                return float (r / f);
            }
        return 0;
    }

    void update (float hz, int key, int mask, float tune, float speedMs, float kill) {
        const float dt = float (512 / sr);
        if (hz <= 0) { note = 0; voiced = false; held = 0; target = 1; return; }
        float m = 69 + 12 * std::log2 (hz / 440);
        off = std::abs (m - c) > .8f ? off + 1 : 0;
        if (! voiced || off >= 5) { c = m; held = 0; off = 0; }
        else { c += (1 - std::exp (-dt / .18f)) * (m - c); held += dt; }
        voiced = true; winT = float (2 * sr / hz);
        float best = c, dist = 99;
        for (int n = int (c) - 3; n <= int (c) + 3; ++n)
            if ((mask >> (((n - key) % 12 + 12) % 12)) & 1)
                if (std::abs (n - c) < dist) { dist = std::abs (n - c); best = float (n); }
        note = best;
        slow += (1 - std::exp (-dt * 1000 / speedMs)) * (tune * (best - c) - slow);
        // vibrato is only removed once a note has been held (straight notes)
        float ramp = jlimit (0.f, 1.f, (held - .2f) / .2f);
        target = std::pow (2.f, (slow - kill * ramp * (m - c)) / 12);
    }

    float read (float delay) const {
        float p = pos - delay; while (p < 0) p += N;
        int i = int (p); float f = p - i;
        return ring[i % N] * (1 - f) + ring[(i + 1) % N] * f;
    }

    float process (float x, int key, int mask, float tune, float speed, float kill) {
        ring[pos] = x; acc += x;
        if (++dc >= dec) { std::memmove (ds, ds + 1, sizeof (float) * (W + ML - 1));
                           ds[W + ML - 1] = acc / dec; acc = 0; dc = 0; }
        if (++hop >= 512) { hop = 0; update (detect(), key, mask, tune, speed, kill); }
        ratio += .005f * (target - ratio); win += .002f * (winT - win);
        ph += (1 - ratio) / win;
        if (! voiced) ph += .001f * (.5f - ph);
        ph -= std::floor (ph);
        float g = square (std::sin (MathConstants<float>::pi * ph));
        float y = g * read (ph * win + 2) + (1 - g) * read (std::fmod (ph + .5f, 1.f) * win + 2);
        pos = (pos + 1) % N;
        return y;
    }
};

// one harmony voice: two-tap pitch shifter
struct Shifter {
    float ring[8192] {}, ph = .5f, win = 960; int pos = 0;
    float read (float d) const {
        float r = pos - d; if (r < 0) r += 8192;
        int i = int (r); float f = r - i;
        return ring[i & 8191] * (1 - f) + ring[(i + 1) & 8191] * f;
    }
    float process (float x, float ratio, float winT) {
        ring[pos] = x; win += .002f * (winT - win);
        ph += (1 - ratio) / win; ph -= std::floor (ph);
        float g = square (std::sin (MathConstants<float>::pi * ph));
        float y = g * read (ph * win + 2) + (1 - g) * read (std::fmod (ph + .5f, 1.f) * win + 2);
        pos = (pos + 1) & 8191; return y;
    }
};

class RvProc : public AudioProcessor {
public:
    AudioProcessorValueTreeState params;
    std::atomic<bool> playing { false };

    RvProc() : AudioProcessor (BusesProperties().withInput ("In", AudioChannelSet::stereo())
                                                .withOutput ("Out", AudioChannelSet::stereo())),
               params (*this, nullptr, "RV", layout()) {}

    static AudioProcessorValueTreeState::ParameterLayout layout() {
        AudioProcessorValueTreeState::ParameterLayout l;
        auto f = [&] (const char* id, const char* name, float lo, float hi, float def) {
            l.add (std::make_unique<AudioParameterFloat> (ParameterID { id, 1 }, name, lo, hi, def)); };
        f ("tune", "Tune", 0, 1, .6f);      f ("speed", "Retune ms", 5, 300, 80);
        f ("vib", "Kill Vibrato", 0, 1, 0); f ("pres", "Presence dB", -6, 6, 1.5f);
        f ("air", "Air dB", -6, 8, 2);      f ("deess", "De-ess", 0, 1, .4f);
        f ("comp", "Compress", 0, 1, .5f);  f ("warm", "Warmth", 0, 1, .3f);
        f ("delay", "Delay", 0, 1, .12f);   f ("rev", "Reverb", 0, 1, .22f);
        f ("width", "Width", 0, 1, .8f);    f ("bpm", "BPM", 50, 200, 90);
        f ("voice", "My Voice", 0, 1.5f, 1); f ("track", "Track", 0, 1.5f, .7f);
        f ("vdrive", "Tube Drive", 0, 1, 0); f ("vout", "Output dB", -12, 12, 0);
        f ("vbass", "Bass dB", -8, 8, 0);    f ("vmid", "Presence dB", -8, 8, 0);
        f ("vtreb", "Treble dB", -8, 8, 0);  f ("vopto", "Opto Limit", 0, 1, 0);
        f ("vrep", "Echo Repeats", 0, .8f, .3f); f ("vwow", "Tape Wow", 0, 1, 0);
        f ("cdrive", "Bus Drive", 0, 1, 0);  f ("clow", "Low dB", -6, 6, 0);
        f ("chigh", "High dB", -6, 6, 0);    f ("chfc", "HF Comp", 0, 1, 0);
        f ("cwidth", "Image", 0, 2, 1);      f ("ctrans", "Transformer", 0, 1, 0);
        f ("cglue", "Glue", 0, 1, 0);
        f ("h3", "Harmony 3rd", 0, 1, 0);   f ("h5", "Harmony 5th", 0, 1, 0);
        f ("hlow", "Low Harmony", 0, 1, 0); f ("hoct", "Octave Down", 0, 1, 0);
        f ("hup", "Octave Up", 0, 1, 0);
        f ("dbl", "Doubler", 0, 1, 0);      f ("chor", "Chorus", 0, 1, 0);
        f ("radio", "Radio", 0, 1, 0);      f ("gate", "Gate", 0, 1, 0);
        f ("rsize", "Reverb Size", 0, 1, .6f); f ("tape", "Tape", 0, 1, 0);
        f ("vcut", "Cut Original Voice", 0, 1, 0);
        f ("adapt", "Adaptive Tone", 0, 1, 0);
        f ("mlow", "Master Low dB", -6, 6, 0);  f ("mhigh", "Master High dB", -6, 6, 0);
        f ("mband", "Multiband", 0, 1, 0);      f ("mmono", "Mono Bass", 0, 1, 0);
        f ("mloud", "Loudness dB", 0, 9, 0);    f ("mout", "Output dB", -12, 0, 0);
        l.add (std::make_unique<AudioParameterChoice> (ParameterID { "key", 1 }, "Key",
            StringArray { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" }, 0));
        l.add (std::make_unique<AudioParameterChoice> (ParameterID { "scale", 1 }, "Scale",
            StringArray { "Chromatic","Major","Minor","Harmonic Minor","Bhairav","Kafi","Kalyan","Khamaj" }, 0));
        return l;
    }

    float p (const char* id) const { return params.getRawParameterValue (id)->load(); }

    bool isBusesLayoutSupported (const BusesLayout& b) const override {
        auto in = b.getMainInputChannelSet();
        return b.getMainOutputChannelSet() == AudioChannelSet::stereo()
            && (in == AudioChannelSet::mono() || in == AudioChannelSet::stereo());
    }

    void prepareToPlay (double s, int block) override {
        sr = s; tuner.prepare (s); echo.assign (size_t (s * 2), 0.f); ep = 0;
        wet.setSize (2, block); verb.setSampleRate (s); verb.reset();
        for (auto* flt : { &hp, &mud, &pres, &air, &sib, &vb, &vm, &vt }) flt->reset();
        for (int ch = 0; ch < 2; ++ch) { mLo[ch].reset(); mHi[ch].reset(); cLow[ch].reset(); cHigh[ch].reset(); }
        lim.prepare ({ s, uint32 (block), 2 }); lim.setThreshold (-1); lim.setRelease (80);
    }
    void releaseResources() override {}

    bool load (const URL& url) {
        AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<AudioFormatReader> r (fm.createReaderFor (
            url.createInputStream (URL::InputStreamOptions (URL::ParameterHandling::inAddress))));
        if (r == nullptr || r->lengthInSamples > r->sampleRate * 900) return false;
        AudioBuffer<float> b (2, int (r->lengthInSamples));
        r->read (&b, 0, b.getNumSamples(), 0, true, true);
        analyse (b, r->sampleRate);
        const SpinLock::ScopedLockType sl (lock);
        song = std::move (b); songRate = r->sampleRate; songPos = 0;
        return true;
    }
    // estimates key (major/minor) and tempo, then sets the controls
    void analyse (const AudioBuffer<float>& b, double rate) {
        const int n = b.getNumSamples(), size = 8192, hop = 512;
        dsp::FFT fft (13); std::vector<float> work (size * 2);
        double chroma[12] {};
        for (int start = 0; start + size <= n; start += size) {
            std::fill (work.begin(), work.end(), 0.f);
            for (int i = 0; i < size; ++i)
                work[size_t (i)] = (b.getSample (0, start + i) + b.getSample (1, start + i))
                    * (.25f - .25f * std::cos (MathConstants<float>::twoPi * i / size));
            fft.performFrequencyOnlyForwardTransform (work.data());
            for (int k = 1; k < size / 2; ++k) {
                double hz = k * rate / size;
                if (hz > 80 && hz < 2000)
                    chroma[((roundToInt (69 + 12 * std::log2 (hz / 440)) % 12) + 12) % 12] += work[size_t (k)];
            }
        }
        const double prof[2][12] = { { 6.35,2.23,3.48,2.33,4.38,4.09,2.52,5.19,2.39,3.66,2.29,2.88 },
                                     { 6.33,2.68,3.52,5.38,2.60,3.53,2.54,4.75,3.98,2.69,3.34,3.17 } };
        double best = -2; int bestKey = 0, minor = 0;
        double cm = 0; for (double v : chroma) cm += v / 12;
        for (int m = 0; m < 2; ++m) {
            double pm = 0; for (double v : prof[m]) pm += v / 12;
            for (int k = 0; k < 12; ++k) {
                double xy = 0, xx = 0, yy = 0;
                for (int i = 0; i < 12; ++i) {
                    double x = chroma[(i + k) % 12] - cm, y = prof[m][i] - pm;
                    xy += x * y; xx += x * x; yy += y * y;
                }
                double score = xy / std::sqrt (xx * yy + 1e-12);
                if (score > best) { best = score; bestKey = k; minor = m; }
            }
        }
        std::vector<float> onset; float last = 0;
        for (int start = 0; start + hop <= n; start += hop) {
            float e = 0;
            for (int i = 0; i < hop; ++i) e += square (b.getSample (0, start + i) + b.getSample (1, start + i));
            e = std::log (1 + e); onset.push_back (jmax (0.f, e - last)); last = e;
        }
        const double fps = rate / hop; double top = 0, bpm = 0;
        for (double t = 60; t <= 180; t += .5) {
            const double lag = fps * 60 / t; double sum = 0;
            for (size_t i = size_t (lag) + 1; i < onset.size(); ++i) {
                double j = i - lag; size_t a = size_t (j); double fr = j - a;
                sum += onset[i] * (onset[a] * (1 - fr) + onset[a + 1] * fr);
            }
            sum *= std::exp (-.5 * square (std::log2 (t / 100)));
            if (sum > top) { top = sum; bpm = t; }
        }
        auto set = [this] (const char* id, float v) {
            auto* q = params.getParameter (id); q->setValueNotifyingHost (q->convertTo0to1 (v)); };
        if (best > -1) { set ("key", float (bestKey)); set ("scale", minor ? 2.f : 1.f); }
        if (bpm > 0) set ("bpm", float (bpm));
        double mid = 0, side = 0;
        for (int i = 0; i < n; ++i) {
            mid  += square (b.getSample (0, i) + b.getSample (1, i));
            side += square (b.getSample (0, i) - b.getSample (1, i));
        }
        if (mid > 0) set ("width", float (jlimit (.3, 1.0, std::sqrt (side / mid) * 2)));
    }
    void rewind() { const SpinLock::ScopedLockType sl (lock); songPos = 0; }

    void processBlock (AudioBuffer<float>& buf, MidiBuffer&) override {
        ScopedNoDenormals nd;
        const int n = buf.getNumSamples(), ins = getTotalNumInputChannels();
        wet.setSize (2, n, false, false, true);
        auto* L = wet.getWritePointer (0); auto* R = wet.getWritePointer (1);

        double bpm = p ("bpm");
        if (auto* ph = getPlayHead())
            if (auto pos = ph->getPosition())
                if (auto t = pos->getBpm()) bpm = *t;
        const int dl = jlimit (1, int (echo.size()) - 1, int (sr * 60 / jmax (30.0, bpm)));

        static const int masks[] = { 0xfff, 0xab5, 0x5ad, 0x9ad, 0x9b3, 0x6ad, 0xad5, 0x6b5 };
        const int key = int (p ("key")), mask = masks[int (p ("scale"))];
        const float tune = p ("tune"), speed = p ("speed"), kill = p ("vib"),
                    de = p ("deess"), comp = p ("comp"), drive = 1 + 2 * p ("warm"), mix = p ("delay");

        hp.setCoefficients   (IIRCoefficients::makeHighPass (sr, 85));
        mud.setCoefficients  (IIRCoefficients::makePeakFilter (sr, 300, 1.0, .79f));
        pres.setCoefficients (IIRCoefficients::makePeakFilter (sr, 3500, .8, Decibels::decibelsToGain (p ("pres"))));
        air.setCoefficients  (IIRCoefficients::makeHighShelf (sr, 11000, .7, Decibels::decibelsToGain (p ("air"))));
        sib.setCoefficients  (IIRCoefficients::makeHighPass (sr, 6000));

        vb.setCoefficients (IIRCoefficients::makeLowShelf (sr, 110, .7, Decibels::decibelsToGain (p ("vbass"))));
        vm.setCoefficients (IIRCoefficients::makePeakFilter (sr, 2800, .6, Decibels::decibelsToGain (p ("vmid"))));
        vt.setCoefficients (IIRCoefficients::makeHighShelf (sr, 8000, .6, Decibels::decibelsToGain (p ("vtreb"))));
        const float vd = p ("vdrive"), td = 1 + 4 * vd, bias = .3f * vd, tb = std::tanh (bias),
                    vout = Decibels::decibelsToGain (p ("vout")), opto = p ("vopto"),
                    rep = p ("vrep"), wow = p ("vwow");
        const float oAtt = float (std::exp (-1 / (.012 * sr))), oRel = float (std::exp (-1 / (.4 * sr)));

        // harmony intervals follow the chosen scale
        const int hm = mask == 0xfff ? 0xab5 : mask;
        auto interval = [&] (int steps) {
            if (tuner.note <= 0) return 1.f;
            int m = int (tuner.note), left = std::abs (steps), dir = steps > 0 ? 1 : -1;
            while (left > 0) { m += dir; if ((hm >> (((m - key) % 12 + 12) % 12)) & 1) --left; }
            return std::pow (2.f, (m - tuner.note) / 12);
        };
        const float hr[5] = { interval (2), interval (4), interval (-2), .5f, 2.f },
                    hv[5] = { p ("h3"), p ("h5"), p ("hlow"), p ("hoct"), p ("hup") },
                    dbl = p ("dbl"), chor = p ("chor"), radio = p ("radio"), gate = p ("gate");
        rHp.setCoefficients (IIRCoefficients::makeHighPass (sr, 500));
        rLp.setCoefficients (IIRCoefficients::makeLowPass (sr, 3000));

        octLp[0].setCoefficients (IIRCoefficients::makeLowPass (sr, 3500));
        octLp[1].setCoefficients (IIRCoefficients::makeLowPass (sr, 7000));

        const float tape = p ("tape"), td2 = 1 + 1.5f * tape;
        tBump.setCoefficients (IIRCoefficients::makePeakFilter (sr, 100, .8, Decibels::decibelsToGain (2.5f * tape)));
        tLp.setCoefficients (IIRCoefficients::makeLowPass (sr, jmin (sr * .45, 20000.0 - 11000.0 * tape), .6));

        const float adapt = p ("adapt"),
                    aLo = float (1 - std::exp (-MathConstants<double>::twoPi * 300 / sr)),
                    aHi = float (1 - std::exp (-MathConstants<double>::twoPi * 4000 / sr)),
                    aSlow = float (1 - std::exp (-1 / (.3 * sr)));

        const float att = float (std::exp (-1 / (.005 * sr))), rel = float (std::exp (-1 / (.1 * sr)));
        for (int i = 0; i < n; ++i) {
            float x = ins > 1 ? .5f * (buf.getSample (0, i) + buf.getSample (1, i))
                    : ins == 1 ? buf.getSample (0, i) : 0.f;
            x = hp.processSingleSampleRaw (x);
            gLev = jmax (std::abs (x), gLev * rel);
            gGain += .002f * ((gLev >= .05f * gate ? 1.f : .1f) - gGain);
            x *= gGain;
            x = tuner.process (x, key, mask, tune, speed, kill);
            hGain += .002f * ((tuner.voiced ? 1.f : 0.f) - hGain);
            float harm = 0;
            for (int v = 0; v < 5; ++v) {
                float y = shift[v].process (x, hr[v], tuner.winT);
                if (v >= 3) y = octLp[v - 3].processSingleSampleRaw (y); // softer octaves
                harm += hv[v] * .6f * y;
            }
            harm *= hGain;
            x = pres.processSingleSampleRaw (mud.processSingleSampleRaw (x));

            // adaptive tone: trims boominess and lifts a dull top as you sing
            adLo += aLo * (x - adLo); adHi += aHi * (x - adHi);
            const float top = x - adHi;
            eAll += aSlow * (std::abs (x) - eAll); eLo += aSlow * (std::abs (adLo) - eLo);
            eHi += aSlow * (std::abs (top) - eHi);
            if (eAll > .005f)
                x += adapt * (top * jlimit (0.f, 1.f, (.15f - eHi / eAll) * 8)
                              - adLo * jlimit (0.f, .5f, eLo / eAll - .6f));

            float s = sib.processSingleSampleRaw (x);
            sEnv = jmax (std::abs (s), sEnv * rel);
            if (sEnv > .04f) x -= s * de * (1 - .04f / sEnv);

            float a = std::abs (x);
            env = a + (a > env ? att : rel) * (env - a);
            float over = Decibels::gainToDecibels (env) - (-16 - 12 * comp);
            float gr = over > 0 ? -over * (1 - 1 / (1 + 3 * comp)) : 0;
            x *= Decibels::decibelsToGain (gr + 6 * comp);

            x = std::tanh (x * drive) / drive;
            x = air.processSingleSampleRaw (x);

            x += harm;
            float band = rLp.processSingleSampleRaw (rHp.processSingleSampleRaw (x));
            x += radio * (band * 1.5f - x);

            // Valve: asymmetric tube stage, vintage EQ, slow opto limiter
            float tube = (std::tanh (td * x + bias) - tb) / (td * (1 - tb * tb));
            dcOff += .001f * (tube - dcOff); x = tube - dcOff;
            x = vt.processSingleSampleRaw (vm.processSingleSampleRaw (vb.processSingleSampleRaw (x)));
            float ax = std::abs (x);
            oEnv = ax + (ax > oEnv ? oAtt : oRel) * (oEnv - ax);
            float oOver = jmax (0.f, Decibels::gainToDecibels (oEnv) + 22);
            x *= Decibels::decibelsToGain (opto * (6 - .75f * oOver)) * vout;

            // tape machine: soft saturation, low bump, gentle top roll-off
            x = tBump.processSingleSampleRaw (std::tanh (td2 * x) / td2);
            float dull = tLp.processSingleSampleRaw (x);
            if (tape > 0) x = dull;

            // tape echo with wow
            const int len = int (echo.size());
            wowPh += float (.7 / sr); wowPh -= std::floor (wowPh);
            float d = jlimit (1.f, float (len - 2), dl + wow * .003f * float (sr) * std::sin (MathConstants<float>::twoPi * wowPh));
            float rp0 = ep - d; if (rp0 < 0) rp0 += len;
            int k0 = int (rp0); float fr0 = rp0 - k0;
            float e = echo[size_t (k0 % len)] * (1 - fr0) + echo[size_t ((k0 + 1) % len)] * fr0;
            lp += .3f * (e - lp);
            echo[size_t (ep)] = x + rep * lp;
            ep = (ep + 1) % int (echo.size());
            // doubler and chorus: short moving delays, different per side
            mod[mp] = x; lfo += float (.8 / sr); lfo -= std::floor (lfo);
            const float sw = std::sin (MathConstants<float>::twoPi * lfo), ms = float (sr) * .001f;
            auto tap = [&] (float d) { float r = mp - d; if (r < 0) r += 16384;
                                       int k = int (r); float f = r - k;
                                       return mod[k & 16383] * (1 - f) + mod[(k + 1) & 16383] * f; };
            L[i] = x + mix * lp + .6f * dbl * tap ((18 + sw) * ms) + .5f * chor * tap ((8 + 3 * sw) * ms);
            R[i] = x + mix * lp + .6f * dbl * tap ((27 - sw) * ms) + .5f * chor * tap ((8 - 3 * sw) * ms);
            mp = (mp + 1) & 16383;
        }

        Reverb::Parameters rp;
        rp.roomSize = p ("rsize"); rp.damping = .55f; rp.width = p ("width");
        rp.wetLevel = .5f * p ("rev"); rp.dryLevel = .5f;
        verb.setParameters (rp); verb.processStereo (L, R, n);

        buf.clear();
        const float vg = p ("voice"), tg = p ("track");
        for (int ch = 0; ch < 2; ++ch) buf.addFrom (ch, 0, wet, ch, 0, n, vg);

        const SpinLock::ScopedTryLockType sl (lock);
        if (sl.isLocked() && playing && song.getNumSamples() > 1) {
            const double step = songRate / sr;
            // reduce whatever sits in the centre of the voice range (usually the singer)
            const float cut = p ("vcut");
            cutHp.setCoefficients (IIRCoefficients::makeHighPass (sr, 150));
            cutLp.setCoefficients (IIRCoefficients::makeLowPass (sr, 7000));
            for (int i = 0; i < n && songPos < song.getNumSamples() - 1; ++i, songPos += step) {
                int k = int (songPos); float fr = float (songPos - k), v[2];
                for (int ch = 0; ch < 2; ++ch)
                    v[ch] = song.getSample (ch, k) * (1 - fr) + song.getSample (ch, k + 1) * fr;
                const float centre = cutLp.processSingleSampleRaw (cutHp.processSingleSampleRaw (.5f * (v[0] + v[1])));
                for (int ch = 0; ch < 2; ++ch) buf.addSample (ch, i, tg * (v[ch] - cut * centre));
            }
        }
        // Console: mix-bus processing on voice + track
        const float cd = 1 + 3 * p ("cdrive"), hfc = p ("chfc"), wd = p ("cwidth"),
                    tr = p ("ctrans"), glue = p ("cglue");
        for (int ch = 0; ch < 2; ++ch) {
            cLow[ch].setCoefficients (IIRCoefficients::makeLowShelf (sr, 90, .7, Decibels::decibelsToGain (p ("clow"))));
            cHigh[ch].setCoefficients (IIRCoefficients::makeHighShelf (sr, 12000, .6, Decibels::decibelsToGain (p ("chigh"))));
        }
        const float kHf = float (1 - std::exp (-MathConstants<double>::twoPi * 4000 / sr)),
                    kLf = float (1 - std::exp (-MathConstants<double>::twoPi * 150 / sr)),
                    gAtt = float (std::exp (-1 / (.03 * sr))), gRel = float (std::exp (-1 / (.2 * sr)));
        for (int i = 0; i < n; ++i) {
            float v[2];
            for (int ch = 0; ch < 2; ++ch) {
                float x = std::tanh (cd * buf.getSample (ch, i)) / cd;
                x = cHigh[ch].processSingleSampleRaw (cLow[ch].processSingleSampleRaw (x));
                hfLp[ch] += kHf * (x - hfLp[ch]);
                float hi = x - hfLp[ch];
                hfEnv[ch] = jmax (std::abs (hi), hfEnv[ch] * gRel);
                if (hfEnv[ch] > .08f) x -= hi * hfc * (1 - .08f / hfEnv[ch]);
                lfLp[ch] += kLf * (x - lfLp[ch]);
                x += tr * (std::tanh (3 * lfLp[ch]) / 2.2f - lfLp[ch]);
                v[ch] = x;
            }
            const float mid = .5f * (v[0] + v[1]), side = .5f * (v[0] - v[1]) * wd;
            const float a = jmax (std::abs (v[0]), std::abs (v[1]));
            gEnv = a + (a > gEnv ? gAtt : gRel) * (gEnv - a);
            const float over = jmax (0.f, Decibels::gainToDecibels (gEnv) + 14);
            const float g = Decibels::decibelsToGain (glue * (2 - .5f * over));
            buf.setSample (0, i, (mid + side) * g); buf.setSample (1, i, (mid - side) * g);
        }

        // Master: EQ, three-band compression, mono bass, loudness
        for (int ch = 0; ch < 2; ++ch) {
            mLo[ch].setCoefficients (IIRCoefficients::makeLowShelf (sr, 120, .7, Decibels::decibelsToGain (p ("mlow"))));
            mHi[ch].setCoefficients (IIRCoefficients::makeHighShelf (sr, 9000, .7, Decibels::decibelsToGain (p ("mhigh"))));
        }
        const float mb = p ("mband"), mono = p ("mmono"), loud = Decibels::decibelsToGain (p ("mloud")),
                    k1 = float (1 - std::exp (-MathConstants<double>::twoPi * 200 / sr)),
                    k2 = float (1 - std::exp (-MathConstants<double>::twoPi * 3000 / sr));
        for (int i = 0; i < n; ++i) {
            float low[2];
            for (int ch = 0; ch < 2; ++ch) {
                float x = mHi[ch].processSingleSampleRaw (mLo[ch].processSingleSampleRaw (buf.getSample (ch, i)));
                s1[ch] += k1 * (x - s1[ch]); s2[ch] += k2 * (x - s2[ch]);
                float band[3] = { s1[ch], s2[ch] - s1[ch], x - s2[ch] };
                x = 0;
                for (int b = 0; b < 3; ++b) {
                    float& e = bEnv[ch][b];
                    e = jmax (std::abs (band[b]), e * rel);
                    if (e > .12f) band[b] *= 1 - mb * .6f * (1 - .12f / e);
                    x += band[b];
                }
                mm[ch] += k1 * (x - mm[ch]); low[ch] = mm[ch];
                buf.setSample (ch, i, x);
            }
            const float centre = .5f * (low[0] + low[1]);
            for (int ch = 0; ch < 2; ++ch)
                buf.setSample (ch, i, (buf.getSample (ch, i) + mono * (centre - low[ch])) * loud);
        }

        dsp::AudioBlock<float> block (buf);
        lim.process (dsp::ProcessContextReplacing<float> (block));
        buf.applyGain (Decibels::decibelsToGain (p ("mout")));
    }

    AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const String getName() const override { return "Rvstudios"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 4; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const String getProgramName (int) override { return {}; }
    void changeProgramName (int, const String&) override {}
    void getStateInformation (MemoryBlock& d) override {
        if (auto x = params.copyState().createXml()) copyXmlToBinary (*x, d); }
    void setStateInformation (const void* d, int n) override {
        if (auto x = getXmlFromBinary (d, n)) params.replaceState (ValueTree::fromXml (*x)); }

private:
    Tuner tuner; double sr = 48000, songRate = 48000, songPos = 0;
    std::vector<float> echo; int ep = 0; float lp = 0, env = 0, sEnv = 0;
    IIRFilter cLow[2], cHigh[2]; float hfLp[2] {}, hfEnv[2] {}, lfLp[2] {}, gEnv = 0;
    Shifter shift[5]; float adLo = 0, adHi = 0, eAll = 0, eLo = 0, eHi = 0, s1[2] {}, s2[2] {}, mm[2] {}, bEnv[2][3] {};
    IIRFilter mLo[2], mHi[2]; IIRFilter cutHp, cutLp; IIRFilter octLp[2], tBump, tLp; IIRFilter rHp, rLp; float mod[16384] {}, lfo = 0, gLev = 0, gGain = 1, hGain = 0; int mp = 0;
    float dcOff = 0, oEnv = 0, wowPh = 0; IIRFilter vb, vm, vt; IIRFilter hp, mud, pres, air, sib; Reverb verb; dsp::Limiter<float> lim;
    AudioBuffer<float> wet, song; SpinLock lock;
};

struct Page : Component {
    std::vector<std::pair<Label*, Slider*>> items;
    std::vector<Component*> bar;
    void resized() override {
        auto r = getLocalBounds().reduced (8);
        if (! bar.empty()) {
            auto top = r.removeFromTop (40);
            const int w = top.getWidth() / int (bar.size());
            for (auto* c : bar) c->setBounds (top.removeFromLeft (w).reduced (4));
        }
        const int cw = r.getWidth() / jmax (1, int (items.size()));
        for (auto& it : items) {
            auto c = r.removeFromLeft (cw).withSizeKeepingCentre (cw, jmin (r.getHeight(), 200));
            it.first->setBounds (c.removeFromTop (24));
            it.second->setBounds (c.reduced (4));
        }
    }
};

class RvEditor : public AudioProcessorEditor {
public:
    RvEditor (RvProc& pr) : AudioProcessorEditor (pr), proc (pr) {
        const char* ids[] = { "tune","speed","vib","pres","air","deess","comp",
                              "warm","delay","rev","width","bpm","voice","track",
                              "vdrive","vout","vbass","vmid","vtreb","vopto","vrep","vwow",
                              "cdrive","clow","chigh","chfc","cwidth","ctrans","cglue",
                              "h3","h5","hlow","hoct","hup",
                              "rsize","tape","vcut",
                              "adapt","mlow","mhigh","mband","mmono","mloud","mout","dbl","chor","radio","gate" };
        const int pageOf[] = { 0,0,0, 1,1,1,1,1, 2,2,2,2, 3,3, 4,4,4,4,4,4,4,4, 5,5,5,5,5,5,5, 6,6,6,6,6,6,6,6,6, 2,4,3, 1, 7,7,7,7,7,7 };
        int index = 0;
        for (auto* id : ids) {
            auto* s = knobs.add (new Slider (Slider::RotaryHorizontalVerticalDrag, Slider::TextBoxBelow));
            auto* l = names.add (new Label ({}, proc.params.getParameter (id)->getName (20)));
            l->setJustificationType (Justification::centred);
            auto& page = pages[pageOf[index++]];
            page.addAndMakeVisible (s); page.addAndMakeVisible (l);
            page.items.push_back ({ l, s });
            links.add (new AudioProcessorValueTreeState::SliderAttachment (proc.params, id, *s));
        }
        for (auto* box : { &key, &scale, &style }) addAndMakeVisible (box);
        key.addItemList (proc.params.getParameter ("key")->getAllValueStrings(), 1);
        scale.addItemList (proc.params.getParameter ("scale")->getAllValueStrings(), 1);
        keyLink = std::make_unique<AudioProcessorValueTreeState::ComboBoxAttachment> (proc.params, "key", key);
        scaleLink = std::make_unique<AudioProcessorValueTreeState::ComboBoxAttachment> (proc.params, "scale", scale);
        for (int cat = 0; cat < 10; ++cat) {
            PopupMenu sub;
            for (int v = 0; v < 30; ++v) sub.addItem (cat * 30 + v + 1, presetName (cat * 30 + v));
            style.getRootMenu()->addSubMenu (presets()[cat].name, sub);
        }
        style.addItem ("My Sound", 301);
        style.setTextWhenNothingSelected ("Presets (300)");
        style.onChange = [this] { apply (style.getSelectedId() - 1); };
        for (auto* b : { &open, &play }) { pages[3].addAndMakeVisible (b); pages[3].bar.push_back (b); }
        const char* titles[] = { "Tune", "Tone", "Space", "Mix", "Valve", "Console", "Voice FX", "Master" };
        for (int t : { 0, 6, 1, 5, 4, 2, 7, 3 }) tabs.addTab (titles[t], Colour (0xff26201b), &pages[t], false);
        addAndMakeVisible (tabs);
        open.onClick = [this] {
            chooser = std::make_unique<FileChooser> ("Backing track", File(), "*.wav;*.mp3;*.aif;*.aiff");
            chooser->launchAsync (FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles,
                [this] (const FileChooser& fc) {
                    auto u = fc.getURLResult();
                    if (! u.isEmpty()) open.setButtonText (proc.load (u) ? "Track loaded" : "Could not load");
                });
        };
        play.onClick = [this] { bool on = ! proc.playing.load(); if (on) proc.rewind();
                                proc.playing = on; play.setButtonText (on ? "Stop" : "Play"); };
        play.setButtonText (proc.playing ? "Stop" : "Play");
        setResizable (true, true); setSize (900, 420);
    }

    struct Cat { const char* name; float v[26]; };
    static const Cat* presets() {
        // tune speed vib pres air deess comp warm delay rev width vdrive vbass vmid vtreb vopto vrep vwow h3 h5 hlow hoct dbl chor radio gate
        static const Cat c[10] = {
          { "Romantic",        { .5f,90,.2f, 1,2.5f,.5f,.55f,.3f,.14f,.28f,.8f,  .1f,1,0,0,.2f,.3f,0,   0,0,0,0, 0,0,0,0 } },
          { "Bright Pop",      { .7f,50,.1f, 3,3,.45f,.6f,.2f,.16f,.2f,.9f,      0,0,1,1,.1f,.3f,0,     0,0,0,0, .25f,0,0,.1f } },
          { "Retro Film",      { .3f,150,0, 1,-2,.25f,.35f,.6f,.1f,.22f,.4f,     .35f,1.5f,1,-2,.3f,.25f,.15f, 0,0,0,0, 0,0,0,0 } },
          { "Live Natural",    { .4f,120,0, 1.5f,1,.4f,.4f,.2f,.04f,.12f,.6f,    0,0,0,0,0,.2f,0,       0,0,0,0, 0,0,0,.25f } },
          { "Sufi Open",       { .35f,140,0, 2,1.5f,.4f,.45f,.35f,.22f,.35f,1,   .15f,0,1,0,.2f,.45f,0, 0,0,0,0, .15f,0,0,0 } },
          { "Ghazal Intimate", { .25f,180,0, .5f,1,.45f,.3f,.35f,.06f,.18f,.5f,  .2f,1,0,-1,.25f,.2f,0, 0,0,0,0, 0,0,0,.1f } },
          { "Duet Harmony",    { .8f,50,.3f, 1.5f,2,.45f,.5f,.25f,.1f,.25f,.9f,  0,0,0,0,.2f,.3f,0,     .6f,0,0,0, .15f,0,0,.1f } },
          { "Choir Stack",     { .85f,40,.4f, 1,2,.5f,.55f,.25f,.1f,.4f,1,       0,0,0,0,.2f,.3f,0,     .5f,.4f,.4f,.2f, .4f,.2f,0,.1f } },
          { "Lo-Fi Radio",     { .4f,100,0, 0,-3,.2f,.6f,.7f,.12f,.1f,.3f,       .5f,0,0,-3,.2f,.3f,.35f, 0,0,0,0, 0,0,.75f,0 } },
          { "Modern Tuned",    { 1,8,.8f, 2.5f,3.5f,.55f,.7f,.2f,.18f,.18f,.9f,  .1f,0,1,1,.3f,.3f,0,   0,0,0,0, .2f,.1f,0,.15f } } };
        return c;
    }
    static String presetName (int i) {
        const char* tone[] = { "Natural", "Warm", "Bright", "Tube", "Smooth", "Punchy" };
        const char* space[] = { "Dry", "Room", "Plate", "Hall", "Echo" };
        return String (presets()[i / 30].name) + " - " + tone[(i % 30) / 5] + " " + space[i % 5];
    }
    void apply (int i) {
        if (i < 0) return;
        auto set = [this] (const char* id, float value) {
            if (auto* q = proc.params.getParameter (id)) q->setValueNotifyingHost (q->convertTo0to1 (value)); };
        set ("rsize", .6f); set ("tape", 0);
        if (i == 300) { // starting point taken from measurements of the user's recordings
            const std::pair<const char*, float> mine[] = {
                {"tune",.25f},{"speed",160},{"vib",0},{"pres",.5f},{"air",-2},{"deess",.3f},{"comp",.35f},
                {"warm",.4f},{"delay",.04f},{"rev",.32f},{"rsize",.76f},{"width",.85f},{"tape",.35f},
                {"vdrive",.2f},{"vbass",1},{"vmid",0},{"vtreb",-1.5f},{"vopto",.2f},{"vwow",0},
                {"h3",0},{"h5",0},{"hlow",0},{"hoct",0},{"hup",0},{"dbl",0},{"chor",0},{"radio",0},{"gate",0} };
            for (auto& m : mine) set (m.first, m.second);
            return;
        }
        const char* ids[] = { "tune","speed","vib","pres","air","deess","comp","warm","delay","rev","width",
            "vdrive","vbass","vmid","vtreb","vopto","vrep","vwow","h3","h5","hlow","hoct","dbl","chor","radio","gate" };
        float v[26]; std::copy (presets()[i / 30].v, presets()[i / 30].v + 26, v);
        const int tone = (i % 30) / 5, space = i % 5;
        if (tone == 1) { v[7] += .15f; v[4] -= 1.5f; }
        if (tone == 2) { v[3] += 1.5f; v[4] += 2; }
        if (tone == 3) { v[11] += .25f; v[7] += .1f; }
        if (tone == 4) { v[5] += .2f; v[14] -= 2; v[15] += .2f; }
        if (tone == 5) { v[6] += .2f; v[13] += 1.5f; }
        const float rv[] = { .3f, .7f, 1, 1.5f, .8f }, dv[] = { .2f, .5f, 1, 1, 2 };
        v[9] = v[9] * rv[space] + (space == 3 ? .05f : 0);
        v[8] = v[8] * dv[space] + (space == 4 ? .08f : 0);
        if (auto* up = proc.params.getParameter ("hup")) up->setValueNotifyingHost (0);
        for (int k = 0; k < 26; ++k)
            if (auto* q = proc.params.getParameter (ids[k]))
                q->setValueNotifyingHost (q->convertTo0to1 (q->getNormalisableRange().snapToLegalValue (v[k])));
    }

    void paint (Graphics& g) override {
        g.fillAll (Colour (0xff1b1714));
        g.setColour (Colour (0xffe0a458)); g.setFont (24.0f);
        g.drawText ("Rvstudios", 12, 6, 200, 32, Justification::left);
    }
    void resized() override {
        auto r = getLocalBounds().reduced (8); auto top = r.removeFromTop (36);
        top.removeFromLeft (140);
        const int w = top.getWidth() / 3;
        for (Component* c : std::initializer_list<Component*> { &style, &key, &scale })
            c->setBounds (top.removeFromLeft (w).reduced (3));
        tabs.setBounds (r);
    }

private:
    RvProc& proc;
    OwnedArray<Slider> knobs; OwnedArray<Label> names;
    OwnedArray<AudioProcessorValueTreeState::SliderAttachment> links;
    ComboBox key, scale, style; TextButton open { "Load track" }, play { "Play" };
    Page pages[8]; TabbedComponent tabs { TabbedButtonBar::TabsAtTop };
    std::unique_ptr<AudioProcessorValueTreeState::ComboBoxAttachment> keyLink, scaleLink;
    std::unique_ptr<FileChooser> chooser;
};

AudioProcessorEditor* RvProc::createEditor() { return new RvEditor (*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new RvProc(); }
