#pragma once
// #include <rack.hpp>
// #include <osdialog.h>
// #include "dr_wav.h"
// #include <thread>
#include "fft.hpp"
#include "audio/choc_AudioFileFormat_WAV.h"
#include "audio/choc_SampleBuffers.h"
using namespace rack;

/** Evaluates a polynomial with coefficients `a[n]` at `x`.
Uses Horner's method.
https://en.wikipedia.org/wiki/Horner%27s_method
*/
template <typename T, size_t N> T polyHorner(const T (&a)[N], T x)
{
    if (N == 0)
        return 0;

    T y = a[N - 1];
    for (size_t n = 1; n < N; n++)
    {
        y = a[N - 1 - n] + y * x;
    }
    return y;
}
/** Returns `2^floor(x)`.
If xf is given, sets it to the fractional part of x.
This is useful in the computation `2^x = 2^floor(x) * 2^frac(x)`.
*/
template <typename T> T exp2Floor(T x, T *xf);

template <> inline float exp2Floor(float x, float *xf)
{
    x += 127;
    // x should be positive now, so this always truncates towards -inf.
    int32_t xi = x;
    if (xf)
        *xf = x - xi;
    // Set mantissa of float
    union
    {
        float yi;
        int32_t yii;
    };
    yii = xi << 23;
    return yi;
}

/** Returns 2^x with at most 6e-06 relative error.

Polynomial coefficients are chosen to minimize relative error while maintaining continuity and
giving exact values at integer values of `x`. Thanks to Andy Simper for coefficients.
*/
template <typename T> T exp2_taylor5(T x)
{
    T xf;
    T yi = exp2Floor(x, &xf);

    const T a[] = {
        1.0, 0.69315169353961, 0.2401595990753, 0.055817908652, 0.008991698010, 0.001879100722,
    };
    T yf = polyHorner(a, xf);
    return yi * yf;
}

static const char WAVETABLE_LOAD_FILTERS[] =
    "WAV:wav,WAV,aif,AIF,aiff,AIFF,f32,s8,i8,s16,i16,s24,i24,s32,i32";
static const char WAVETABLE_SAVE_FILTERS[] = "WAV:wav,WAV";
static std::string wavetableDir;

/** Loads and stores wavetable samples and metadata */
struct Wavetable
{
    /** All waves concatenated
    (waveCount, waveLen)
    */
    std::vector<float> samples;
    /** Number of points in each wave */
    size_t waveLen = 0;
    /** Name of loaded wavetable. */
    std::string filename;

    // Interpolated wavetables
    /** Upsampling factor. No upsampling if 0. */
    size_t quality = 0;
    /** Number of filtered wavetables. Automatically computed from waveLen. */
    size_t octaves = 0;
    /** Waves bandlimited at each octave
    (octave, waveCount, waveLen * quality)
    */
    std::vector<float> interpolatedSamples;

    bool loading = false;

    Wavetable() {}

    float &at(size_t waveIndex, size_t sampleIndex)
    {
        return samples[waveLen * waveIndex + sampleIndex];
    }
    float at(size_t waveIndex, size_t sampleIndex) const
    {
        return samples[waveLen * waveIndex + sampleIndex];
    }
    float interpolatedAt(size_t octave, size_t waveIndex, size_t sampleIndex) const
    {
        return interpolatedSamples[samples.size() * quality * octave +
                                   waveLen * quality * waveIndex + sampleIndex];
    }

    void reset()
    {
        filename = "Basic.wav";
        waveLen = 1024;
        loading = true;

        // HACK Sleep 100us so DSP thread is likely to finish processing before we resize the vector
        // std::this_thread::sleep_for(std::chrono::duration<double>(100e-6));
        samples.resize(waveLen * 4);

        // Sine
        for (size_t i = 0; i < waveLen; i++)
        {
            float p = float(i) / waveLen;
            at(0, i) = std::sin(2 * float(M_PI) * p);
        }
        // Triangle
        for (size_t i = 0; i < waveLen; i++)
        {
            float p = float(i) / waveLen;
            at(1, i) = (p < 0.25f) ? 4 * p : (p < 0.75f) ? 2 - 4 * p : 4 * p - 4;
        }
        // Sawtooth
        for (size_t i = 0; i < waveLen; i++)
        {
            float p = float(i) / waveLen;
            at(2, i) = (p < 0.5f) ? 2 * p : 2 * p - 2;
        }
        // Square
        for (size_t i = 0; i < waveLen; i++)
        {
            float p = float(i) / waveLen;
            at(3, i) = (p < 0.5f) ? 1 : -1;
        }
        interpolate();
        loading = false;
    }

    void setQuality(size_t quality)
    {
        if (quality == this->quality)
            return;
        this->quality = quality;
        interpolate();
    }

    void setWaveLen(size_t waveLen)
    {
        if (waveLen == this->waveLen)
            return;
        this->waveLen = waveLen;
        interpolate();
    }

    /** Returns the number of waves in the wavetable. */
    size_t getWaveCount() const
    {
        if (waveLen == 0)
            return 0;
        return samples.size() / waveLen;
    }

    void interpolate()
    {
        if (quality == 0)
            return;
        // pffft only supports >=32 points
        if (waveLen < 32)
            return;
        // pffft only supports multiples of 32 points
        if ((waveLen % 32) != 0)
            return;

        size_t waveCount = getWaveCount();
        if (waveCount == 0)
            return;

        octaves = std::log2(waveLen) - 1;
        interpolatedSamples.clear();
        interpolatedSamples.resize(octaves * samples.size() * quality);

        float *in = new float[waveLen];
        float *inF = new float[2 * waveLen];
        dsp::RealFFT inFFT(waveLen);

        float *outF = new float[2 * waveLen * quality]();
        dsp::RealFFT outFFT(waveLen * quality);

        for (size_t i = 0; i < waveCount; i++)
        {
            // Compute FFT of wave
            for (size_t j = 0; j < waveLen; j++)
            {
                in[j] = samples[waveLen * i + j] / waveLen;
            }
            inFFT.rfft(in, inF);
            // Compute FFT-filtered versions of each wave
            for (size_t octave = 0; octave < octaves; octave++)
            {
                size_t bins = 1 << octave;
                // Only overwrite the first waveLen bins
                for (size_t j = 0; j < waveLen; j++)
                {
                    outF[2 * j + 0] = (j <= bins) ? inF[2 * j + 0] : 0.f;
                    outF[2 * j + 1] = (j <= bins) ? inF[2 * j + 1] : 0.f;
                }
                outFFT.irfft(outF, &interpolatedSamples[samples.size() * quality * octave +
                                                        waveLen * quality * i]);
            }
        }

        delete[] in;
        delete[] inF;
        delete[] outF;
    }
    std::string load_wt(std::string path)
    {
        try
        {
            std::ifstream infile(path, std::ios::binary);
            uint8_t magic[5] = {0};
            infile.read((char *)magic, 4);
            // std::cout << magic << "\n";
            uint32_t framelen = 0;
            infile.read((char *)&framelen, 4);
            // std::cout << framelen << "\n";
            waveLen = framelen;
            uint16_t numframes = 0;
            infile.read((char *)&numframes, 2);
            // std::cout << numframes << "\n";
            uint16_t flags = 0;
            infile.read((char *)&flags, 2);
            if (!(flags == 4 || flags == 0))
                return fmt::format("incompatible .wt flags {}", flags);
            // std::cout << flags << "\n";
            size_t count = numframes * framelen;
            samples.clear();
            samples.resize(count);
            float maxval = 0.0;
            if (flags == 4)
            {
                for (size_t i = 0; i < count; ++i)
                {
                    uint16_t raw = 0;
                    infile.read((char *)&raw, 2);
                    int16_t value = std::bit_cast<int16_t>(raw);
                    samples[i] = float(value) / 32768.0f;
                    maxval = std::max(maxval, std::abs(samples[i]));
                }
            }
            else if (flags == 0)
            {
                for (size_t i = 0; i < count; ++i)
                {
                    float raw = 0.0f;
                    infile.read((char *)&raw, 4);
                    // float value = std::bit_cast<float>(raw);
                    assert(raw >= -1.0f && raw <= 1.0f);
                    assert(!isnan(raw));
                    samples[i] = raw;
                    maxval = std::max(maxval, std::abs(samples[i]));
                }
            }
            // std::cout << ".wt file max sample value " << maxval << "\n";
            if (maxval > 0.0f)
            {
                float scaler = 0.99f / maxval;
                for (auto &e : samples)
                    e *= scaler;
            }

            interpolate();
        }
        catch (std::exception &ex)
        {
            return ex.what();
        }
        return "";
    }
    void load(std::string path)
    {
        loading = true;
        // HACK Sleep 100us so DSP thread is likely to finish processing before we resize the vector
        // std::this_thread::sleep_for(std::chrono::duration<double>(100e-6));

        // Load WAV
        choc::audio::WAVAudioFileFormat<false> wavformat;
        auto reader = wavformat.createReader(path);
        assert(reader);
        auto &props = reader->getProperties();
        size_t len = props.numFrames * props.numChannels;
        if (len == 0 || len >= (1 << 20))
            return;

        samples.clear();
        samples.resize(len);

        // If sample rate is a power of 2, set waveLen to it.
        if (((int)props.sampleRate & ((int)props.sampleRate - 1)) == 0)
            waveLen = props.sampleRate;
        float *pointers[1] = {samples.data()};
        choc::buffer::ChannelArrayView<float> monoview{{pointers},
                                                       {1, (unsigned int)props.numFrames}};
        if (!reader->readFrames(0, monoview))
        {
            std::cout << "could not read wav file\n";
        }
        // drwav_read_pcm_frames_f32(&wav, wav.totalPCMFrameCount, samples.data());
        // drwav_uninit(&wav);

        interpolate();
        loading = false;
    }
};

static Wavetable defaultWavetable;
