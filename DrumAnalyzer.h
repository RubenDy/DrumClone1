#pragma once
// DrumAnalyzer: pure C++ (no JUCE). Finds drum hits in a song, classifies them
// (kick / snare / tom / hi-hat / open hat / cymbal), ranks them by "cleanliness",
// keeps several DISTINCT variants per class, and cleans them (zero-phase filtering,
// consensus-median of repeated hits, tail trimming, fades).
#include <vector>
#include <array>
#include <cmath>
#include <algorithm>
#include <functional>
#include <atomic>
#include <numeric>
#include <cstdint>

namespace dc {

enum Category { Kick = 0, Snare, Tom, HatClosed, HatOpen, Cymbal, NumCategories };
inline const char* categoryName (int c)
{
    static const char* n[] = { "Kick", "Snare", "Tom", "Hi-Hat", "Open Hat", "Cymbal" };
    return n[c];
}

struct Sample
{
    int category = 0; float score = 0.f; double timeSec = 0.0; double sampleRate = 44100.0; int merged = 1;
    std::vector<std::vector<float>> ch;
    int length() const { return ch.empty() ? 0 : (int) ch[0].size(); }
};
struct Marker { double timeSec; int category; };
struct Options { int maxPerCategory = 8; float sensitivity = 0.5f; bool clean = true; bool consensus = true; };
struct Result { std::vector<Sample> samples; std::vector<Marker> markers; };

namespace detail {
constexpr double kPi = 3.14159265358979323846;

struct FFT
{
    int n; std::vector<float> cs, sn; std::vector<int> rev;
    explicit FFT (int size) : n (size), cs ((size_t) size / 2), sn ((size_t) size / 2), rev ((size_t) size)
    {
        int lg = 0; while ((1 << lg) < n) ++lg;
        for (int i = 0; i < n; ++i) { int r = 0; for (int b = 0; b < lg; ++b) if (i & (1 << b)) r |= 1 << (lg - 1 - b); rev[(size_t) i] = r; }
        for (int i = 0; i < n / 2; ++i) { cs[(size_t) i] = (float) std::cos (2 * kPi * i / n); sn[(size_t) i] = (float) -std::sin (2 * kPi * i / n); }
    }
    void run (float* re, float* im) const
    {
        for (int i = 0; i < n; ++i) { int j = rev[(size_t) i]; if (i < j) { std::swap (re[i], re[j]); std::swap (im[i], im[j]); } }
        for (int len = 2; len <= n; len <<= 1)
        {
            const int half = len / 2, step = n / len;
            for (int i = 0; i < n; i += len)
                for (int j = 0; j < half; ++j)
                {
                    const float wr = cs[(size_t) (j * step)], wi = sn[(size_t) (j * step)];
                    const int a = i + j, b = a + half;
                    const float vr = re[b] * wr - im[b] * wi, vi = re[b] * wi + im[b] * wr;
                    re[b] = re[a] - vr; im[b] = im[a] - vi; re[a] += vr; im[a] += vi;
                }
        }
    }
};

struct Biquad
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    static Biquad make (bool hp, double fs, double f, double q = 0.70710678)
    {
        const double w = 2 * kPi * f / fs, c = std::cos (w), s = std::sin (w), al = s / (2 * q), a0 = 1 + al;
        Biquad b;
        if (hp) { b.b0 = (1 + c) / 2 / a0; b.b1 = -(1 + c) / a0; b.b2 = (1 + c) / 2 / a0; }
        else    { b.b0 = (1 - c) / 2 / a0; b.b1 = (1 - c) / a0;  b.b2 = (1 - c) / 2 / a0; }
        b.a1 = -2 * c / a0; b.a2 = (1 - al) / a0; return b;
    }
    void run (std::vector<float>& x) const
    {
        double z1 = 0, z2 = 0;
        for (auto& v : x) { const double in = v, out = b0 * in + z1; z1 = b1 * in - a1 * out + z2; z2 = b2 * in - a2 * out; v = (float) out; }
    }
    void zeroPhase (std::vector<float>& x) const { run (x); std::reverse (x.begin(), x.end()); run (x); std::reverse (x.begin(), x.end()); }
};
} // namespace detail

class Analyzer
{
public:
    using Audio = std::vector<std::vector<float>>;

    Result run (const Audio& audio, double sampleRate, const Options& opt,
                const std::function<void (float)>& progress = {}, const std::atomic<bool>* cancel = nullptr)
    {
        Result res; sr = sampleRate; src = &audio; o = opt;
        if (audio.empty() || audio[0].size() < 16384) return res;
        const int len = (int) audio[0].size();
        mono.assign ((size_t) len, 0.f);
        for (auto& c : audio) for (int i = 0; i < len; ++i) mono[(size_t) i] += c[(size_t) i] / (float) audio.size();
        auto report = [&] (float p) { if (progress) progress (p); };
        auto cancelled = [&] { return cancel != nullptr && cancel->load(); };

        // ---------------- 1. multi-band spectral-flux onset detection ----------------
        const int N = 1024, hop = 256, nyq = N / 2, nF = (len - N) / hop + 1;
        detail::FFT fft (N);
        std::vector<float> win ((size_t) N);
        for (int i = 0; i < N; ++i) win[(size_t) i] = 0.5f - 0.5f * (float) std::cos (2 * detail::kPi * i / N);
        auto bin = [&] (double f) { return std::clamp ((int) std::lround (f * N / sr), 1, nyq - 1); };
        const int edges[4] = { bin (30), bin (200), bin (2500), std::max (bin (std::min (16000.0, sr * 0.45)), bin (2500) + 2) };
        std::array<std::vector<float>, 3> flux;
        for (auto& f : flux) f.assign ((size_t) nF, 0.f);
        std::vector<float> re ((size_t) N), im ((size_t) N), prev ((size_t) nyq, 0.f);
        for (int t = 0; t < nF; ++t)
        {
            for (int i = 0; i < N; ++i) { re[(size_t) i] = mono[(size_t) (t * hop + i)] * win[(size_t) i]; im[(size_t) i] = 0.f; }
            fft.run (re.data(), im.data());
            for (int b = 0; b < 3; ++b)
            {
                float acc = 0.f;
                for (int k = edges[b]; k < edges[b + 1]; ++k)
                {
                    const float m = std::sqrt (re[(size_t) k] * re[(size_t) k] + im[(size_t) k] * im[(size_t) k]) / (N * 0.25f);
                    const float L = std::log1p (1000.f * m);
                    if (t > 0) acc += std::max (0.f, L - prev[(size_t) k]);
                    prev[(size_t) k] = L;
                }
                flux[(size_t) b][(size_t) t] = acc / (float) (edges[b + 1] - edges[b]);
            }
            if ((t & 1023) == 0) { report (0.6f * (float) t / (float) nF); if (cancelled()) return res; }
        }
        const int W = std::max (4, (int) std::lround (0.12 * sr / hop)), minGap = std::max (2, (int) std::lround (0.04 * sr / hop));
        std::vector<int> frames;
        for (auto& f : flux) { auto p = pickPeaks (f, o.sensitivity, W, minGap); frames.insert (frames.end(), p.begin(), p.end()); }
        std::sort (frames.begin(), frames.end());

        std::vector<Event> ev;
        for (size_t i = 0; i < frames.size();)
        {
            size_t j = i; while (j + 1 < frames.size() && frames[j + 1] - frames[i] <= 3) ++j;
            Event e; e.frame = frames[i];
            const int a = e.frame * hop + N / 8, b = e.frame * hop + N - N / 8;
            e.start = std::max (0, refineOnset (a, b) - (int) (0.001 * sr));
            ev.push_back (e); i = j + 1;
        }
        std::sort (ev.begin(), ev.end(), [] (const Event& x, const Event& y) { return x.start < y.start; });
        for (size_t i = 1; i < ev.size(); ++i) if (ev[i].start - ev[i - 1].start < (int) (0.012 * sr)) ev[i].dead = true;
        ev.erase (std::remove_if (ev.begin(), ev.end(), [] (const Event& e) { return e.dead; }), ev.end());
        report (0.62f);

        // ---------------- 2. features + classification ----------------
        detail::FFT fftBig (4096);
        std::vector<float> bre (4096), bim (4096);
        float maxDb = -200.f;
        for (size_t i = 0; i < ev.size(); ++i)
        {
            Event& e = ev[i];
            const int nextStart = i + 1 < ev.size() ? ev[i + 1].start : len;
            e.limit = nextStart - e.start - (int) (0.002 * sr);
            const int winLen = std::min (e.limit, (int) (3.0 * sr));
            if (winLen < (int) (0.03 * sr)) { e.cat = -1; continue; }
            analyseEvent (e, winLen, fftBig, bre, bim);
            if (e.cat >= 0) maxDb = std::max (maxDb, e.peakDb);
            if ((i & 63) == 0) { report (0.62f + 0.2f * (float) i / (float) ev.size()); if (cancelled()) return res; }
        }
        for (auto& e : ev)
            if (e.cat >= 0 && e.peakDb < maxDb - 45.f) e.cat = -1;      // ghost notes / noise
        for (auto& e : ev)
            if (e.cat >= 0)
            {
                const float loud = std::clamp (1.f + (e.peakDb - maxDb) / 30.f, 0.5f, 1.f);
                e.score *= loud;
                res.markers.push_back ({ e.start / sr, e.cat });
            }

        // ---------------- 3. variants per category (+ consensus) ----------------
        for (int c = 0; c < NumCategories; ++c)
        {
            std::vector<const Event*> list;
            for (auto& e : ev) if (e.cat == c) list.push_back (&e);
            std::sort (list.begin(), list.end(), [] (const Event* a, const Event* b) { return a->score > b->score; });
            std::vector<const Event*> reps; std::vector<std::vector<const Event*>> members;
            for (auto* e : list)
            {
                if (! list.empty() && e->score < 0.25f * list[0]->score) break;          // skip junk variants (bleed-dominated)
                bool joined = false;
                for (size_t r = 0; r < reps.size(); ++r)
                    if (similarity (*e, *reps[r]) >= 0.97f) { members[r].push_back (e); joined = true; break; }
                if (! joined && (int) reps.size() < o.maxPerCategory) { reps.push_back (e); members.emplace_back(); }
            }
            for (size_t r = 0; r < reps.size(); ++r)
            {
                Sample s; s.category = c; s.score = reps[r]->score; s.sampleRate = sr; s.timeSec = reps[r]->start / sr;
                s.merged = 1 + (int) members[r].size();
                s.ch = (o.consensus && members[r].size() >= 2) ? consensusOf (*reps[r], members[r]) : extract (reps[r]->start, reps[r]->len, 0, 1.f);
                finalise (s);
                res.samples.push_back (std::move (s));
            }
            report (0.82f + 0.18f * (float) (c + 1) / (float) NumCategories);
            if (cancelled()) return res;
        }
        return res;
    }

private:
    static constexpr int kSig = 40;
    struct Event
    {
        int frame = 0, start = 0, limit = 0, len = 0, cat = -1; float score = 0.f, peakDb = -200.f; bool dead = false;
        std::array<float, kSig> sig {};
    };
    double sr = 44100.0; const Audio* src = nullptr; Options o; std::vector<float> mono;

    static std::vector<int> pickPeaks (const std::vector<float>& f, float sens, int W, int minGap)
    {
        const int n = (int) f.size(); std::vector<double> ps ((size_t) n + 1, 0.0);
        for (int i = 0; i < n; ++i) ps[(size_t) i + 1] = ps[(size_t) i] + f[(size_t) i];
        const double mean = ps[(size_t) n] / n; double var = 0; for (float v : f) var += (v - mean) * (v - mean);
        const double sd = std::sqrt (var / n), k = 1.4 - 1.0 * sens;
        std::vector<int> out;
        for (int t = 2; t < n - 2; ++t)
        {
            const int a = std::max (0, t - W), b = std::min (n, t + W + 1);
            const double thr = (ps[(size_t) b] - ps[(size_t) a]) / (b - a) + k * sd;
            if (f[(size_t) t] <= thr) continue;
            bool isMax = true; for (int j = t - 2; j <= t + 2; ++j) if (f[(size_t) j] > f[(size_t) t]) { isMax = false; break; }
            if (! isMax) continue;
            if (! out.empty() && t - out.back() < minGap) { if (f[(size_t) t] > f[(size_t) out.back()]) out.back() = t; continue; }
            out.push_back (t);
        }
        return out;
    }

    int refineOnset (int a, int b) const
    {
        const int len = (int) mono.size(); a = std::clamp (a, 0, len - 2); b = std::clamp (b, a + 2, len);
        const int w = std::max (8, (int) (sr / 1400)), n = b - a;
        std::vector<float> e ((size_t) n); double run = 0;
        for (int i = 0; i < n; ++i)
        {
            run += std::abs (mono[(size_t) (a + i)]);
            if (i >= w) run -= std::abs (mono[(size_t) (a + i - w)]);
            e[(size_t) i] = (float) (run / w);
        }
        const float mx = *std::max_element (e.begin(), e.end());
        std::vector<float> head (e.begin(), e.begin() + std::min (n, w * 2)); std::sort (head.begin(), head.end());
        const float base = std::min (head[head.size() / 2], mx * 0.9f);       // floor = what was already playing at the start of the search range
        int i = 0; while (i < n - 1 && e[(size_t) i] < base + 0.25f * (mx - base)) ++i;   // relative to the local floor (bleed-proof)
        for (int back = 0; i > 0 && back < (int) (0.003 * sr) && e[(size_t) (i - 1)] < e[(size_t) i] && e[(size_t) (i - 1)] > base + 0.08f * (mx - base); ++back) --i;
        return a + i - w / 2;
    }

    void analyseEvent (Event& e, int winLen, const detail::FFT& fft, std::vector<float>& re, std::vector<float>& im) const
    {
        const float* x = mono.data() + e.start;
        const int blk = std::max (8, (int) (0.005 * sr)), nb = winLen / blk;
        if (nb < 6) return;
        std::vector<float> db ((size_t) nb);
        float peak = -200.f, t30 = 5000.f; int last = 0;
        // 5 ms RMS envelope in dB, peak and -30 dB decay time (linear fit of the dB envelope)
        auto envelope = [&] (const float* sig)
        {
            for (int b = 0; b < nb; ++b)
            {
                double s2 = 0; for (int i = 0; i < blk; ++i) s2 += (double) sig[b * blk + i] * sig[b * blk + i];
                db[(size_t) b] = 10.f * std::log10 ((float) (s2 / blk) + 1e-12f);
            }
            const int pk = (int) (std::max_element (db.begin(), db.begin() + std::min (nb, 14)) - db.begin());
            peak = db[(size_t) pk]; last = pk; t30 = 5000.f;
            double sx = 0, sy = 0, sxx = 0, sxy = 0; int np = 0;
            for (int b = pk + 1; b < nb; ++b)
            {
                if (db[(size_t) b] < peak - 50.f) break;
                sx += b; sy += db[(size_t) b]; sxx += (double) b * b; sxy += b * db[(size_t) b]; ++np; last = b;
            }
            if (np >= 4) { const double slope = (np * sxy - sx * sy) / (np * sxx - sx * sx + 1e-9); if (slope < -1e-3) t30 = (float) (30.0 / -slope * 5.0); }
            else if (last < nb - 1 || np < 1) t30 = 40.f;
        };
        envelope (x);
        if (peak < -70.f) return;
        // spectrum of the first ~93 ms
        const int nf = std::min (winLen, 4096);
        for (int i = 0; i < 4096; ++i)
        {
            const float w = i < nf ? 0.5f - 0.5f * (float) std::cos (2 * detail::kPi * i / nf) : 0.f;
            re[(size_t) i] = i < nf ? x[i] * w : 0.f; im[(size_t) i] = 0.f;
        }
        fft.run (re.data(), im.data());
        const double df = sr / 4096.0; std::vector<double> P (2049), Pbg (2049, 0.0);
        for (int k = 0; k <= 2048; ++k) P[(size_t) k] = (double) re[(size_t) k] * re[(size_t) k] + (double) im[(size_t) k] * im[(size_t) k];
        // background (sustained bass / pads / noise floor) = spectrum of the audio just BEFORE the hit; subtract it
        const int bgEnd = e.start - (int) (0.001 * sr), bgStart = bgEnd - nf;
        if (bgStart >= 0)
        {
            for (int i = 0; i < 4096; ++i)
            {
                const float w = i < nf ? 0.5f - 0.5f * (float) std::cos (2 * detail::kPi * i / nf) : 0.f;
                re[(size_t) i] = i < nf ? mono[(size_t) (bgStart + i)] * w : 0.f; im[(size_t) i] = 0.f;
            }
            fft.run (re.data(), im.data());
            for (int k = 0; k <= 2048; ++k) Pbg[(size_t) k] = (double) re[(size_t) k] * re[(size_t) k] + (double) im[(size_t) k] * im[(size_t) k];
            // smooth background over +-3 bins so slightly drifting tones are still covered
            std::vector<double> sm (2049, 0.0);
            for (int k = 0; k <= 2048; ++k) { double m = 0; for (int j = std::max (0, k - 3); j <= std::min (2048, k + 3); ++j) m = std::max (m, Pbg[(size_t) j]); sm[(size_t) k] = m; }
            for (int k = 0; k <= 2048; ++k) P[(size_t) k] = std::max (P[(size_t) k] - 1.0 * sm[(size_t) k], 0.02 * P[(size_t) k]);
        }
        auto band = [&] (double f0, double f1) { double s = 0; for (int k = std::max (1, (int) (f0 / df)); k <= std::min (2048, (int) (f1 / df)); ++k) s += P[(size_t) k]; return s; };
        const double tot = band (20, 20000) + 1e-20;
        if (tot < 1e-9) return;
        const float fLow = (float) (band (20, 200) / tot), fBody = (float) (band (120, 600) / tot);
        double cs = 0, cw = 0; for (int k = 1; k <= 2048; ++k) { cs += k * df * P[(size_t) k]; cw += P[(size_t) k]; }
        const float centroid = (float) (cs / (cw + 1e-20));
        int pkBin = (int) (30 / df); for (int k = (int) (30 / df); k <= (int) (400 / df); ++k) if (P[(size_t) k] > P[(size_t) pkBin]) pkBin = k;
        const float lowPeak = (float) (pkBin * df);
        double lg = 0, ar = 0; int nbnd = 0;                              // spectral flatness 300 Hz - 12 kHz
        for (double f = 300; f < 12000; f *= 1.26) { const double p = band (f, f * 1.26) / std::max (1.0, f * 0.26 / df) + 1e-20; lg += std::log (p); ar += p; ++nbnd; }
        const float flat = (float) (std::exp (lg / nbnd) / (ar / nbnd));

        if (centroid > 4000.f && fBody < 0.12f && fLow < 0.1f)         // hat/cymbal-like: ignore bass & pads in the decay measurement
        {
            std::vector<float> h (x, x + nb * blk);
            detail::Biquad::make (true, sr, 3500).run (h); detail::Biquad::make (true, sr, 3500).run (h);
            envelope (h.data());
        }
        e.peakDb = peak;

        // classification (heuristic rules)
        int cat;
        if (centroid > 4000.f && fBody < 0.12f && fLow < 0.1f) cat = t30 <= 110.f ? HatClosed : (t30 <= 450.f ? HatOpen : Cymbal);
        else if (fLow >= 0.5f) cat = (lowPeak > 105.f && t30 > 150.f) ? Tom : Kick;
        else if (flat < 0.06f && lowPeak >= 90.f && lowPeak <= 420.f && fLow + fBody > 0.5f && t30 > 120.f) cat = Tom;
        else cat = Snare;
        e.cat = cat;

        // spectral signature for similarity
        for (int b = 0; b < kSig; ++b)
        {
            const double f0 = 30.0 * std::pow (16000.0 / 30.0, (double) b / kSig), f1 = 30.0 * std::pow (16000.0 / 30.0, (double) (b + 1) / kSig);
            const int k0 = std::clamp ((int) (f0 / df), 1, 2047), k1 = std::clamp (std::max (k0 + 1, (int) std::ceil (f1 / df)), k0 + 1, 2048);
            double s = 0; for (int k = k0; k < k1; ++k) s += P[(size_t) k];
            e.sig[(size_t) b] = (float) std::log10 (s / (k1 - k0) + 1e-10);
        }
        float mean = 0; for (float v : e.sig) mean += v / kSig;
        float nrm = 0; for (auto& v : e.sig) { v -= mean; nrm += v * v; }
        nrm = std::sqrt (nrm) + 1e-9f; for (auto& v : e.sig) v /= nrm;

        // natural length, then cleanliness score
        static const double cap[] = { 0.7, 0.6, 1.0, 0.3, 1.0, 3.0 };
        const int natLen = std::min ((int) (cap[cat] * sr), (last + 1) * blk + (int) (0.015 * sr));
        e.len = std::clamp (std::min (natLen, e.limit), blk * 4, std::max (blk * 4, e.limit));
        const bool truncated = e.limit < natLen; const float tailDb = db[(size_t) std::min (nb - 1, e.len / blk)] - peak;
        const float isoNext = truncated ? std::clamp ((-tailDb - 10.f) / 30.f, 0.f, 1.f) : 1.f;
        double pre = 0; const int p0 = std::max (0, e.start - (int) (0.014 * sr)), p1 = e.start; 
        for (int i = p0; i < p1; ++i) pre += (double) mono[(size_t) i] * mono[(size_t) i];
        const float preRms = p1 > p0 ? (float) std::sqrt (pre / (p1 - p0)) : 0.f, pkRms = std::pow (10.f, peak / 20.f);
        const float preQ = 1.f - std::clamp (preRms / pkRms * 4.f, 0.f, 1.f);
        float purity = 1.f;
        switch (cat)
        {
            case Kick:  purity = 1.f - std::clamp ((float) (band (3000, 20000) / tot) * 3.f, 0.f, 1.f); break;
            case Snare: purity = 1.f - std::clamp ((float) (band (20, 70) / tot) * 4.f, 0.f, 1.f); break;
            case Tom:   purity = 1.f - std::clamp ((float) (band (4000, 20000) / tot) * 3.f, 0.f, 1.f); break;
            default:    purity = 1.f - std::clamp ((float) (band (20, 1500) / tot) * 3.f, 0.f, 1.f); break;
        }
        e.score = isoNext * preQ * purity;
    }

    static float similarity (const Event& a, const Event& b)
    {
        float d = 0; for (int i = 0; i < kSig; ++i) d += a.sig[(size_t) i] * b.sig[(size_t) i]; return d;
    }

    Audio extract (int start, int len, int lag, float gain) const
    {
        Audio out (src->size(), std::vector<float> ((size_t) len, 0.f));
        const int total = (int) (*src)[0].size();
        for (size_t c = 0; c < src->size(); ++c)
            for (int i = 0; i < len; ++i) { const int p = start + lag + i; if (p >= 0 && p < total) out[c][(size_t) i] = (*src)[c][(size_t) p] * gain; }
        return out;
    }

    // Aligns repeated hits of the same sound and takes the per-sample MEDIAN: bleed from other
    // instruments is uncorrelated between repeats, so it is removed while the drum sound stays.
    Audio consensusOf (const Event& R, const std::vector<const Event*>& members) const
    {
        Audio base = extract (R.start, R.len, 0, 1.f);
        const int total = (int) mono.size(), Lref = std::min (R.len, std::max (256, (int) (0.03 * sr))), maxLag = (int) (0.0015 * sr);
        double rr = 0; for (int i = 0; i < Lref; ++i) rr += (double) mono[(size_t) (R.start + i)] * mono[(size_t) (R.start + i)];
        struct M { int start, lag, len; float g; }; std::vector<M> ms;
        for (size_t mi = 0; mi < members.size() && ms.size() < 12; ++mi)
        {
            const Event& m = *members[mi]; double bestN = -1, bestRm = 0, bestMm = 1; int bestLag = 0;
            for (int lag = -maxLag; lag <= maxLag; ++lag)
            {
                double rm = 0, mm = 0;
                for (int i = 0; i < Lref; ++i)
                {
                    const int p = m.start + lag + i; if (p < 0 || p >= total) continue;
                    rm += (double) mono[(size_t) (R.start + i)] * mono[(size_t) p]; mm += (double) mono[(size_t) p] * mono[(size_t) p];
                }
                const double ncc = rm / std::sqrt (rr * mm + 1e-12);
                if (ncc > bestN) { bestN = ncc; bestLag = lag; bestRm = rm; bestMm = mm; }
            }
            const float g = (float) (bestRm / (bestMm + 1e-12));
            if (bestN > 0.85 && g > 0.4f && g < 2.5f) ms.push_back ({ m.start, bestLag, m.len, g });
        }
        if (ms.size() < 2) return base;
        std::vector<int> lens { R.len }; for (auto& m : ms) lens.push_back (m.len);
        std::sort (lens.begin(), lens.end(), std::greater<int>());
        const int Lc = std::min (R.len, lens[2]), xf = std::max (1, std::min (Lc / 4, (int) (0.01 * sr)));
        std::vector<float> vals;
        for (size_t c = 0; c < base.size(); ++c)
            for (int n = 0; n < Lc; ++n)
            {
                vals.assign (1, base[c][(size_t) n]);
                for (auto& m : ms) { const int p = m.start + m.lag + n; if (n < m.len && p >= 0 && p < total) vals.push_back ((*src)[c][(size_t) p] * m.g); }
                std::nth_element (vals.begin(), vals.begin() + vals.size() / 2, vals.end());
                const float med = vals[vals.size() / 2], w = n < Lc - xf ? 1.f : (float) (Lc - n) / (float) xf;
                base[c][(size_t) n] = w * med + (1.f - w) * base[c][(size_t) n];
            }
        return base;
    }

    void finalise (Sample& s) const
    {
        using detail::Biquad;
        const int cat = s.category;
        if (o.clean)
            for (auto& ch : s.ch)
            {
                switch (cat)
                {
                    case Kick:      Biquad::make (true, sr, 25).zeroPhase (ch);  Biquad::make (false, sr, 8000).zeroPhase (ch); break;
                    case Snare:     Biquad::make (true, sr, 85).zeroPhase (ch);  break;
                    case Tom:       Biquad::make (true, sr, 40).zeroPhase (ch);  Biquad::make (false, sr, 6000).zeroPhase (ch); break;
                    case HatClosed: Biquad::make (true, sr, 3500).zeroPhase (ch); break;
                    case HatOpen:   Biquad::make (true, sr, 3000).zeroPhase (ch); break;
                    default:        Biquad::make (true, sr, 2000).zeroPhase (ch); break;
                }
            }
        int len = s.length();
        const int blk = std::max (8, (int) (0.0025 * sr)), nb = len / blk;
        if (o.clean && nb > 2)
        {
            std::vector<double> r ((size_t) nb, 0.0); double pk = 0;
            for (int b = 0; b < nb; ++b) { for (auto& ch : s.ch) for (int i = 0; i < blk; ++i) r[(size_t) b] += (double) ch[(size_t) (b * blk + i)] * ch[(size_t) (b * blk + i)]; pk = std::max (pk, r[(size_t) b]); }
            int lastB = 0; for (int b = 0; b < nb; ++b) if (r[(size_t) b] > pk * 3.2e-6) lastB = b;     // -55 dB
            len = std::min (len, (lastB + 1) * blk + (int) (0.004 * sr));
        }
        for (auto& ch : s.ch) ch.resize ((size_t) len);
        const int fo = std::min ((int) (0.008 * sr), len / 4), fi = std::min ((int) (0.0005 * sr), len / 8);
        float peak = 1e-9f;
        for (auto& ch : s.ch)
        {
            for (int i = 0; i < fi; ++i) ch[(size_t) i] *= (float) i / (float) fi;
            for (int i = 0; i < fo; ++i) ch[(size_t) (len - 1 - i)] *= 0.5f - 0.5f * (float) std::cos (detail::kPi * i / fo);
            for (float v : ch) peak = std::max (peak, std::abs (v));
        }
        const float g = 0.89f / peak; for (auto& ch : s.ch) for (auto& v : ch) v *= g;
    }
};

} // namespace dc
