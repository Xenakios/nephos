
#include "audio/choc_SampleBuffers.h"
#include "containers/choc_NonAllocatingStableSort.h"
#include "containers/choc_Value.h"
#include "grainfx.h"
#include "granularsynth.h"
#include "audio/choc_AudioFileFormat_WAV.h"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <exception>
#include <random>
#include "audio/choc_AudioFileFormat.h"
#include "../Common/xap_breakpoint_envelope.h"
#include "sst/basic-blocks/dsp/EllipticBlepOscillators.h"
#include "sst/basic-blocks/dsp/SpecialFunctions.h"
#include "sst/basic-blocks/tables/GenericLinearLUT.h"
#include "sst/filters++/enums.h"
#include "sst/filters++/model_config.h"
#include "sst/filters/FastTiltNoiseFilter.h"
#include "sst/filters/FilterConfiguration.h"
#include "Tunings.h"
#include "text/choc_Files.h"
#include "text/choc_JSON.h"
#include "sst/basic-blocks/tables/SixSinesWaveProvider.h"
#include "../Common/automation_sequence.h"
#include "fmt/color.h"

inline xenakios::Envelope envelope_from_value(choc::value::ValueView state)
{
    xenakios::Envelope result;
    for (int i = 0; i < state.size(); ++i)
    {
        double x = state[i]["x"].getWithDefault(0.0);
        double y = state[i]["y"].getWithDefault(0.0);
        int s = state[i]["s"].getWithDefault(0);
        double p0 = state[i]["p0"].getWithDefault(0.0);
        p0 = std::clamp(p0, -1.0, 1.0);
        result.addPoint({x, y, s, p0});
    }
    return result;
}

struct EnvelopeHolder
{
    uint32_t parid = CLAP_INVALID_ID;
    xenakios::Envelope envelope;
};

struct RenderStatistics
{
    double totaltime = 0.0;
    double blocktimeavg = 0.0;
    double blocktimemedian = 0.0;
    double blocktimep95 = 0.0;
    double blocktimedev = 0.0;
    double minblocktime = 0.0;
    double maxblocktime = 0.0;
};

inline std::string to_string(const RenderStatistics &s)
{
    return fmt::format("avg {:.2f} seconds, {:.2f} minimum, {:.2f} maximum", s.blocktimeavg,
                       s.minblocktime, s.maxblocktime);
}

// Linearly-interpolated percentile (p in [0,1]) on a sorted vector.
// For p50 this matches the "average of two middle" definition of the median.
inline double percentile_sorted(const std::vector<long long> &v, double p)
{
    if (v.empty())
        return 0.0;
    if (v.size() == 1)
        return static_cast<double>(v[0]);
    double pos = p * static_cast<double>(v.size() - 1);
    size_t lo = static_cast<size_t>(std::floor(pos));
    size_t hi = static_cast<size_t>(std::ceil(pos));
    double frac = pos - static_cast<double>(lo);
    return static_cast<double>(v[lo]) * (1.0 - frac) + static_cast<double>(v[hi]) * frac;
}

inline RenderStatistics calculate_render_statistics(std::vector<long long> rendertimes)
{
    RenderStatistics result;
    if (rendertimes.empty())
        throw std::runtime_error("render times vector empty");

    std::sort(rendertimes.begin(), rendertimes.end());

    const size_t n = rendertimes.size();
    long long mint = rendertimes.front();
    long long maxt = rendertimes.back();
    double sum = 0.0;
    for (long long e : rendertimes)
        sum += static_cast<double>(e);
    const double mean = sum / static_cast<double>(n);

    // Proper median (average of two middle values for even n)
    double median;
    if (n % 2 == 1)
    {
        median = static_cast<double>(rendertimes[n / 2]);
    }
    else
    {
        median = 0.5 * (static_cast<double>(rendertimes[n / 2 - 1]) +
                        static_cast<double>(rendertimes[n / 2]));
    }

    // p95 (nearest-rank: ceil(0.95 * n) - 1, integer math to avoid fp edge cases)
    // Note: ceil(0.95*n) <= n for n >= 1, so no clamping needed.
    const size_t p95_idx = (n * 95 + 99) / 100 - 1;
    const double p95 = static_cast<double>(rendertimes[p95_idx]);
    result.blocktimep95 = p95 / 1e6;
    // Sample standard deviation (Bessel's correction: / (n-1))
    double sq_sum = 0.0;
    for (long long e : rendertimes)
    {
        double d = static_cast<double>(e) - mean;
        sq_sum += d * d;
    }
    double stddev = (n > 1) ? std::sqrt(sq_sum / static_cast<double>(n - 1)) : 0.0;

    result.totaltime = sum / 1e6;
    result.blocktimeavg = mean / 1e6;
    result.blocktimemedian = median / 1e6;
    result.minblocktime = static_cast<double>(mint) / 1e6;
    result.maxblocktime = static_cast<double>(maxt) / 1e6;
    result.blocktimedev = stddev / 1e6;

    return result;
}

inline int render_nephos(std::string statefilepath)
{
    auto g = std::make_unique<ToneGranulator>();
    double sr = 44100.0;
    g->prepare(sr, 0.002, 0.002);
    std::vector<EnvelopeHolder> envelopes;
    envelopes.reserve(16);
    std::string outfilename;
    choc::value::Value state;
    double outlenseconds = 0.0;
    unsigned int amborder = 3;
    try
    {
        auto jsontxt = choc::file::loadFileAsString(statefilepath);
        state = choc::json::parse(jsontxt);
        g->set_state(state);
        if (state.hasObjectMember("output_file_name"))
        {
            outfilename = state["output_file_name"].getWithDefault("");
            if (outfilename.empty())
                throw std::runtime_error("output file name is empty");
        }
        amborder = std::clamp(state["ambisonics_order"].getWithDefault(3), 1, 7);
        if (state.hasObjectMember("outputduration"))
        {
            outlenseconds = state["outputduration"].getWithDefault(1.0);
            outlenseconds = std::clamp(outlenseconds, 1.0, 600.0);
        }
        if (state.hasObjectMember("envelopes"))
        {
            sst::cpputils::SmallHashMap<std::string, uint32_t, 256> nametoparidmap;
            for (auto &e : g->parmetadatas)
            {
                std::string fullname = e.groupName + "/" + e.name;
                fullname = choc::text::toLowerCase(fullname);
                nametoparidmap[fullname] = e.id;
            }
            auto envs = state["envelopes"];
            for (int i = 0; i < envs.size(); ++i)
            {
                EnvelopeHolder eh;
                eh.parid = envs[i]["parid"].getWithDefault(CLAP_INVALID_ID);
                if (eh.parid == CLAP_INVALID_ID)
                {
                    std::string name = envs[i]["parname"].getWithDefault("");
                    name = choc::text::toLowerCase(name);
                    auto it = nametoparidmap.find(name);
                    if (it != nametoparidmap.end())
                    {
                        eh.parid = it->second;
                    }
                }
                eh.envelope = envelope_from_value(envs[i]["points"]);
                if (eh.parid != CLAP_INVALID_ID && eh.envelope.getNumPoints() > 0)
                {
                    envelopes.push_back(eh);
                }
                else
                    fmt::println("could not init envelope");
            }
        }
    }
    catch (std::exception &ex)
    {
        std::cout << ex.what() << "\n";
        return 1;
    }
    unsigned int numambchans = ambisonicOrderNumChannels(amborder);
    std::cout << fmt::format("using Ambisonics order {} ({} channels)\n", amborder, numambchans);
    g->set_ambisonics_order(amborder);
    choc::audio::AudioFileProperties props;
    props.bitDepth = choc::audio::BitDepth::float32;
    props.sampleRate = sr;
    props.numChannels = numambchans;
    choc::audio::WAVAudioFileFormat<true> wavformat;
    auto writer = wavformat.createWriter(outfilename, props);
    if (!writer)
        return 1;
    alignas(32) float outbuffer[64 * granul_block_size];
    choc::buffer::ChannelArrayBuffer<float> diskbuffer{numambchans, granul_block_size};
    int outlen = sr * outlenseconds;
    int outcount = 0;
    std::vector<long long> rendertimes;
    rendertimes.reserve(outlen / granul_block_size + 1);
    while (outcount < outlen)
    {
        if (outcount / granul_block_size % 1024 == 0)
        {
            constexpr int barWidth = 50;
            double frac = static_cast<double>(outcount) / outlen;
            frac = std::clamp(frac, 0.0, 1.0);
            if (frac > 0.88)
                frac = 1.0;
            int filled = static_cast<int>(frac * barWidth);

            std::cout << '[' << std::string(filled, '#') << std::string(barWidth - filled, ' ')
                      << "] " << static_cast<int>(frac * 100.0) << '%' << '\r' << std::flush;
        }
        auto start = std::chrono::high_resolution_clock::now();
        double tpos = outcount / sr;
        for (int i = 0; i < envelopes.size(); ++i)
        {
            auto parval = envelopes[i].envelope.getValueAtPosition(tpos);
            g->set_parameter_value(envelopes[i].parid, parval);
        }
        g->process_block(std::span<float>{outbuffer, granul_block_size * 64});
        int nchs = g->num_out_chans;
        for (int i = 0; i < numambchans; ++i)
        {
            for (int j = 0; j < granul_block_size; ++j)
            {
                diskbuffer.getSample(i, j) = outbuffer[j * nchs + i];
            }
        }
        auto end = std::chrono::high_resolution_clock::now();
        auto duration = std::chrono::duration_cast<std::chrono::microseconds>(end - start);
        rendertimes.push_back(duration.count());
        writer->appendFrames(diskbuffer.getView());
        outcount += granul_block_size;
    }
    std::cout << "\n";
    auto stats = calculate_render_statistics(rendertimes);
    double rtratio = outlenseconds / stats.totaltime;
    std::cout << fmt::format("render took {:.2f} seconds, {:.2f}x realtime\n", stats.totaltime,
                             rtratio);
    std::cout << fmt::format(
        "min {:.2f}ms, max {:.2f}ms, avg {:.2f}ms, median {:.2f}ms, sdev {:.2f}ms, p95 {:.2f}ms\n",
        stats.minblocktime * 1000, stats.maxblocktime * 1000, stats.blocktimeavg * 1000,
        stats.blocktimemedian * 1000, stats.blocktimedev * 1000, stats.blocktimep95 * 1000);
    constexpr size_t numbins = 15;
    std::array<size_t, numbins> bins{};

    const double minsec = (double)stats.minblocktime;
    const double maxsec = (double)stats.maxblocktime;
    const double span = maxsec - minsec;

    for (const auto &e : rendertimes)
    {
        double sec = static_cast<double>(e) / 1e6;
        size_t bin = 0;
        if (span > 0.0)
        {
            double t = std::clamp((sec - minsec) / span, 0.0, 1.0);
            bin = static_cast<size_t>(t * (numbins - 1) + 0.5);
            if (bin >= numbins)
                bin = numbins - 1;
        }
        ++bins[bin];
    }

    size_t total = 0;
    for (size_t c : bins)
        total += c;
    const double scaler = total > 0 ? 100.0 / static_cast<double>(total) : 0.0;

    const double deadline = static_cast<double>(granul_block_size) / sr;

    for (size_t i = 0; i < numbins; ++i)
    {
        const double lo = minsec + span * i / (numbins - 1);
        const double hi = minsec + span * (i + 1) / (numbins - 1);
        const double pct = bins[i] * scaler;

        const int bar = static_cast<int>(std::lround(pct * 0.5)); // 0..100
        const bool over = hi > deadline;                          // upper edge

        std::string line = fmt::format("{:7.3f} -{:7.3f} ms  |{:50} {:5.3f}%", lo * 1e3, hi * 1e3,
                                       std::string(bar, '#'), pct);

        if (!over)
            fmt::println("{}", line);
        else
            fmt::println(fmt::fg(fmt::color::red), "{}", line);
    }
    if (g->missedgrains)
        std::cout << g->missedgrains << " grains missed because of not enough voices\n";
    return 0;
}

struct MyFn
{
    static double f(double x) { return std::tan(x); }
    static constexpr double lo{0}, hi{M_PI * 2}; // the range the table covers
    static constexpr sst::basic_blocks::tables::LUTEnds ends{
        sst::basic_blocks::tables::LUTEnds::HOLD_ENDS}; // what is read outside it
};

inline void test_generic_lut()
{
    sst::basic_blocks::tables::GenericLinearLUT<2048, MyFn> myLUT;
    xenakios::Xoroshiro128Plus rng;
    for (int i = 0; i < 32; ++i)
    {
        float x = rng.nextFloatInRange(0.0f, 2 * M_PI);
        float appry = myLUT.at(x);
        float exacty = std::tan(x);
        fmt::println("{:8.4f} {:8.4f} {:8.4f} {:8.4f}", x, appry, exacty, appry - exacty);
    }
}

int main(int argc, char **argv)
{
    // test_generic_lut();
    // return 0;
    if (argc >= 2)
    {
        if (std::string(argv[1]) == "paramlist")
        {
            auto g = std::make_unique<ToneGranulator>();
            size_t maxnamelen = 0;
            for (auto &e : g->parmetadatas)
            {
                // formatting is : groupname/name
                auto sz = e.groupName.size() + 1 + e.name.size();
                maxnamelen = std::max(sz, maxnamelen);
            }
            int i = 0;
            for (auto &e : g->parmetadatas)
            {
                fmt::println("{:4} {:8} {:{}} {:6} {:6} {:6} {}", i,
                             fmt::styled(e.id, fmt::fg(fmt::terminal_color::yellow)),
                             fmt::format("{}/{}", e.groupName, e.name), maxnamelen + 1,
                             e.defaultVal, e.minVal, e.maxVal,
                             e.flags & CLAP_PARAM_IS_MODULATABLE ? "MODULATABLE" : "");
                ++i;
            }
        }
        else
            return render_nephos(argv[1]);
    }
    return 0;
}
