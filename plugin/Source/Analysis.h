// Measurement engine for Phase 4. Plain C++ with no JUCE dependency, so
// tests/analysis_check.cpp can check it against known signals.
//
// Every instance cuts its audio into 100 ms frames on the host timeline (frame k covers host
// samples [k * frameLength, (k + 1) * frameLength)), so frames from different tracks line up.
// For each frame it keeps K-weighted energy per channel (ITU-R BS.1770 / EBU R128), sample and
// true peak (4x oversampled), energy in 24 critical bands, and stereo correlation. Everything
// else (loudness, loudness range, tonal balance, masking between tracks, each track's share of
// the mix, and what changed between passes) is worked out from frames.
//
// The FrameAnalyzer runs on the shared analysis thread, never on the audio thread.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <cstdio>
#include <string>
#include <type_traits>
#include <vector>

namespace qualia::analysis
{

constexpr int analysisVersion = 2;   // 2: bands from an FFT per frame (sharp edges) instead of wide band-pass filters
constexpr int numBands = 24;

// Critical-band (Bark) centres and widths in Hz.
constexpr double bandCentre[numBands] = { 50, 150, 250, 350, 450, 570, 700, 840, 1000, 1170, 1370, 1600,
                                          1850, 2150, 2500, 2900, 3400, 4000, 4800, 5800, 7000, 8500, 10500, 13500 };
constexpr double bandWidth[numBands] = { 100, 100, 100, 100, 110, 120, 140, 150, 160, 190, 210, 240,
                                         280, 320, 380, 450, 550, 700, 900, 1100, 1300, 1800, 2500, 3500 };

// Band edges in Hz (Bark scale): band b covers [bandEdge[b], bandEdge[b + 1]).
constexpr double bandEdge[numBands + 1] = { 0, 100, 200, 300, 400, 510, 630, 770, 920, 1080, 1270, 1480, 1720,
                                            2000, 2320, 2700, 3150, 3700, 4400, 5300, 6400, 7700, 9500, 12000, 15500 };

inline double powerDb (double p) { return p > 1e-20 ? 10.0 * std::log10 (p) : -200.0; }

//==============================================================================
struct Biquad
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    inline double process (double x) noexcept
    {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

// BS.1770 K-weighting: a high shelf then a high-pass, designed for any sample rate.
inline void kWeighting (double fs, Biquad& shelf, Biquad& highPass)
{
    {
        const double G = 3.999843853973347, f0 = 1681.974450955533, Q = 0.7071752369554196;
        const double K = std::tan (M_PI * f0 / fs), Vh = std::pow (10.0, G / 20.0), Vb = std::pow (Vh, 0.4996667741545416);
        const double a0 = 1.0 + K / Q + K * K;
        shelf = { (Vh + Vb * K / Q + K * K) / a0, 2.0 * (K * K - Vh) / a0, (Vh - Vb * K / Q + K * K) / a0,
                  2.0 * (K * K - 1.0) / a0, (1.0 - K / Q + K * K) / a0 };
    }
    {
        const double f0 = 38.13547087602444, Q = 0.5003270373238773;
        const double K = std::tan (M_PI * f0 / fs), a0 = 1.0 + K / Q + K * K;
        highPass = { 1.0, -2.0, 1.0, 2.0 * (K * K - 1.0) / a0, (1.0 - K / Q + K * K) / a0 };
    }
}

inline Biquad bandPass (double fc, double q, double fs)
{
    fc = std::min (fc, fs * 0.45);
    const double w = 2.0 * M_PI * fc / fs, alpha = std::sin (w) / (2.0 * q), a0 = 1.0 + alpha;
    return { alpha / a0, 0.0, -alpha / a0, -2.0 * std::cos (w) / a0, (1.0 - alpha) / a0 };
}

//==============================================================================
// In-place radix-2 complex FFT; size a power of two, tables built once in prepare().
class Fft
{
public:
    void prepare (int size)
    {
        n = size;
        cosT.resize ((size_t) n / 2); sinT.resize ((size_t) n / 2); rev.resize ((size_t) n);
        for (int i = 0; i < n / 2; ++i) { cosT[(size_t) i] = std::cos (2.0 * M_PI * i / n); sinT[(size_t) i] = -std::sin (2.0 * M_PI * i / n); }
        int bits = 0; while ((1 << bits) < n) ++bits;
        for (int i = 0; i < n; ++i) { int r = 0; for (int b = 0; b < bits; ++b) if (i & (1 << b)) r |= 1 << (bits - 1 - b); rev[(size_t) i] = r; }
    }
    int size() const { return n; }

    void run (double* re, double* im) const
    {
        for (int i = 0; i < n; ++i)
            if (i < rev[(size_t) i]) { std::swap (re[i], re[rev[(size_t) i]]); std::swap (im[i], im[rev[(size_t) i]]); }
        for (int len = 2; len <= n; len <<= 1)
        {
            const int half = len / 2, step = n / len;
            for (int i = 0; i < n; i += len)
                for (int j = 0; j < half; ++j)
                {
                    const double c = cosT[(size_t) (j * step)], s = sinT[(size_t) (j * step)];
                    const int a = i + j, b = a + half;
                    const double tr = re[b] * c - im[b] * s, ti = re[b] * s + im[b] * c;
                    re[b] = re[a] - tr; im[b] = im[a] - ti;
                    re[a] += tr; im[a] += ti;
                }
        }
    }

private:
    int n = 0;
    std::vector<double> cosT, sinT;
    std::vector<int> rev;
};

//==============================================================================
// 4x oversampling interpolator for true peak: windowed-sinc polyphase FIR, 12 taps per phase.
class TruePeak
{
public:
    void prepare()
    {
        for (int p = 0; p < 4; ++p)
            for (int k = 0; k < taps; ++k)
            {
                const double t = (double) (k - taps / 2 + 1) - p / 4.0;   // distance from the output point
                const double x = M_PI * t;
                const double sinc = std::fabs (t) < 1e-12 ? 1.0 : std::sin (x) / x;
                const double n = (k + 1.0 - p / 4.0) / taps;               // Hann window over the span
                const double win = 0.5 - 0.5 * std::cos (2.0 * M_PI * std::clamp (n, 0.0, 1.0));
                coeff[p][k] = sinc * win;
            }
        for (int p = 0; p < 4; ++p)   // unity gain at DC for every phase
        {
            double s = 0;
            for (int k = 0; k < taps; ++k) s += coeff[p][k];
            for (int k = 0; k < taps; ++k) coeff[p][k] /= s;
        }
        history.fill (0.0);
        pos = 0;
    }

    // Returns the largest absolute interpolated value around the newest sample.
    inline double push (double x) noexcept
    {
        history[(size_t) pos] = x;
        pos = (pos + 1) % taps;
        double best = 0;
        for (int p = 0; p < 4; ++p)
        {
            double y = 0;
            for (int k = 0; k < taps; ++k)
                y += coeff[p][k] * history[(size_t) ((pos + k) % taps)];
            best = std::max (best, std::fabs (y));
        }
        return best;
    }

private:
    static constexpr int taps = 12;
    double coeff[4][taps] {};
    std::array<double, taps> history {};
    int pos = 0;
};

//==============================================================================
struct Frame
{
    int64_t index = 0;            // host frame number: covers [index * length, (index + 1) * length)
    int samples = 0;              // samples actually measured (fewer for the first or last frame)
    int channels = 0;
    double kEnergy[2] {};         // mean square after K-weighting, per channel
    double peak = 0, truePeak = 0;
    double band[numBands] {};     // mean square per critical band, mono sum
    double sumL2 = 0, sumR2 = 0, sumLR = 0;   // for correlation and width
    // The mono signal at every 48th host sample (no filter). Products of two tracks' samples at the
    // same host positions estimate how much of one track's waveform is inside another, which tells
    // a bus or summing stack from the tracks it holds.
    static constexpr int subStep = 48, subMax = 128;
    float sub[subMax] {};
    int subCount = 0;

    double meanSquare (int ch) const { return samples > 0 ? kEnergy[ch] : 0; }
};

class FrameAnalyzer
{
public:
    void prepare (double rate, int numChannels)
    {
        fs = rate;
        channels = std::clamp (numChannels, 1, 2);
        frameLength = (int64_t) std::llround (0.1 * fs);
        for (int c = 0; c < 2; ++c) { kWeighting (fs, kShelf[c], kHigh[c]); truePeak[c].prepare(); }
        // Bands: each frame's mono signal goes through a Hann-windowed FFT and the bins are summed
        // between the band edges. Sharp edges matter: wide band-pass
        // filters let 150 to 300 Hz leak into the lowest band, which then hid what a high-pass did.
        int size = 1; while (size < frameLength) size <<= 1;
        fft.prepare (size);
        monoBuf.assign ((size_t) size, 0.0); re.assign ((size_t) size, 0.0); im.assign ((size_t) size, 0.0);
        binBand.assign ((size_t) size / 2, -1);
        for (int k = 1; k < size / 2; ++k)
        {
            const double f = k * fs / size;
            for (int b = 0; b < numBands; ++b)
                if (f >= bandEdge[b] && f < bandEdge[b + 1]) { binBand[(size_t) k] = b; break; }
        }
        haveFrame = false;
        expected = INT64_MIN;
    }

    int64_t getFrameLength() const { return frameLength; }

    // Feeds samples that start at host sample `start`. Finished frames are appended to out.
    // A jump in host position closes the current frame early.
    void feed (int64_t start, const float* const* data, int n, std::vector<Frame>& out)
    {
        if (start != expected && haveFrame)
            close (out);
        for (int i = 0; i < n; ++i)
        {
            const int64_t pos = start + i;
            const int64_t index = floorDiv (pos, frameLength);
            if (haveFrame && index != current.index)
                close (out);
            if (! haveFrame)
            {
                current = Frame {};
                current.index = index;
                current.channels = channels;
                haveFrame = true;
            }
            const double l = data[0][i];
            const double r = channels > 1 ? data[1][i] : l;
            const double kl = kHigh[0].process (kShelf[0].process (l));
            current.kEnergy[0] += kl * kl;
            current.peak = std::max (current.peak, std::fabs (l));
            current.truePeak = std::max (current.truePeak, truePeak[0].push (l));
            if (channels > 1)
            {
                const double kr = kHigh[1].process (kShelf[1].process (r));
                current.kEnergy[1] += kr * kr;
                current.peak = std::max (current.peak, std::fabs (r));
                current.truePeak = std::max (current.truePeak, truePeak[1].push (r));
            }
            const double mono = channels > 1 ? 0.5 * (l + r) : l;
            if (current.samples < (int64_t) monoBuf.size()) monoBuf[(size_t) current.samples] = mono;
            current.sumL2 += l * l; current.sumR2 += r * r; current.sumLR += l * r;
            if (pos % Frame::subStep == 0)
            {
                const int k = (int) ((pos - index * frameLength) / Frame::subStep);
                if (k >= 0 && k < Frame::subMax) { current.sub[k] = (float) mono; current.subCount = std::max (current.subCount, k + 1); }
            }
            ++current.samples;
        }
        expected = start + n;
    }

    void flush (std::vector<Frame>& out) { if (haveFrame) close (out); }

private:
    static int64_t floorDiv (int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

    void close (std::vector<Frame>& out)
    {
        if (current.samples > 0)
        {
            const double n = current.samples;
            for (auto& e : current.kEnergy) e /= n;
            bandsFromSpectrum();
            out.push_back (current);
        }
        haveFrame = false;
    }

    // A sine inside a band reads amplitude^2 there (its mean square x2), as the earlier filters did.
    void bandsFromSpectrum()
    {
        const int size = fft.size(), count = (int) std::min<int64_t> (current.samples, size);
        double windowPower = 0;
        for (int i = 0; i < size; ++i)
        {
            const double w = i < count ? 0.5 - 0.5 * std::cos (2.0 * M_PI * (i + 0.5) / count) : 0.0;
            re[(size_t) i] = i < count ? monoBuf[(size_t) i] * w : 0.0;
            im[(size_t) i] = 0.0;
            windowPower += w * w;
        }
        for (auto& e : current.band) e = 0;
        if (windowPower <= 0) return;
        fft.run (re.data(), im.data());
        const double scale = 4.0 / (size * windowPower);
        for (int k = 1; k < size / 2; ++k)
            if (const int b = binBand[(size_t) k]; b >= 0)
                current.band[b] += (re[(size_t) k] * re[(size_t) k] + im[(size_t) k] * im[(size_t) k]) * scale;
    }

    double fs = 48000;
    int channels = 2;
    int64_t frameLength = 4800, expected = INT64_MIN;
    Biquad kShelf[2], kHigh[2];
    Fft fft;
    std::vector<double> monoBuf, re, im;
    std::vector<int> binBand;
    TruePeak truePeak[2];
    Frame current;
    bool haveFrame = false;
};

//==============================================================================
// Loudness from frames (BS.1770-4 / EBU Tech 3341, 3342). Frames must be consecutive.
inline double blockLoudness (const std::vector<Frame>& f, size_t first, size_t count)
{
    double sum[2] = {}; int n = 0;
    for (size_t i = first; i < first + count && i < f.size(); ++i, ++n)
        for (int c = 0; c < f[i].channels; ++c) sum[c] += f[i].kEnergy[c];
    if (n == 0) return -200.0;
    const int ch = f[first].channels;
    double z = 0;
    for (int c = 0; c < ch; ++c) z += sum[c] / n;
    return z > 0 ? -0.691 + 10.0 * std::log10 (z) : -200.0;
}

struct LoudnessResult
{
    double integrated = -200, range = 0, maxMomentary = -200, maxShortTerm = -200;
};

inline LoudnessResult loudness (const std::vector<Frame>& f)
{
    LoudnessResult r;
    // Integrated: 400 ms blocks (4 frames) every 100 ms, absolute gate -70, relative gate -10 LU.
    std::vector<double> blocks;
    for (size_t i = 0; i + 4 <= f.size(); ++i)
        blocks.push_back (blockLoudness (f, i, 4));
    for (double b : blocks) r.maxMomentary = std::max (r.maxMomentary, b);
    auto gatedMean = [] (const std::vector<double>& ls, double gate)
    {
        double sum = 0; int n = 0;
        for (double l : ls) if (l > gate) { sum += std::pow (10.0, (l + 0.691) / 10.0); ++n; }
        return n ? -0.691 + 10.0 * std::log10 (sum / n) : -200.0;
    };
    const double abs = gatedMean (blocks, -70.0);
    if (abs > -200.0) r.integrated = gatedMean (blocks, abs - 10.0);
    // Loudness range: 3 s short-term blocks every 100 ms, gates -70 and -20 LU, 10th to 95th percentile.
    std::vector<double> st;
    for (size_t i = 0; i + 30 <= f.size(); ++i)
        st.push_back (blockLoudness (f, i, 30));
    for (double s : st) r.maxShortTerm = std::max (r.maxShortTerm, s);
    const double stAbs = gatedMean (st, -70.0);
    std::vector<double> kept;
    for (double s : st) if (s > -70.0 && s > stAbs - 20.0) kept.push_back (s);
    if (kept.size() >= 2)
    {
        std::sort (kept.begin(), kept.end());
        auto pct = [&] (double p) { return kept[(size_t) std::llround (p * (double) (kept.size() - 1))]; };
        r.range = pct (0.95) - pct (0.10);
    }
    return r;
}

//==============================================================================
// Summary of one track (or the mix) over one pass.
struct TrackSummary
{
    std::string id, name;
    bool main = false;
    int frames = 0, activeFrames = 0;
    LoudnessResult loud;
    double samplePeakDb = -200, truePeakDb = -200, rmsDb = -200, crestDb = 0;
    double bandDb[numBands] {};      // average power per band over active frames
    double correlation = 1, sideToMidDb = -200;
    double sibilanceDb = -200;       // 5 to 9 kHz relative to the whole band sum
    bool bus = false;                // holds other tracks (summing stack, bus, or a return fed by sends)
    std::vector<std::string> holds;  // ids
};

// A frame counts as active when its K-weighted level is above -60 LUFS.
inline bool active (const Frame& f) { return -0.691 + powerDb (f.kEnergy[0] + (f.channels > 1 ? f.kEnergy[1] : 0)) > -60.0; }

inline TrackSummary summarize (const std::string& id, const std::string& name, bool isMain, const std::vector<Frame>& f)
{
    TrackSummary s; s.id = id; s.name = name; s.main = isMain; s.frames = (int) f.size();
    s.loud = loudness (f);
    double peak = 0, tp = 0, sq = 0, n = 0, l2 = 0, r2 = 0, lr = 0;
    double band[numBands] {};
    for (const auto& fr : f)
    {
        peak = std::max (peak, fr.peak); tp = std::max (tp, fr.truePeak);
        sq += (fr.sumL2 + fr.sumR2) / (fr.channels > 1 ? 2.0 : 2.0); n += fr.samples;
        l2 += fr.sumL2; r2 += fr.sumR2; lr += fr.sumLR;
        if (active (fr)) { ++s.activeFrames; for (int b = 0; b < numBands; ++b) band[b] += fr.band[b]; }
    }
    s.samplePeakDb = 20.0 * std::log10 (std::max (peak, 1e-10));
    s.truePeakDb = 20.0 * std::log10 (std::max (tp, 1e-10));
    s.rmsDb = n > 0 ? powerDb (sq / n) : -200;
    s.crestDb = s.samplePeakDb - s.rmsDb;
    double total = 0, sib = 0;
    for (int b = 0; b < numBands; ++b)
    {
        const double p = s.activeFrames ? band[b] / s.activeFrames : 0;
        s.bandDb[b] = powerDb (p);
        total += p;
        if (bandCentre[b] >= 5000 && bandCentre[b] <= 9000) sib += p;
    }
    s.sibilanceDb = total > 0 && sib > 0 ? powerDb (sib / total) : -200;
    if (l2 > 0 && r2 > 0)
    {
        s.correlation = lr / std::sqrt (l2 * r2);
        const double mid = (l2 + r2 + 2 * lr) / 4, side = (l2 + r2 - 2 * lr) / 4;
        s.sideToMidDb = mid > 0 ? powerDb (side) - powerDb (mid) : 0;
    }
    return s;
}

//==============================================================================
// Masking between tracks. Track A is masked by track B in a band when, in frames where A is
// active in that band, B's energy there (spread one band to each side, 10 dB down) is at least
// as strong as A's. Each conflict says who hides whom, where, how often and by how much.
struct TrackFrames
{
    std::string id, name;
    bool main = false;
    std::vector<Frame> frames;   // sorted by index
    bool bus = false;            // holds the waveform of at least one other track (set by findBuses)
    std::vector<std::string> holds;   // ids of the tracks it holds
};

// How much of track a's waveform is in track b: correlation of the sub-sampled signals.
inline double waveformCorrelation (const TrackFrames& a, const TrackFrames& b, double* gain = nullptr)
{
    double ab = 0, aa = 0, bb = 0;
    size_t j = 0;
    for (const auto& fa : a.frames)
    {
        while (j < b.frames.size() && b.frames[j].index < fa.index) ++j;
        if (j >= b.frames.size()) break;
        const auto& fb = b.frames[j];
        if (fb.index != fa.index) continue;
        const int n = std::min (fa.subCount, fb.subCount);
        for (int k = 0; k < n; ++k) { ab += (double) fa.sub[k] * fb.sub[k]; aa += (double) fa.sub[k] * fa.sub[k]; bb += (double) fb.sub[k] * fb.sub[k]; }
    }
    if (gain) *gain = aa > 0 ? ab / aa : 0;
    return aa > 0 && bb > 0 ? ab / std::sqrt (aa * bb) : 0;
}

// Marks tracks that hold other tracks (summing stacks, buses, and sends to reverb returns). In a
// bus, a track it holds keeps its waveform, so the correlation is about the track's share of the
// bus amplitude; two separate takes of the same part correlate near zero. Logic's mix (main) is left out.
// Threshold: in Hans's song a quiet vocal part sits at 0.074 in its stack, while unrelated
// tracks stay below 0.05 (two melodies on the same notes reach 0.048).
inline void findBuses (std::vector<TrackFrames>& tracks, double threshold = 0.06)
{
    for (auto& b : tracks)
    {
        if (b.main) continue;
        b.bus = false; b.holds.clear();
        double bEnergy = 0;
        for (const auto& f : b.frames) bEnergy += f.sumL2 + f.sumR2;
        for (const auto& a : tracks)
        {
            if (&a == &b || a.main) continue;
            double aEnergy = 0;
            for (const auto& f : a.frames) aEnergy += f.sumL2 + f.sumR2;
            double g = 0;
            const double rho = waveformCorrelation (a, b, &g);
            // b holds a: strongly correlated and b carries at least as much energy as a's part in it.
            if (rho > threshold && g > 0 && bEnergy >= aEnergy * g * g * 0.9)
                b.holds.push_back (a.id);
        }
        b.bus = ! b.holds.empty();
    }
    // Correlation alone cannot tell which of two tracks holds the other. When both appear to,
    // the one holding more tracks is the bus (a stack holds several takes that do not correlate
    // with each other); with a tie, the one with more energy. Decide every pair first, then remove.
    std::vector<std::pair<TrackFrames*, std::string>> drop;
    auto holdsId = [] (const TrackFrames& x, const std::string& id) { return std::find (x.holds.begin(), x.holds.end(), id) != x.holds.end(); };
    auto energy = [] (const TrackFrames& x) { double e = 0; for (const auto& f : x.frames) e += f.sumL2 + f.sumR2; return e; };
    for (size_t i = 0; i < tracks.size(); ++i)
        for (size_t j = i + 1; j < tracks.size(); ++j)
        {
            auto& a = tracks[i]; auto& b = tracks[j];
            if (! holdsId (a, b.id) || ! holdsId (b, a.id)) continue;
            const bool aKeeps = a.holds.size() != b.holds.size() ? a.holds.size() > b.holds.size() : energy (a) >= energy (b);
            if (aKeeps) drop.push_back ({ &b, a.id }); else drop.push_back ({ &a, b.id });
        }
    for (auto& [t, id] : drop)
        t->holds.erase (std::remove (t->holds.begin(), t->holds.end(), id), t->holds.end());
    for (auto& t : tracks) t.bus = ! t.main && ! t.holds.empty();
}

struct Conflict
{
    std::string target, masker;          // names
    std::string targetId, maskerId;
    int firstBand = 0, lastBand = 0;     // inclusive critical-band range
    double lowHz = 0, highHz = 0;
    double share = 0;                    // fraction of the target's active frames in these bands that are masked
    double excessDb = 0;                 // average amount the masker is above the target where masked
    int64_t firstFrame = 0, lastFrame = 0;
    double score = 0;
};

inline std::vector<Conflict> findConflicts (const std::vector<TrackFrames>& tracks, size_t maxResults = 20)
{
    std::vector<Conflict> out;
    const size_t n = tracks.size();
    // A track more than 20 dB below the loudest track (a reverb return, a quiet pad) is meant to
    // sit underneath; being covered is not a problem for it.
    std::vector<double> level (n, 0.0);
    double loudest = 0;
    for (size_t a = 0; a < n; ++a)
    {
        double e = 0; int k = 0;
        for (const auto& f : tracks[a].frames) if (active (f)) { e += f.kEnergy[0] + (f.channels > 1 ? f.kEnergy[1] : 0); ++k; }
        level[a] = k ? e / k : 0;
        if (! tracks[a].main && ! tracks[a].bus) loudest = std::max (loudest, level[a]);
    }
    for (size_t a = 0; a < n; ++a)
    {
        if (tracks[a].main || tracks[a].bus) continue;   // conflicts are between the tracks themselves
        if (level[a] < loudest * 0.01) continue;
        for (size_t b = 0; b < n; ++b)
        {
            if (a == b || tracks[b].main || tracks[b].bus) continue;
            const auto& A = tracks[a].frames;
            const auto& B = tracks[b].frames;
            // Per band: active frames of A, masked frames, total excess, frame span.
            int activeCount[numBands] = {}, maskedCount[numBands] = {};
            double excess[numBands] = {};
            int64_t first[numBands], last[numBands];
            std::fill (first, first + numBands, INT64_MAX); std::fill (last, last + numBands, INT64_MIN);
            size_t j = 0;
            for (const auto& fa : A)
            {
                while (j < B.size() && B[j].index < fa.index) ++j;
                if (j >= B.size() || B[j].index != fa.index || ! active (fa)) continue;
                const auto& fb = B[j];
                double aMax = 0;
                for (double e : fa.band) aMax = std::max (aMax, e);
                for (int k = 0; k < numBands; ++k)
                {
                    if (fa.band[k] < aMax * 0.0316 || fa.band[k] < 1e-8) continue;   // A is weak here (15 dB below its strongest band)
                    ++activeCount[k];
                    double m = fb.band[k];
                    if (k > 0) m = std::max (m, fb.band[k - 1] * 0.1);
                    if (k + 1 < numBands) m = std::max (m, fb.band[k + 1] * 0.1);
                    const double d = powerDb (m) - powerDb (fa.band[k]);
                    if (d >= 0.0)
                    {
                        ++maskedCount[k]; excess[k] += d;
                        first[k] = std::min (first[k], fa.index); last[k] = std::max (last[k], fa.index);
                    }
                }
            }
            // Group neighbouring bands where A is masked in at least a quarter of its active frames.
            for (int k = 0; k < numBands;)
            {
                auto masked = [&] (int x) { return activeCount[x] >= 5 && maskedCount[x] >= 0.25 * activeCount[x]; };
                if (! masked (k)) { ++k; continue; }
                int e = k;
                while (e + 1 < numBands && masked (e + 1)) ++e;
                Conflict c;
                c.target = tracks[a].name; c.masker = tracks[b].name;
                c.targetId = tracks[a].id; c.maskerId = tracks[b].id;
                c.firstBand = k; c.lastBand = e;
                c.lowHz = bandCentre[k] - bandWidth[k] / 2; c.highHz = bandCentre[e] + bandWidth[e] / 2;
                int act = 0, msk = 0; double ex = 0; int64_t f0 = INT64_MAX, f1 = INT64_MIN;
                for (int x = k; x <= e; ++x)
                {
                    act += activeCount[x]; msk += maskedCount[x]; ex += excess[x];
                    f0 = std::min (f0, first[x]); f1 = std::max (f1, last[x]);
                }
                c.share = act ? (double) msk / act : 0;
                c.excessDb = msk ? ex / msk : 0;
                c.firstFrame = f0; c.lastFrame = f1;
                // Presence (1 to 5 kHz) matters most for intelligibility; weigh it up.
                const double centre = std::sqrt (c.lowHz * c.highHz);
                const double weight = (centre >= 1000 && centre <= 5000) ? 1.5 : 1.0;
                c.score = c.share * (1.0 + c.excessDb / 6.0) * (e - k + 1) * weight;
                out.push_back (c);
                k = e + 1;
            }
        }
    }
    std::sort (out.begin(), out.end(), [] (const Conflict& x, const Conflict& y) { return x.score > y.score; });
    if (out.size() > maxResults) out.resize (maxResults);
    return out;
}

//==============================================================================
// Each track's level where it goes. Qualia measures a track before its fader, so a fader move is
// invisible to the track's own instance. The instance it feeds can still see it: the bus's (or
// the mix's) band energy in each frame is close to the sum of what feeds it, each times its gain
// (fader, pan law, sends), when sources are not strongly correlated. Solving for those gains
// (non-negative least squares) estimates every fader. Tracks feed the bus that directly holds
// them; tracks and buses that no bus holds feed the mix. Gains are also estimated on each half
// of the pass separately; the difference is the estimate's noise.
struct Contribution
{
    std::string id, name;
    std::string parentId, parentName;   // the bus it feeds, or the mix
    double gainDb = -200;    // estimated gain into the parent, power-based
    double shareDb = -200;   // the track's estimated share of the parent's energy
    double noiseDb = 0;      // difference between the two half-pass estimates
};

// Non-negative least squares by projected coordinate descent on rows of relative values.
inline std::vector<double> nnls (const std::vector<std::vector<double>>& A, size_t m, double* rmsError = nullptr)
{
    std::vector<double> g (m, 1.0), colNorm (m, 0.0), resid (A.size());
    for (const auto& r : A) for (size_t c = 0; c < m; ++c) colNorm[c] += r[c] * r[c];
    for (size_t i = 0; i < A.size(); ++i) { double s = 0; for (size_t c = 0; c < m; ++c) s += A[i][c] * g[c]; resid[i] = s - 1.0; }
    for (int iter = 0; iter < 300; ++iter)
    {
        double change = 0;
        for (size_t c = 0; c < m; ++c)
        {
            if (colNorm[c] <= 0) { g[c] = 0; continue; }
            double grad = 0;
            for (size_t i = 0; i < A.size(); ++i) grad += A[i][c] * resid[i];
            const double next = std::max (0.0, g[c] - grad / colNorm[c]);
            const double d = next - g[c];
            if (d != 0.0)
            {
                for (size_t i = 0; i < A.size(); ++i) resid[i] += A[i][c] * d;
                g[c] = next; change = std::max (change, std::fabs (d));
            }
        }
        if (change < 1e-7) break;
    }
    if (rmsError)
    {
        double e = 0; for (double r : resid) e += r * r;
        *rmsError = A.empty() ? 0 : std::sqrt (e / (double) A.size());
    }
    return g;
}

// Gains of sources into a target over the target's active frames with index in [from, to].
inline std::vector<double> fitGains (const std::vector<const TrackFrames*>& cols, const TrackFrames& target,
                                     int64_t from, int64_t to, double* fitError = nullptr)
{
    // Band energies are summed over groups of frames before each row is formed: one 100 ms band of
    // one frame is a noisy estimate (the tracks' cross terms), and noisy rows bias the gains low.
    constexpr int group = 5;
    const size_t m = cols.size();
    std::vector<std::vector<double>> A;
    std::vector<size_t> cursor (m, 0);
    std::vector<std::array<double, numBands>> src (m);
    std::array<double, numBands> tgt {};
    int inGroup = 0;
    auto flush = [&]
    {
        for (int k = 0; k < numBands; ++k)
        {
            if (tgt[(size_t) k] < 1e-9 * inGroup) continue;
            std::vector<double> r (m, 0.0);
            for (size_t c = 0; c < m; ++c) r[c] = src[c][(size_t) k] / tgt[(size_t) k];
            A.push_back (std::move (r));
        }
        for (auto& a : src) a.fill (0.0);
        tgt.fill (0.0);
        inGroup = 0;
    };
    for (const auto& ft : target.frames)
    {
        if (ft.index < from || ft.index > to || ! active (ft)) continue;
        for (size_t c = 0; c < m; ++c)
        {
            auto& fr = cols[c]->frames;
            while (cursor[c] < fr.size() && fr[cursor[c]].index < ft.index) ++cursor[c];
            if (cursor[c] < fr.size() && fr[cursor[c]].index == ft.index)
                for (int k = 0; k < numBands; ++k) src[c][(size_t) k] += fr[cursor[c]].band[k];
        }
        for (int k = 0; k < numBands; ++k) tgt[(size_t) k] += ft.band[k];
        if (++inGroup == group) flush();
    }
    if (inGroup > 0) flush();
    return nnls (A, m, fitError);
}

inline std::vector<Contribution> estimateContributions (const std::vector<TrackFrames>& tracks, const TrackFrames& mix,
                                                        double* fitError = nullptr)
{
    std::vector<Contribution> result;
    if (mix.frames.empty()) return result;
    auto heldBy = [&] (const TrackFrames& bus, const std::string& id)
    { return std::find (bus.holds.begin(), bus.holds.end(), id) != bus.holds.end(); };
    // The bus that directly holds t: one holding t that is not held by another bus that holds t.
    auto parentOf = [&] (const TrackFrames& t) -> const TrackFrames*
    {
        const TrackFrames* parent = nullptr;
        for (const auto& b : tracks)
            if (! b.main && b.bus && &b != &t && heldBy (b, t.id))
                if (parent == nullptr || heldBy (*parent, b.id)) parent = &b;
        return parent;
    };
    std::vector<std::pair<const TrackFrames*, std::vector<const TrackFrames*>>> groups;   // target, sources
    groups.push_back ({ &mix, {} });
    for (const auto& b : tracks) if (! b.main && b.bus) groups.push_back ({ &b, {} });
    for (const auto& t : tracks)
    {
        if (t.main) continue;
        const auto* p = parentOf (t);
        for (auto& g : groups)
            if (g.first == (p ? p : &mix)) g.second.push_back (&t);
    }
    const int64_t first = mix.frames.front().index, last = mix.frames.back().index, mid = (first + last) / 2;
    for (const auto& [target, cols] : groups)
    {
        if (cols.empty()) continue;
        double err = 0;
        const auto g = fitGains (cols, *target, first, last, target == &mix ? fitError : &err);
        const auto g1 = fitGains (cols, *target, first, mid);
        const auto g2 = fitGains (cols, *target, mid + 1, last);
        double targetEnergy = 0;
        for (const auto& f : target->frames) for (double e : f.band) targetEnergy += e;
        for (size_t c = 0; c < cols.size(); ++c)
        {
            double e = 0;
            for (const auto& fr : cols[c]->frames) for (double v : fr.band) e += v;
            Contribution k;
            k.id = cols[c]->id; k.name = cols[c]->name;
            k.parentId = target == &mix ? "mix" : target->id;
            k.parentName = target == &mix ? "the mix" : target->name;
            k.gainDb = powerDb (g[c]);
            k.shareDb = targetEnergy > 0 ? powerDb (g[c] * e / targetEnergy) : -200;
            const double a = powerDb (g1[c]), b = powerDb (g2[c]);
            k.noiseDb = (a > -100 && b > -100) ? std::fabs (a - b) : 99.0;
            result.push_back (k);
        }
    }
    return result;
}

//==============================================================================
// What changed between two passes over the same Cycle area.
struct Change
{
    std::string id, name, what;
    double deltaDb = 0;
};

inline std::vector<Change> comparePasses (const std::vector<TrackSummary>& before, const std::vector<TrackSummary>& after,
                                          const std::vector<Contribution>& contribBefore, const std::vector<Contribution>& contribAfter,
                                          double thresholdDb = 1.0)
{
    std::vector<Change> out;
    for (const auto& a : after)
        for (const auto& b : before)
            if (a.id == b.id && a.loud.integrated > -70 && b.loud.integrated > -70)
            {
                const double d = a.loud.integrated - b.loud.integrated;
                if (std::fabs (d) >= thresholdDb)
                    out.push_back ({ a.id, a.name, a.main ? "mix loudness" : "loudness going into its fader", d });
            }
    // Fader changes: a gain that moved by more than its own noise, for a source that is a real
    // part of where it goes (at least -30 dB of it).
    for (const auto& a : contribAfter)
        for (const auto& b : contribBefore)
            if (a.id == b.id && a.parentId == b.parentId && a.gainDb > -60 && b.gainDb > -60
                && std::max (a.shareDb, b.shareDb) > -30.0)
            {
                const double d = a.gainDb - b.gainDb;
                const double noise = std::max (a.noiseDb, b.noiseDb);
                if (std::fabs (d) >= thresholdDb && std::fabs (d) > 1.5 * noise)
                    out.push_back ({ a.id, a.name, "level into " + a.parentName + " (estimated; its fader or sends)", d });
            }
    std::sort (out.begin(), out.end(), [] (const Change& x, const Change& y) { return std::fabs (x.deltaDb) > std::fabs (y.deltaDb); });
    return out;
}

//==============================================================================
// Frames of one pass for every track, written as a file so an analysis can be run again later
// (tools/reanalyse.cpp) without playing the song again. Same machine and build only.
constexpr uint32_t framesFileMagic = 0x51465231;   // "QFR1"

inline bool writeFrames (const std::string& path, int64_t firstSample, int64_t endSample, double rate,
                         const std::vector<TrackFrames>& tracks)
{
    static_assert (std::is_trivially_copyable_v<Frame>);
    FILE* f = std::fopen (path.c_str(), "wb");
    if (! f) return false;
    auto put = [&] (const void* p, size_t n) { std::fwrite (p, 1, n, f); };
    auto putStr = [&] (const std::string& x) { const uint32_t n = (uint32_t) x.size(); put (&n, 4); put (x.data(), n); };
    const uint32_t magic = framesFileMagic, frameSize = (uint32_t) sizeof (Frame), count = (uint32_t) tracks.size();
    put (&magic, 4); put (&frameSize, 4); put (&firstSample, 8); put (&endSample, 8); put (&rate, 8); put (&count, 4);
    for (const auto& t : tracks)
    {
        putStr (t.id); putStr (t.name);
        const uint8_t main = t.main ? 1 : 0; put (&main, 1);
        const uint32_t n = (uint32_t) t.frames.size(); put (&n, 4);
        put (t.frames.data(), sizeof (Frame) * n);
    }
    std::fclose (f);
    return true;
}

inline bool readFrames (const std::string& path, int64_t& firstSample, int64_t& endSample, double& rate,
                        std::vector<TrackFrames>& tracks)
{
    FILE* f = std::fopen (path.c_str(), "rb");
    if (! f) return false;
    bool ok = true;
    auto get = [&] (void* p, size_t n) { ok = ok && std::fread (p, 1, n, f) == n; };
    auto getStr = [&] { uint32_t n = 0; get (&n, 4); std::string x (ok && n < 4096 ? n : 0, '\0'); if (! x.empty()) get (x.data(), n); return x; };
    uint32_t magic = 0, frameSize = 0, count = 0;
    get (&magic, 4); get (&frameSize, 4);
    if (magic != framesFileMagic || frameSize != sizeof (Frame)) { std::fclose (f); return false; }
    get (&firstSample, 8); get (&endSample, 8); get (&rate, 8); get (&count, 4);
    tracks.clear();
    for (uint32_t i = 0; ok && i < count && i < 4096; ++i)
    {
        TrackFrames t;
        t.id = getStr(); t.name = getStr();
        uint8_t main = 0; get (&main, 1); t.main = main != 0;
        uint32_t n = 0; get (&n, 4);
        if (! ok || n > 1000000) { ok = false; break; }
        t.frames.resize (n);
        get (t.frames.data(), sizeof (Frame) * n);
        tracks.push_back (std::move (t));
    }
    std::fclose (f);
    return ok;
}

} // namespace qualia::analysis
