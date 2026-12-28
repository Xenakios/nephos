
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
#include "sst/filters++/enums.h"
#include "sst/filters++/model_config.h"
#include "sst/filters/FastTiltNoiseFilter.h"
#include "sst/filters/FilterConfiguration.h"
#include "Tunings.h"
#include "text/choc_Files.h"
#include "text/choc_JSON.h"
#include "sst/basic-blocks/tables/SixSinesWaveProvider.h"
#include "../Common/automation_sequence.h"

inline void init_clouds(ToneGranulator &g)
{
    xenakios::Xoroshiro128Plus rng;
    Cloud c;
    c.duration = 10.0;
    double t = 0.0;
    while (t < 10.0)
    {
        CloudEvent e;
        e.time_position = t;
        e.param_modulations[0].id = ToneGranulator::PAR_PITCH;
        e.param_modulations[0].value = rng.nextFloatInRange(-12.0f, 12.0f);
        e.param_modulations[1] = {ToneGranulator::PAR_OSCTYPE, 3};
        e.param_modulations[2] = {ToneGranulator::PAR_DURATION, 0.5};
        c.events.push_back(e);
        t += 0.5;
    }
    g.clouds.push_back(c);

    c.events.clear();
    c.duration = 1.0;
    t = 0.0;
    int i = 0;
    while (t < 10.0)
    {
        CloudEvent e;
        e.time_position = t;
        e.param_modulations[0].id = ToneGranulator::PAR_PITCH;
        e.param_modulations[0].value = rng.nextFloatInRange(36.0, 48.0);
        e.param_modulations[1] = {ToneGranulator::PAR_OSCTYPE, 0};
        e.param_modulations[2] = {ToneGranulator::PAR_DURATION, 0.15};
        e.param_modulations[3] = {ToneGranulator::PAR_AZIMUTH, rng.nextFloatInRange(-90.0f, 90.0f)};
        c.events.push_back(e);

        t += 0.025;
    }
    g.clouds.push_back(c);

    c.events.clear();
    c.duration = 1.0;
    t = 0.0;
    while (t < 10.0)
    {
        if (i % 7 == 0 || i % 13 == 0)
        {
            CloudEvent e;
            e.time_position = t;
            e.param_modulations[0].id = ToneGranulator::PAR_PITCH;
            if (rng.nextFloat() < 0.5)
            {
                e.param_modulations[0].value = 35.0f;
                e.param_modulations[2] = {ToneGranulator::PAR_DURATION, 0.19};
            }
            else
            {
                e.param_modulations[0].value = -11.0f;
                e.param_modulations[4] = {ToneGranulator::PAR_OSC_SYNC, 1.53f};
                e.param_modulations[2] = {ToneGranulator::PAR_DURATION, 0.6};
            }

            e.param_modulations[1] = {ToneGranulator::PAR_OSCTYPE, 2};

            e.param_modulations[3] = {ToneGranulator::PAR_AZIMUTH,
                                      rng.nextFloatInRange(-90.0f, 90.0f)};
            c.events.push_back(e);
        }
        ++i;
        t = i * 0.01;
    }
    g.clouds.push_back(c);
}

struct CloudPlayerEvent
{
    int opcode = -1;
    int id = -1;
    double timepos = 0.0;
    Cloud *cloud = nullptr;
    bool operator<(CloudPlayerEvent &other) { return timepos < other.timepos; }
};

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
    choc::value::Value state;
    double outlenseconds = 0.0;
    try
    {
        auto jsontxt = choc::file::loadFileAsString(statefilepath);
        state = choc::json::parse(jsontxt);
        std::cout << "parsed state OK\n";
        g->set_state(state);
        if (state.hasObjectMember("outputduration"))
        {
            outlenseconds = state["outputduration"].getWithDefault(1.0);
        }
        if (state.hasObjectMember("envelopes"))
        {
            auto envs = state["envelopes"];
            for (int i = 0; i < envs.size(); ++i)
            {
                EnvelopeHolder eh;
                eh.parid = envs[i]["parid"].getWithDefault(CLAP_INVALID_ID);
                eh.envelope = envelope_from_value(envs[i]["points"]);
                if (eh.parid != CLAP_INVALID_ID && eh.envelope.getNumPoints() > 0)
                {
                    envelopes.push_back(eh);
                }
                else
                    throw std::runtime_error("could not init envelope");
            }
        }
    }
    catch (std::exception &ex)
    {
        std::cout << ex.what() << "\n";
        return 1;
    }

    const unsigned int amborder = 3;
    unsigned int numambchans = ambisonicOrderNumChannels(amborder);
    g->set_ambisonics_order(amborder);
    choc::audio::AudioFileProperties props;
    props.bitDepth = choc::audio::BitDepth::float32;
    props.sampleRate = sr;
    props.numChannels = numambchans;
    choc::audio::WAVAudioFileFormat<true> wavformat;
    auto writer = wavformat.createWriter(
        R"(E:\MusicAudio\sourcesamples\test_signals\nanobind\nephos_cli_01.wav)", props);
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
        auto start = std::chrono::high_resolution_clock::now();
        double tpos = outcount / sr;
        for (int i = 0; i < envelopes.size(); ++i)
        {
            auto parval = envelopes[i].envelope.getValueAtPosition(tpos);
            g->set_parameter_value(envelopes[i].parid, parval);
        }
        g->process_block(std::span<float>{outbuffer, granul_block_size * 64});
        int nchs = g->num_out_chans;
        for (int i = 0; i < nchs; ++i)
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
    auto stats = calculate_render_statistics(rendertimes);
    double rtratio = outlenseconds / stats.totaltime; 
    std::cout << fmt::format("render took {:.2f} seconds, {:.2f}x realtime\n", stats.totaltime,
                             rtratio);
    std::cout << fmt::format(
        "min {:.2f}ms, max {:.2f}ms, avg {:.2f}ms, median {:.2f}ms, sdev {:.2f}ms\n",
        stats.minblocktime * 1000, stats.maxblocktime * 1000, stats.blocktimeavg * 1000,
        stats.blocktimemedian * 1000, stats.blocktimedev * 1000);

    std::cout << g->missedgrains << " grains missed\n";
    return 0;
}

inline void test_colored_noise()
{
    struct Host
    {
        float sr = 44100.0f;
        float getSampleRateInv() { return 1.0 / sr; }
        static float dbToLinear(float db) { return xenakios::decibelsToGain(db); }
    };
    Host hc;
    sst::filters::FastTiltNoiseFilter<Host> tilt_filter{hc};
    alignas(32) float startnoise[16];
    xenakios::Xoroshiro128Plus rng;
    float noisegain = 0.5;
    for (int i = 0; i < 16; ++i)
        startnoise[i] = rng.nextFloatInRange(-noisegain, noisegain);
    tilt_filter.init(startnoise, -0.0f);
    xenakios::Envelope env{{{0.0, -3.0}, {10.0, -0.0}, {20.0, 2.0}}};
    // tilt_filter.setCoeff(-6.0);
    choc::audio::AudioFileProperties props;
    props.bitDepth = choc::audio::BitDepth::float32;
    props.sampleRate = hc.sr;
    props.numChannels = 1;
    choc::audio::WAVAudioFileFormat<true> wavformat;
    auto writer = wavformat.createWriter(R"(colornoise01.wav)", props);
    if (!writer)
        return;
    unsigned int outlen = hc.sr * 20.0;
    const unsigned int blockSize = 8;
    choc::buffer::ChannelArrayBuffer<float> diskbuffer{1, outlen + blockSize};
    diskbuffer.clear();
    int clipped = 0;
    float maxsample = 0.0f;
    float compengain = 1.0f;

    int outpos = 0;
    while (outpos < outlen)
    {
        double tpos = outpos / hc.sr;
        float filtgain = env.getValueAtPosition(tpos);
        tilt_filter.setCoeffForBlock<blockSize>(filtgain);
        if (filtgain <= 0.0f)
            compengain = 1.0f;
        else
        {
            compengain = -std::abs(filtgain * 10.0f);
            compengain = xenakios::decibelsToGain(compengain);
        }
        compengain = 1.0f;
        alignas(32) float input[blockSize];
        for (int i = 0; i < blockSize; ++i)
            input[i] = rng.nextFloatInRange(-noisegain, noisegain);
        alignas(32) float output[blockSize];
        tilt_filter.processBlock<blockSize>(input, output);
        for (int i = 0; i < blockSize; ++i)
        {
            float sample = output[i] * compengain;
            diskbuffer.getSample(0, outpos + i) = sample;
            maxsample = std::max(std::abs(sample), maxsample);
            if (sample < -1.0f || sample > 1.0f)
                ++clipped;
        }
        outpos += blockSize;
    }
    if (maxsample > 0.0f)
    {
        // choc::buffer::applyGain(diskbuffer, 1.0 / maxsample);
    }
    writer->appendFrames(diskbuffer.getView());
    std::cout << clipped << " samples clipped, max sample " << maxsample << "\n";
}

struct Effect
{
    void process(float &left, float &right) {}
};

struct ChainStep
{
    int8_t fxIndices[4]; // fx to apply in sequence, -1 = end
    int8_t count;        // number of valid fx in this chain
};

struct ExecutionPlan
{
    ChainStep chains[4];
    int8_t chainCount;
};

ExecutionPlan buildPlan(const int8_t matrix[4][4])
{
    ExecutionPlan plan{};
    plan.chainCount = 0;

    for (int i = 0; i < 4; ++i)
    {
        ChainStep &step = plan.chains[plan.chainCount];
        step.count = 0;

        for (int j = 0; j < 4; ++j)
        {
            int8_t idx = matrix[i][j];
            if (idx >= 0 && idx < 4)
            {
                step.fxIndices[step.count++] = idx;
            }
        }

        // Only include chains that actually do something
        if (step.count > 0)
        {
            ++plan.chainCount;
        }
    }
    return plan;
}

inline void test_routing(std::vector<std::tuple<int, int, int>> routings)
{
    int8_t matrix[4][4];
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            matrix[i][j] = -1;
    for (auto &e : routings)
    {
        int fx = std::clamp(std::get<0>(e), 0, 3);
        int fxx = std::clamp(std::get<1>(e), 0, 3);
        int fxy = std::clamp(std::get<2>(e), 0, 3);
        matrix[fxy][fxx] = fx;
    }
    for (int i = 0; i < 4; ++i)
    {
        for (int j = 0; j < 4; ++j)
        {
            // std::cout << fmt::format("{:3}", matrix[i][j]);
        }
        std::cout << "\n";
    }

    GrainInsertFX fx[4];

    float inputsignal = 0.0;
    // Build once when matrix changes
    ExecutionPlan plan = buildPlan(matrix);
    double sr = 44100.0;
    for (int i = 0; i < 4; ++i)
    {
        fx[i].prepareInstance(sr, 1);
    }
    GrainInsertFX::ModeInfo mode;
    mode.mainmode = GrainInsertFX::GFXAIRWINDOWS;
    mode.awtype = 3; // ringmod
    fx[0].setMode(mode);
    fx[0].paramvalues[0] = 0.65;
    fx[0].paramvalues[3] = 1.0; // drywet

    mode.awtype = 2; // kwoodroom
    fx[1].setMode(mode);
    fx[1].paramvalues[0] = 0.9; // regen
    fx[1].paramvalues[5] = 0.6; // drywet

    mode.awtype = 11; // glitchshifter
    fx[2].setMode(mode);
    fx[2].paramvalues[0] = 0.7;

    mode.mainmode = GrainInsertFX::GFXSSTFILTER;
    mode.sstmodel = sst::filtersplusplus::FilterModel::CytomicSVF;
    mode.sstconfig = sst::filtersplusplus::ModelConfig{sst::filtersplusplus::Passband::LP};
    fx[3].setMode(mode);
    fx[3].paramvalues[1] = 0.8;
    xenakios::Envelope cutoffenv{{{0.0, 50.0}, {5.0, -12.0}, {10.0, 50.0}}};
    xenakios::Envelope oscpitchenv{{{0.0, 60.0}, {3.0, 60.5}, {5.5, 24.0}, {10.0, 84.0}}};
    unsigned int outlen = 10.0 * sr;
    choc::buffer::ChannelArrayBuffer<float> outbuf{2, outlen};
    outbuf.clear();
    choc::audio::AudioFileProperties props;
    props.bitDepth = choc::audio::BitDepth::float32;
    props.numChannels = 2;
    props.sampleRate = sr;
    choc::audio::WAVAudioFileFormat<true> wavformat;
    auto writer = wavformat.createWriter("matrixout.wav", props);
    sst::basic_blocks::dsp::EBSaw<> oscillator;
    oscillator.setSampleRate(sr);

    for (int samplecounter = 0; samplecounter < outlen; ++samplecounter)
    {
        if (samplecounter % 32 == 0)
        {
            double tpos = samplecounter / sr;
            fx[3].paramvalues[0] = cutoffenv.getValueAtPosition(tpos);
            for (int i = 0; i < 4; ++i)
            {
                fx[i].prepareBlock();
            }
            float pitch = oscpitchenv.getValueAtPosition(tpos);
            float hz = 440.0 * std::pow(2.0, (1.0 / 12) * (pitch - 69));
            oscillator.setFrequency(hz);
        }

        float outputsignal_left = 0.0f;
        float outputsignal_right = 0.0f;
        float gain = std::fmod(1.0 / sr * 2.0 * samplecounter, 1.0);
        gain = gain * gain * gain;
        gain = sst::basic_blocks::dsp::blackman(samplecounter % 11025, 11025);
        inputsignal = 0.5 * gain * oscillator.step();
        for (int i = 0; i < plan.chainCount; ++i)
        {
            const ChainStep &chain = plan.chains[i];
            float l = inputsignal, r = inputsignal;

            for (int j = 0; j < chain.count; ++j)
            {
                // fx[chain.fxIndices[j]].processStereo(l, r);
            }

            outputsignal_left += l;
            outputsignal_right += r;
        }
        if (plan.chainCount == 0)
        {
            outputsignal_left = inputsignal;
            outputsignal_right = inputsignal;
        }
        outbuf.getSample(0, samplecounter) = outputsignal_left;
        outbuf.getSample(1, samplecounter) = outputsignal_right;
        if (samplecounter % 32 == 0)
        {
            for (int i = 0; i < 4; ++i)
            {
                fx[i].concludeBlock();
            }
        }
    }
    writer->appendFrames(outbuf.getView());
}

struct DegradeEngine
{
    enum DistortMode
    {
        DM_CLIP,
        DM_FOLD,
        DM_WRAP
    };
    float sr = 0.0f;
    float inputgain = 1.0f;
    float bias = 0.0f;
    float outputgain = 1.0f;
    DistortMode dmode{DM_FOLD};
    void prepare(double samplerate, int blocksize) { sr = samplerate; }
    void process(float &sample)
    {
        sample += bias;
        sample *= inputgain;
        if (dmode == DM_FOLD)
        {
            sample = reflect_value_no_loop(-1.0f, sample, 1.0f);
        }
        else if (dmode == DM_CLIP)
        {
            sample = std::clamp(sample, -1.0f, 1.0f);
        }
        sample *= outputgain;
    }
};

inline float linpol(std::span<float> table, float inputvalue)
{
    int ind0 = inputvalue;
    int ind1 = ind0 + 1;
    if (ind1 >= table.size())
        ind1 = table.size() - 1;
    float frac = inputvalue - (int)inputvalue;
    float y0 = table[ind0];
    float y1 = table[ind1];
    return y0 + (y1 - y0) * frac;
}

inline void test_degrade()
{
    std::array<DegradeEngine, 2> engines;
    float sr = 44100.0f;
    for (auto &e : engines)
    {
        e.prepare(sr, granul_block_size);
        e.outputgain = 0.75;
    }
    std::array<float, 512> inputgainseps;
    xenakios::Xoroshiro128Plus rng;
    float x = 0.0f;
    for (auto &e : inputgainseps)
    {
        e = x;
        x += rng.nextHypCos(0.0, 2.0);
        x = std::clamp(x, -12.0f, 12.0f);
    }
    unsigned int numoutframes = 5.0 * sr;
    choc::buffer::ChannelArrayBuffer<float> buf(2, numoutframes);
    buf.clear();
    choc::audio::AudioFileProperties props;
    props.numChannels = 2;
    props.bitDepth = choc::audio::BitDepth::float32;
    props.sampleRate = sr;
    choc::audio::WAVAudioFileFormat<true> wavformat;
    auto writer = wavformat.createWriter("degrade.wav", props);
    xenakios::Envelope inputgain_env{{{0.0, -12.0}, {2.5, 48.0}, {5.0, 0.0}}};
    xenakios::Envelope channelsep_env{{{0.0, 0.0}, {2.5, 1.0}, {5.0, 0.0}}};
    xenakios::Envelope bias_env{{{0.0, 0.0}, {4.0, 12.0}, {5.0, 0.0}}};
    for (int i = 0; i < numoutframes; ++i)
    {
        if (i % 32 == 0)
        {
            double tpos = i / sr;
            auto ingain = inputgain_env.getValueAtPosition(tpos);
            // ingain = 12.0;
            float ingainsep = 0.0f; // channelsep_env.getValueAtPosition(tpos);
            ingainsep = linpol(inputgainseps, ingainsep * (inputgainseps.size() + 0));
            float ingainleft = std::clamp(ingain + ingainsep, -96.0, 96.0);
            engines[0].inputgain = xenakios::decibelsToGain(ingainleft);
            float ingainright = std::clamp(ingain - ingainsep, -96.0, 96.0);
            engines[1].inputgain = xenakios::decibelsToGain(ingainright);
            float bias = bias_env.getValueAtPosition(tpos);
            engines[0].bias = xenakios::decibelsToGain(bias);
            engines[1].bias = xenakios::decibelsToGain(bias);
        }
        float sample = std::sin(2 * M_PI / sr * i * 64.0);
        float outsample = sample;
        engines[0].process(outsample);
        buf.getSample(0, i) = outsample;
        outsample = sample;
        engines[1].process(outsample);
        buf.getSample(1, i) = outsample;
    }
    writer->appendFrames(buf.getView());
}

struct TuningContainerAdapter
{
    Tunings::Tuning tuning;
    TuningContainerAdapter(Tunings::Tuning &t) : tuning(t) {}
};

inline double quantize_pitch(Tunings::Tuning &tuning, double sourcepitch)
{
    double smallestdiff = 1000000.0;
    std::optional<double> closestfoundpitch;
    for (int i = 0; i < 128; ++i)
    {
        double tuningpitch = tuning.logScaledFrequencyForMidiNote(i) * 12.0f;
        double diff = std::abs(tuningpitch - sourcepitch);
        if (diff < smallestdiff)
        {
            closestfoundpitch = tuningpitch;
            smallestdiff = diff;
        }
    }
    if (closestfoundpitch)
        return *closestfoundpitch;
    return sourcepitch;
}

inline void test_quantize_tuning()
{
    auto scale = Tunings::readSCLFile(R"(C:\develop\nephos\Assets\scala_scales\penta_opt.scl)");
    Tunings::Tuning tuning{scale};
    const int numiters = 10000000;
    xenakios::Xoroshiro128Plus rng;
    std::vector<double> testdata;
    testdata.reserve(numiters);
    for (int i = 0; i < numiters; ++i)
        testdata.push_back(rng.nextFloat64InRange(12.0, 96.0));
    auto start_time = std::chrono::high_resolution_clock::now();
    for (auto &e : testdata)
    {
        e = quantize_pitch_binary(tuning, e, 1.0, 0);
        // auto quantized = quantize_pitch_binary(tuning, x);
        // std::cout << fmt::format("{:4} {:.2f}\n", x, quantized);
    }
    auto end_time = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end_time - start_time);
    std::cout << "Total Time: " << duration.count() << " ms\n";
    std::cout << fmt::format("Quantizations per second: {}\n",
                             numiters / (duration.count() / 1000.0));
}

inline void test_tiltfilter()
{
    std::minstd_rand rng;
    std::uniform_real_distribution<float> bpdist{-0.5f, 0.5f};
    struct TiltFilterHost
    {
        double sr = 44100.0;
        static float dbToLinear(float gaindb) { return xenakios::decibelsToGain(gaindb); }
        float getSampleRateInv() const
        {
            assert(sr > 0.0);
            return 1.0f / sr;
        }
    };
    TiltFilterHost host;
    const size_t blocksize = 16;
    sst::filters::FastTiltNoiseFilter<TiltFilterHost> tiltfilter{host};
    float startnoise[16];
    for (int i = 0; i < 16; ++i)
        startnoise[i] = bpdist(rng);
    tiltfilter.init(startnoise, 1.0f);
    tiltfilter.setCoeffForBlock<blocksize>(1.0f);
    int numcorruptsamples = 0;

    for (int i = 0; i < 1000000; i += 1)
    {
        float x = bpdist(rng);
        tiltfilter.processBlockStep(x);
        if (!std::isfinite(x))
            ++numcorruptsamples;
        /*
        float inbuf[blocksize];
        float outbuf[blocksize] = {};
        for (int j = 0; j < blocksize; ++j)
            inbuf[j] = bpdist(rng);
        tiltfilter.setCoeffForBlock<blocksize>(1.0f);
        tiltfilter.processBlock<blocksize>(inbuf, outbuf);
        for (int j = 0; j < blocksize; ++j)
        {
            if (!std::isfinite(outbuf[j]))
                ++numcorruptsamples;
        }
        */
    }
    std::cout << numcorruptsamples << " samples were corrupt\n";
}

inline void test_sixsines_table()
{
    using table_t = sst::basic_blocks::tables::SixSinesWaveProvider;
    table_t op1{true};
    table_t op2{true};
    double sr = 44100.0;
    op1.setSampleRate(sr);
    op2.setSampleRate(sr);
    op1.setWaveForm(table_t::WaveForm::SIN);
    op2.setWaveForm(table_t::WaveForm::SIN);
    unsigned int numoutsamples = sr * 10.0;
    choc::buffer::ChannelArrayBuffer<float> outbuf{1, numoutsamples};
    int phase0 = 0;
    int phase1 = 0;
    xenakios::Envelope base_pitch_env;
    base_pitch_env.addPoint({0.0, 1.0});
    base_pitch_env.addPoint({2.0, 0.0});
    base_pitch_env.addPoint({2.5, 12.0});
    base_pitch_env.addPoint({4.0, 12.0});
    base_pitch_env.addPoint({5.0, -24.5});
    base_pitch_env.addPoint({8.0, -32.0});
    base_pitch_env.addPoint({10.0, 48.0});
    base_pitch_env.sortPoints();
    xenakios::Envelope fmindexenv;
    fmindexenv.addPoint({0.0, 0.0});
    fmindexenv.addPoint({5.0, 10.0});
    fmindexenv.addPoint({10.0, 0.0});
    fmindexenv.sortPoints();
    xenakios::AutomationSequence waveseq;
    // waveseq.add_event(0.0, 0, table_t::WaveForm::SIN);
    // waveseq.add_event(2.0, 0, table_t::WaveForm::SQUARISH);
    // waveseq.add_event(4.5, 0, table_t::WaveForm::SIN_OF_CUBED);
    // waveseq.add_event(7.25, 0, table_t::WaveForm::TRIANGLE);
    waveseq.sort_events();
    xenakios::AutomationSequence::Iterator aiter{waveseq, sr};
    int32_t dphase0 = 0;
    int32_t dphase1 = 0;
    double basehz = 440.0;
    double fmindex = 0.0;
    for (size_t i = 0; i < numoutsamples; ++i)
    {
        if (i % 32 == 0)
        {
            double tpos = i / sr;
            basehz =
                440.0 * std::pow(2.0, 1.0 / 12 * (base_pitch_env.getValueAtPosition(tpos) - 9.0));
            fmindex = fmindexenv.getValueAtPosition(tpos);
            /*
        auto evts = aiter.readNextEvents(32);
        for (auto &e : evts)
        {
            if (e.id == 0)
                op1.setWaveForm((table_t::WaveForm)e.value);
        }
        */
        }
        dphase1 = op2.dPhase(64.0);
        float op2out = op2.at(phase1);
        dphase0 = op1.dPhase(basehz + op2out * basehz * fmindex);
        float op1out = op1.at(phase0);

        outbuf.getSample(0, i) = op1out * 0.9;
        phase0 += dphase0;
        if (phase0 >= op1.nPoints)
        {
            phase0 -= op1.nPoints;
        }
        phase1 += dphase1;
        if (phase1 >= op2.nPoints)
        {
            phase1 -= op2.nPoints;
        }
    }
    choc::audio::AudioFileProperties props;
    props.bitDepth = choc::audio::BitDepth::float32;
    props.numChannels = 1;
    props.sampleRate = sr;
    choc::audio::WAVAudioFileFormat<true> wavformat;
    auto writer = wavformat.createWriter(
        R"(E:\MusicAudio\sourcesamples\test_signals\nanobind\sixsinestable01.wav)", props);
    writer->appendFrames(outbuf.getView());
}

inline void test_gaussian_impulse()
{
    float sr = 44100.0;
    int outlen = sr * 10.0;
    choc::buffer::ChannelArrayBuffer<float> outbuf(1, outlen);
    outbuf.clear();
    NoiseGen gen;
    gen.setSampleRate(sr);
    gen.reset();
    gen.imode = 5;

    gen.setRandSeed(666);
    // gen.setCorrelation(1.0);
    float pw = 0.75f;
    float gpulsedelayrand = std::clamp(pw, 0.0f, 1.0f);
    gpulsedelayrand = gpulsedelayrand * gpulsedelayrand * gpulsedelayrand;
    gen.gpulse.delay_rand_amount = gpulsedelayrand;
    xenakios::Envelope correnv;
    correnv.addPoint({0.0, 1.0});
    correnv.addPoint({5.0, 1.0});
    correnv.addPoint({10.0, 1.0});

    xenakios::Envelope pitchenv;
    pitchenv.addPoint({0.0, -36.0});
    pitchenv.addPoint({5.0, 24.0});
    pitchenv.addPoint({10.0, -36.0});

    for (int i = 0; i < outlen; ++i)
    {
        float tpos = i / sr;
        if (i % 32 == 0)
        {
            gen.setCorrelation(correnv.getValueAtPosition(tpos));
            float hz = 262.0 * std::pow(2.0, 1.0 / 12.0 * pitchenv.getValueAtPosition(tpos));
            gen.setFrequency(hz);
        }
        float gain = 1.0f;
        float s = gen.step() * gain;
        outbuf.getSample(0, i) = s;
    }
    choc::audio::AudioFileProperties props;
    props.bitDepth = choc::audio::BitDepth::float32;
    props.numChannels = 1;
    props.sampleRate = sr;
    choc::audio::WAVAudioFileFormat<true> wavformat;
    auto writer = wavformat.createWriter(
        R"(E:\MusicAudio\sourcesamples\test_signals\nanobind\gaussian_impulse.wav)", props);
    writer->appendFrames(outbuf.getView());
}

template <typename HashMapType> inline void test_hash_map_speed()
{
    std::vector<float> values;
    std::vector<uint32_t> ids;
    xenakios::Xoroshiro128Plus rng;
    for (int i = 0; i < 200; ++i)
    {
        auto id = rng.nextInt32InRange(1, 10000);
        auto val = rng.nextFloatInRange(0.0f, 1.0f);
        values.push_back(val);
        ids.push_back(id);
    }
    HashMapType idtovaluemap;
    for (int i = 0; i < 200; ++i)
    {
        idtovaluemap[ids[i]] = &values[i];
    }
    const size_t numiters = 1000000;
    auto start = std::chrono::high_resolution_clock::now();
    for (int i = 0; i < numiters; ++i)
    {
    }
    auto end = std::chrono::high_resolution_clock::now();
}

int main(int argc, char **argv)
{
    // test_hash_map_speed<std::unordered_map<uint32_t, float *>>();
    // test_gaussian_impulse();
    // test_sixsines_table();
    // test_tiltfilter();
    // return 0;
    // // test_degrade();
    if (argc >= 2)
    {
        if (std::string(argv[1]) == "paramlist")
        {
            auto g = std::make_unique<ToneGranulator>();
            for (auto &e : g->parmetadatas)
            {
                std::cout << e.id << "\t" << e.groupName << "/" << e.name << "\n";
            }
        }
        else
            render_nephos(argv[1]);
    }

    // test_colored_noise();
    // test_quantize_tuning();
    return 0;
    if (argc > 1)
    {
        std::vector<std::tuple<int, int, int>> routings;
        if (std::string(argv[1]) != "-")
        {
            for (int i = 1; i < argc; ++i)
            {
                std::string token = argv[i];
                if (token.size() == 3)
                {
                    int fxindex = token[0] - '0';
                    int fxx = token[1] - '0';
                    int fxy = token[2] - '0';
                    routings.emplace_back(fxindex, fxx, fxy);
                }
            }
            for (auto &e : routings)
            {
                // std::cout << fmt::format("{} -> {},{}\n", std::get<0>(e), std::get<1>(e),
                //                          std::get<2>(e));
            }
        }
        test_routing(routings);
    }

    // test_colored_noise();
    return 0;
}
