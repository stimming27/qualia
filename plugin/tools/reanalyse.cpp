// Runs the mix analysis again on saved passes (sessions/frames/*.qframes, oldest first) and prints
// each pass's buses, top conflicts, levels and the changes from the pass before.
//   clang++ -std=c++20 -O2 -I plugin/Source plugin/tools/reanalyse.cpp -o reanalyse
//   ./reanalyse ~/Library/Application\ Support/Qualia/Spike/sessions/frames/*.qframes
#include "Analysis.h"
#include <cstdio>

using namespace qualia::analysis;

int main (int argc, char** argv)
{
    std::vector<TrackSummary> prevSummaries;
    std::vector<Contribution> prevContrib;
    for (int i = 1; i < argc; ++i)
    {
        int64_t first = 0, end = 0; double rate = 0;
        std::vector<TrackFrames> tracks;
        if (! readFrames (argv[i], first, end, rate, tracks)) { std::printf ("cannot read %s\n", argv[i]); continue; }
        findBuses (tracks);
        const TrackFrames* mix = nullptr;
        for (const auto& t : tracks) if (t.main) mix = &t;
        std::vector<TrackSummary> summaries;
        for (const auto& t : tracks) summaries.push_back (summarize (t.id, t.name, t.main, t.frames));
        double fit = 0;
        const auto contrib = mix ? estimateContributions (tracks, *mix, &fit) : std::vector<Contribution>();
        std::printf ("\n== %s  %.1f s, %zu tracks, fit %.3f\n", argv[i], (double) (end - first) / rate, tracks.size(), fit);
        for (const auto& t : tracks)
            if (t.bus)
            {
                std::printf ("  bus %s holds:", t.name.c_str());
                for (const auto& h : t.holds) for (const auto& x : tracks) if (x.id == h) std::printf (" [%s]", x.name.c_str());
                std::printf ("\n");
            }
        for (const auto& c : contrib)
            std::printf ("  %-28s -> %-20s %7.2f dB  share %7.2f  noise %5.2f\n", c.name.c_str(), c.parentName.c_str(), c.gainDb, c.shareDb, c.noiseDb);
        const auto conflicts = findConflicts (tracks, 5);
        for (const auto& c : conflicts)
            std::printf ("  conflict: %s covers %s, %.0f to %.0f Hz, %.0f%%, +%.1f dB\n", c.masker.c_str(), c.target.c_str(), c.lowHz, c.highHz, c.share * 100, c.excessDb);
        if (! prevSummaries.empty())
            for (const auto& c : comparePasses (prevSummaries, summaries, prevContrib, contrib, 1.0))
                std::printf ("  CHANGE %s: %s %+.2f dB\n", c.name.c_str(), c.what.c_str(), c.deltaDb);
        prevSummaries = summaries; prevContrib = contrib;
    }
}
