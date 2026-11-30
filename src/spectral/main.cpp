#include "juce_audio_basics/juce_audio_basics.h"
#include "juce_audio_formats/juce_audio_formats.h"
#include "juce_dsp/juce_dsp.h"
#include "juce_graphics/juce_graphics.h"
#include <span>
#include <execution>
#include "fmt/format.h"
#include <fstream>
#include "audio/choc_AudioFileFormat_WAV.h"
#include "audio/choc_SampleBuffers.h"
#include "text/choc_Files.h"
#include "containers/choc_Value.h"
#include "text/choc_JSON.h"
#include <random>
#include "sst/basic-blocks/dsp/FollowSlewAndSmooth.h"
#include "sst/basic-blocks/dsp/FastMath.h"
#include "Tunings.h"
#include "../../Common/xen_ambisonics.h"
#include "../../Common/xap_breakpoint_envelope.h"
#include "sst/basic-blocks/dsp/EllipticBlepOscillators.h"

inline double quantize_pitch_binary(Tunings::Tuning &tuning, double sourcepitch, double threshold,
                                    int tuning_offset)
{
    auto pitchAt = [&](int i) { return tuning.logScaledFrequencyForMidiNote(i) * 12.0; };

    constexpr int firstNote = -256;
    constexpr int lastNote = 255;

    int lo = firstNote;
    int hi = lastNote + 1; // exclusive

    while (lo < hi)
    {
        const int mid = lo + (hi - lo) / 2;

        if (pitchAt(mid) < sourcepitch)
            lo = mid + 1;
        else
            hi = mid;
    }

    if (lo <= firstNote)
        return pitchAt(firstNote);

    if (lo > lastNote)
        return pitchAt(lastNote);

    const double higher = pitchAt(lo);
    const double lower = pitchAt(lo - 1);
    const double interval = higher - lower;

    // Normalized position within the interval: [0, 1].
    const double position = (sourcepitch - lower) / interval;

    // Quantize only near either grid point.
    const double halfThreshold = threshold * 0.5;

    if (position < halfThreshold)
        return lower;

    if (position > 1.0 - halfThreshold)
        return higher;

    return sourcepitch;
}

template <typename T> struct SplitOnePoleFilter
{
    T out = 0.0f;
    T attackCoef{};
    T releaseCoef{};
    T step(T dt, T in)
    {
        T a = (in > out) ? attackCoef : releaseCoef;
        out += a * (in - out);
        return out;
    }
    void setRiseFall(T samplerate, T r, T f)
    {
        T dt = 1.0 / samplerate;
        attackCoef = 1 - exp(-dt / r);
        releaseCoef = 1 - exp(-dt / f);
    }
};

template <typename T = float> struct TSlewLimiter
{
    T out = 0.f;
    T rise = 0.f;
    T fall = 0.f;

    void reset() { out = 0.f; }

    void setRiseFall(T rise_, T fall_)
    {
        rise = rise_;
        fall = fall_;
    }
    T process(T deltaTime, T in)
    {
        out = std::clamp(in, out - fall * deltaTime, out + rise * deltaTime);
        return out;
    }
};

/*
// magnitude spectrum X[k], frequencies f[k], k = 0..N/2

double sumMag = 0, sumMagF = 0;
for (k) { sumMag += X[k]; sumMagF += X[k] * f[k]; }
double centroid = sumMagF / sumMag;

double sumDev2 = 0;
for (k) { double d = f[k] - centroid; sumDev2 += X[k] * d * d; }
double spread = sqrt(sumDev2 / sumMag);   // "spectral deviation"

double sumDev3 = 0, sumDev4 = 0;
for (k) {
    double d = f[k] - centroid;
    sumDev3 += X[k] * d*d*d;
    sumDev4 += X[k] * d*d*d*d;
}
double skewness = (sumDev3 / sumMag) / pow(spread, 3);
double kurtosis = (sumDev4 / sumMag) / pow(spread, 4) - 3.0; // excess kurtosis

// Flatness: geometric mean / arithmetic mean
double logSum = 0;
for (k) logSum += log(X[k] + 1e-12);
double geoMean = exp(logSum / N);
double arithMean = sumMag / N;
double flatness = geoMean / arithMean;

// Rolloff (e.g. 85%)
double target = 0.85 * sumMag;
double cum = 0; int rolloffBin = 0;
for (k) { cum += X[k]; if (cum >= target) { rolloffBin = k; break; } }
double rolloff = f[rolloffBin];

// Flux (needs previous frame's spectrum X_prev[k])
double flux = 0;
for (k) { double d = X[k] - X_prev[k]; flux += d * d; }
flux = sqrt(flux);
*/

class SpectralDescriptors
{
  public:
    void prepare(int fftSizeIn, double sampleRateIn)
    {
        fftSize = fftSizeIn;
        samplerate = sampleRateIn;
        numBins = fftSize / 2 + 1;

        freqBins.resize(numBins);
        logFreqBins.resize(numBins);
        for (int k = 0; k < numBins; ++k)
        {
            freqBins[k] = (float)(k * samplerate / fftSize);
            // k=0 (DC) is undefined in log space; floor it to avoid -inf
            double f = (k == 0) ? (0.5 * samplerate / fftSize) : freqBins[k];
            logFreqBins[k] = (float)std::log2(f / reference_frequency);
        }
        prevMagnitude.assign(numBins, 0.0f);
    }
    // fftData must be the buffer you passed to performFrequencyOnlyForwardTransform,
    // sized 2 * fftSize, with the first numBins entries holding magnitudes.
    void processFrame(const float *mag)
    {
        double sumMag = 0.0, sumMagF = 0.0;
        for (int k = 1; k < numBins; ++k)
        {
            sumMag += mag[k];
            sumMagF += mag[k] * logFreqBins[k];
        }
        const double eps = 0.000001;
        logCentroid_ = sumMagF / (sumMag + eps); // now directly in octaves re 440Hz

        double sumDev2 = 0.0;
        for (int k = 1; k < numBins; ++k)
        {
            double d = logFreqBins[k] - logCentroid_;
            sumDev2 += mag[k] * d * d;
        }
        logSpread_ = std::sqrt(sumDev2 / (sumMag + eps)); // now directly in octaves
        return;
        double spread3 = spread_ * spread_ * spread_;
        double spread4 = spread3 * spread_;
        skew_ = (spread_ > eps) ? (spread3 / (sumMag + eps)) / spread3 : 0.0;
        kurt_ = (spread_ > eps) ? (spread4 / (sumMag + eps)) / spread4 - 3.0 : 0.0;

        double logSum = 0.0;
        for (int k = 0; k < numBins; ++k)
            logSum += std::log(mag[k] + eps);
        double geoMean = std::exp(logSum / numBins);
        double arithMean = sumMag / numBins;
        flat_ = geoMean / (arithMean + eps);

        double target = 0.85 * sumMag;
        double cum = 0.0;
        rolloff_ = freqBins[numBins - 1];
        for (int k = 0; k < numBins; ++k)
        {
            cum += mag[k];
            if (cum >= target)
            {
                rolloff_ = freqBins[k];
                break;
            }
        }

        double fluxSum = 0.0;
        for (int k = 0; k < numBins; ++k)
        {
            double d = mag[k] - prevMagnitude[k];
            fluxSum += d * d;
        }
        flux_ = std::sqrt(fluxSum);

        std::copy(mag, mag + numBins, prevMagnitude.begin());
    }
    static constexpr double reference_frequency = 440.0;
    double getCentroid() const { return logCentroid_; }
    double getSpread() const { return logSpread_; }
    double getSkewness() const;
    double getKurtosis() const;
    double getFlatness() const;
    double getRolloff(float percentage = 0.85f) const;
    double getFlux() const; // needs previous frame internally

  private:
    std::vector<double> freqBins;
    std::vector<float> prevMagnitude;
    std::vector<double> logFreqBins;
    double centroid_, spread_, skew_, kurt_, flat_, rolloff_, flux_ = 0.0;
    double logCentroid_ = 0.0;
    double logSpread_ = 0.0f;
    double samplerate = 0;
    size_t fftSize = 0;
    size_t numBins = 0;
};

inline void test_spectral_descriptors()
{
    juce::AudioFormatManager formatManager;
    formatManager.registerBasicFormats();
    juce::File infile(R"(E:\MusicAudio\sourcesamples\test_signals\sweep3.wav)");
    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(infile));
    const size_t fftOrder = 11;
    const size_t fftSize = 1 << fftOrder;
    juce::dsp::FFT fft(fftOrder); // e.g. order 11 = 2048 samples
    juce::dsp::WindowingFunction<float> window(fftSize, juce::dsp::WindowingFunction<float>::hann);

    juce::AudioBuffer<float> block(1, fftSize);
    int hopSize = fftSize / 2;
    SpectralDescriptors descriptors;
    descriptors.prepare(fftSize, reader->sampleRate);
    std::ofstream csvfile("descriptors.csv");
    // csvfile << "time,centroid,spread,skewness,kurtosis,flatness,rolloff,flux\n";
    csvfile << "time,rmslevel,centroid,spread\n";
    for (int pos = 0; pos + fftSize < reader->lengthInSamples; pos += hopSize)
    {
        reader->read(&block, 0, fftSize, pos, true, true);
        double level = block.getRMSLevel(0, 0, fftSize);
        level = juce::Decibels::gainToDecibels(level);
        std::vector<float> fftData(fftSize * 2, 0.0f);
        std::copy(block.getReadPointer(0), block.getReadPointer(0) + fftSize, fftData.begin());

        window.multiplyWithWindowingTable(fftData.data(), fftSize);
        fft.performFrequencyOnlyForwardTransform(fftData.data());

        descriptors.processFrame(fftData.data()); // only first fftSize/2 bins are meaningful
        csvfile << (double)pos / reader->sampleRate << "," << level << ","
                << descriptors.getCentroid() << "," << descriptors.getSpread() << "\n";
    }
}

struct ImageSynth
{
    static constexpr size_t blocksize = 128;
    struct Oscillator
    {
        sst::basic_blocks::dsp::EBTriToSaw<> ebosc;
        double samplerate = 0.0;
        float outgain = 0.0f;
        bool active = false;
        alignas(16) float ambicoeffs[64] = {0.0f};
        alignas(32) float output_buffer[blocksize * 65] = {0.0f};
        bool rendered_silence = false;
        SplitOnePoleFilter<float> gainfilter;
        void reset(double sr, double frequency_hz, double ogain, double initphase, double risetime,
                   double falltime, double oscmorph)
        {
            samplerate = sr;
            ebosc.setSampleRate(sr);
            ebosc.setInitialPhase(initphase);
            ebosc.setFrequency(frequency_hz);
            ebosc.setWidth(std::clamp(oscmorph, -1.0, 1.0));
            outgain = ogain;
            gainfilter.setRiseFall(sr, risetime, falltime);
        }
        void process_block_to_owned_buffer(float gain, float oscmorph)
        {
            process_block(output_buffer, gain, oscmorph);
        }
        void process_block(float *__restrict buffer, float gain, float oscmorph)
        {
            rendered_silence = false;
            const float cut_th = juce::Decibels::decibelsToGain(-72.0);
            float invsr = 1.0 / samplerate;
            int silence_counter = 0;
            ebosc.setWidth(oscmorph);
            for (int i = 0; i < blocksize; ++i)
            {
                float smoothedgain = gainfilter.step(invsr, gain);
                if (smoothedgain >= cut_th)
                {
                    float s = ebosc.step() * smoothedgain;
                    buffer[i] = s;
                }
                else
                {
                    buffer[i] = 0.0f;
                    ++silence_counter;
                }
            }
            if (silence_counter == blocksize)
            {
                rendered_silence = true;
            }
        }
    };
    static constexpr size_t num_oscillators = 1024;
    std::array<Oscillator, num_oscillators> oscillators;
    int num_active_oscillators = 0;
    std::array<int, num_oscillators> oscillator_indices;
    juce::Image sourceimage;
    juce::Image azimuth_image;
    juce::Image oscwave_image;
    std::minstd_rand0 rng;
    double samplerate = 0.0;
    double phase = 0.0;
    double out_dur = 0.0;
    enum ImageTarget
    {
        IT_VOLUME,
        IT_AZIMUTH,
        IT_ELEVATION,
        IT_OSCWAVE
    };

    void load_image_from_file(juce::String path, int whichtarget)
    {
        if (!sourceimage.isValid() && whichtarget != IT_VOLUME)
            throw std::runtime_error("volume image must be set first");
        auto temp = juce::ImageFileFormat::loadFrom(path);
        if (!(temp.isValid()))
        {
            std::cout << "could not load image file, substituting with all black image\n";
            num_active_oscillators = 600;
            temp = juce::Image{juce::Image::ARGB, 1200, num_active_oscillators, true};
            juce::Graphics g{temp};
            g.fillAll(juce::Colours::black);
        }
        if (whichtarget == IT_VOLUME)
        {
            sourceimage = temp;
            num_active_oscillators = temp.getHeight();
        }
        if (whichtarget == IT_AZIMUTH)
        {
            if (temp.getWidth() == sourceimage.getWidth() &&
                temp.getHeight() >= sourceimage.getHeight())
            {
                azimuth_image = temp;
            }
            else
            {
                std::cout << "adjusting azimuth image size\n";
                azimuth_image = temp.rescaled(sourceimage.getWidth(), sourceimage.getHeight());
            }
        }

        if (whichtarget == IT_OSCWAVE)
        {
            if (temp.getWidth() == sourceimage.getWidth() &&
                temp.getHeight() >= sourceimage.getHeight())
            {
                oscwave_image = temp;
            }
            else
            {
                std::cout << "adjusting osc wave image size\n";
                oscwave_image = temp.rescaled(sourceimage.getWidth(), sourceimage.getHeight());
            }
        }
    }
    // create an image that approximately shows how the tuning and
    // other transformations affect the original image
    // it obviously isn't an actual audio spectrogram because this doesn't
    // take into account the oscillator waveform, amplitude modulation sidebands etc
    juce::Image generate_quasi_spectrogram(Tunings::Tuning &tuning, double tuning_amount)
    {
        juce::Image result{juce::Image::ARGB, sourceimage.getWidth(), sourceimage.getHeight(),
                           true};
        int sh = sourceimage.getHeight();
        int nonblackcount = 0;
        for (int x = 0; x < sourceimage.getWidth(); ++x)
        {
            for (int y = 0; y < sh; ++y)
            {
                auto pix = sourceimage.getPixelAt(x, y);
                float bri = pix.getBrightness();
                if (bri > 0.0f)
                {
                    ++nonblackcount;
                    double oscnorm = juce::jmap<double>(y, 0, num_active_oscillators - 1, 1.0, 0.0);
                    oscnorm = y_to_pitch_map.getValueAtPosition(oscnorm);
                    oscnorm = std::clamp(oscnorm, 0.0, 1.0);
                    double pitch = juce::jmap<double>(oscnorm, 0.0, 1.0, min_pitch_semitones,
                                                      max_pitch_semitones);
                    double qpitch = quantize_pitch_binary(tuning, pitch + 60.0, 1.0, 0) - 60.0;
                    pitch = (1.0 - tuning_amount) * pitch + tuning_amount * qpitch;
                    pitch = juce::jmap<float>(pitch, min_pitch_semitones, max_pitch_semitones,
                                              sh - 1, 0);
                    int yb = std::round(pitch);
                    result.setPixelAt(x, yb, pix);
                }
            }
        }
        std::cout << nonblackcount << " non black pixels found\n";
        return result;
    }
    static constexpr double default_middlec_hz = 261.6255653005986;
    double center_frequency = default_middlec_hz;
    double min_pitch_semitones = -36.0;
    double max_pitch_semitones = 60.0f;
    double phase_randomization = 1.0;
    int ambisonics_order = 0;
    int num_out_chans = 0;
    xenakios::Envelope y_to_pitch_map;
    xenakios::Envelope y_to_volume_map;
    void prepare(double sample_rate, int a_ambisonics_order, double outduration,
                 Tunings::Tuning &tuning, double tuning_amount, double risetime, double falltime,
                 double oscmorph)
    {
        if (num_active_oscillators == 0)
            throw std::runtime_error("prepare called before source image set");
        if (y_to_pitch_map.getNumPoints() == 0)
        {
            y_to_pitch_map.addPoint({0.0, 0.0});
            y_to_pitch_map.addPoint({1.0, 1.0});
        }
        if (y_to_volume_map.getNumPoints() == 0)
        {
            std::cout << "filled default y to volume map\n";
            y_to_volume_map.addPoint({0.0, 0.0});
            y_to_volume_map.addPoint({1.0, 0.0});
        }
        ambisonics_order = a_ambisonics_order;
        num_out_chans = ambisonicOrderNumChannels(ambisonics_order);
        std::iota(oscillator_indices.begin(), oscillator_indices.end(), 0);
        out_dur = outduration;
        samplerate = sample_rate;
        std::uniform_real_distribution<float> phasedist{0.0f, 1.0f};
        std::uniform_real_distribution<float> azimuthdist{-180.0f, 180.0f};
        for (int i = 0; i < num_active_oscillators; ++i)
        {
            double oscnorm = juce::jmap<double>(i, 0, num_active_oscillators - 1, 1.0, 0.0);
            oscnorm = y_to_pitch_map.getValueAtPosition(oscnorm);
            oscnorm = std::clamp(oscnorm, 0.0, 1.0);
            double pitch =
                juce::jmap<double>(oscnorm, 0.0, 1.0, min_pitch_semitones, max_pitch_semitones);
            double qpitch = quantize_pitch_binary(tuning, pitch + 60.0, 1.0, 0) - 60.0;
            pitch = (1.0 - tuning_amount) * pitch + tuning_amount * qpitch;
            double hz = center_frequency * std::pow(2.0, 1.0 / 12 * pitch);
            double gaindb = std::clamp(y_to_volume_map.getValueAtPosition(oscnorm), -96.0, 0.0);
            // std::cout << gaindb << " ";
            double gain = juce::Decibels::decibelsToGain(gaindb) * (1.0 / 2);
            oscillators[i].reset(samplerate, hz, gain, phasedist(rng) * phase_randomization,
                                 risetime, falltime, oscmorph);
        }
        std::cout << "\n";
    }
    void process_block(float **__restrict buffer)
    {
        alignas(32) float sumbuf[blocksize][64] = {0.0};
        int outdursamples = out_dur * samplerate;
        int imgcolumn = (double)sourceimage.getWidth() / outdursamples * phase;
        imgcolumn = std::clamp(imgcolumn, 0, sourceimage.getWidth() - 1);
        phase += blocksize;
        std::for_each(oscillator_indices.begin(), oscillator_indices.end(), [&](std::size_t j) {
            float gain = sourceimage.getPixelAt(imgcolumn, j).getBrightness();
            gain = gain * gain;
            float oscmorph = oscwave_image.getPixelAt(imgcolumn, j).getBrightness();
            oscmorph = 0.5 - oscmorph * 0.5;
            oscillators[j].process_block_to_owned_buffer(gain, oscmorph);
            if (!oscillators[j].rendered_silence)
            {
                float azimuth = azimuth_image.getPixelAt(imgcolumn, j).getBrightness();
                azimuth = juce::jmap<float>(azimuth, 0.0f, 1.0f, -180.0f, 180.0f);
                azimuth = degreesToRadians(azimuth);
                float x, y, z;
                sphericalToCartesian(azimuth, 0.0f, x, y, z);
                alignas(32) float updatedcoeffs[64];
                if (ambisonics_order == 1)
                    SHEval1(x, y, z, updatedcoeffs);
                if (ambisonics_order == 2)
                    SHEval2(x, y, z, updatedcoeffs);
                if (ambisonics_order == 3)
                    SHEval3(x, y, z, updatedcoeffs);
                if (ambisonics_order == 4)
                    SHEval4(x, y, z, updatedcoeffs);
                if (ambisonics_order == 5)
                    SHEval5(x, y, z, updatedcoeffs);
                for (int ch = 0; ch < 64; ++ch)
                    updatedcoeffs[ch] *= n3d2sn3d[ch];
                float *__restrict acoefs = oscillators[j].ambicoeffs;
                float *__restrict vobuf = oscillators[j].output_buffer;
                float vgain = oscillators[j].outgain;
                for (int ch = 0; ch < num_out_chans; ++ch)
                {
                    float step = (updatedcoeffs[ch] - acoefs[ch]) / blocksize;
                    float a = acoefs[ch];
                    for (int i = 0; i < blocksize; ++i)
                    {
                        vobuf[(ch + 1) * blocksize + i] = vobuf[i] * a * vgain;
                        a += step;
                    }
                }
                for (int ch = 0; ch < num_out_chans; ++ch)
                {
                    acoefs[ch] = updatedcoeffs[ch];
                }
            }
        });
        for (int i = 0; i < blocksize; ++i)
            for (int ch = 0; ch < num_out_chans; ++ch)
                buffer[ch][i] = 0.0f;
        const float attengain = 1.0 / 8.0;
        for (int j = 0; j < oscillators.size(); ++j)
        {
            if (!oscillators[j].rendered_silence)
            {
                for (int ch = 0; ch < num_out_chans; ++ch)
                    for (int i = 0; i < blocksize; ++i)
                    {
                        buffer[ch][i] +=
                            attengain * oscillators[j].output_buffer[(ch + 1) * blocksize + i];
                    }
            }
        }
    }
    ImageSynth() {}
};

inline xenakios::Envelope envelope_from_value(choc::value::ValueView state)
{
    xenakios::Envelope result;
    for (int i = 0; i < state.size(); ++i)
    {
        double x = state[i]["x"].getWithDefault(0.0);
        double y = state[i]["y"].getWithDefault(0.0);
        xenakios::EnvelopePoint pt{x, y};
        result.addPoint(pt);
    }
    return result;
}

inline void render_image_synth(choc::value::ValueView state)
{
    double outdur = std::clamp(state["output_duration"].getWithDefault(1.0), 1.0, 120.0);
    double samplerate = state["samplerate"].getWithDefault(44100.0);
    int amborder = std::clamp(state["ambisonics_order"].getWithDefault(3), 1, 5);
    unsigned int numoutchans = ambisonicOrderNumChannels(amborder);
    std::string outfilename = state["output_filename"].getWithDefault("");
    std::string vol_image = state["volume_image"].getWithDefault("");
    std::string azi_image = state["azimuth_image"].getWithDefault("");
    std::string owave_image = state["oscwave_image"].getWithDefault("");
    double risetime = std::clamp(state["envelope_attack"].getWithDefault(0.01), 0.001, 1.0);
    double falltime = std::clamp(state["envelope_release"].getWithDefault(0.01), 0.001, 1.0);
    double tuning_amount = std::clamp(state["tuning_amount"].getWithDefault(0.00), 0.0, 1.0);
    double oscmorph = std::clamp(state["oscillator_morph"].getWithDefault(0.5), 0.0, 1.0);
    juce::ScopedJuceInitialiser_GUI gui_init;
    auto syn = std::make_unique<ImageSynth>();
    syn->center_frequency = std::clamp(
        state["center_frequency"].getWithDefault(ImageSynth::default_middlec_hz), 100.0, 600.0);
    syn->min_pitch_semitones =
        std::clamp(state["min_pitch_semitones"].getWithDefault(-36.0), -48.0, 72.0);
    syn->max_pitch_semitones =
        std::clamp(state["max_pitch_semitones"].getWithDefault(60.0), -48.0, 72.0);
    if (syn->min_pitch_semitones > syn->max_pitch_semitones)
        std::swap(syn->min_pitch_semitones, syn->max_pitch_semitones);
    if (std::abs(syn->max_pitch_semitones - syn->min_pitch_semitones) < 1.00)
        syn->max_pitch_semitones += 1.0;
    syn->phase_randomization =
        std::clamp(state["phase_randomization"].getWithDefault(1.0), 0.0, 1.0);
    if (state.hasObjectMember("y_to_pitch_mapping"))
    {
        auto ytopitchmap = state["y_to_pitch_mapping"];
        syn->y_to_pitch_map = envelope_from_value(ytopitchmap);
    }
    if (state.hasObjectMember("y_to_volume_mapping"))
    {
        auto ytovolhmap = state["y_to_volume_mapping"];
        syn->y_to_volume_map = envelope_from_value(ytovolhmap);
    }
    tuning_amount = std::clamp(tuning_amount, 0.0, 1.0);
    double sr = std::clamp(samplerate, 22050.0, 96000.0);
    double outlenseconds = std::clamp(outdur, 1.0, 60.0);
    risetime = std::clamp(risetime, 0.001, 1.0);
    falltime = std::clamp(falltime, 0.001, 1.0);
    int outlensamples = outlenseconds * sr;
    std::string sclfile = state["scl_tuning"].getWithDefault("");
    Tunings::Tuning tuning = Tunings::evenTemperament12NoteScale();
    if (!sclfile.empty())
    {
        auto scale = Tunings::readSCLFile(sclfile);
        tuning = Tunings::Tuning(scale);
    }
    syn->load_image_from_file(vol_image, ImageSynth::IT_VOLUME);
    syn->load_image_from_file(azi_image, ImageSynth::IT_AZIMUTH);
    syn->load_image_from_file(owave_image, ImageSynth::IT_OSCWAVE);
    syn->prepare(sr, amborder, outlenseconds, tuning, tuning_amount, risetime, falltime, oscmorph);
    if (state.hasObjectMember("spectrogram_filename"))
    {
        std::string fn = state["spectrogram_filename"].getWithDefault("");
        if (fn.empty())
            return;
        auto img = syn->generate_quasi_spectrogram(tuning, tuning_amount);
        juce::PNGImageFormat format;
        juce::File outfile(fn);
        outfile.deleteFile();
        auto ostream = outfile.createOutputStream();
        format.writeImageToStream(img, *ostream);
        return;
    }
    choc::buffer::ChannelArrayBuffer<float> outbuffer{numoutchans, ImageSynth::blocksize};
    choc::audio::AudioFileProperties props;
    props.numChannels = numoutchans;
    props.sampleRate = sr;
    props.bitDepth = choc::audio::BitDepth::float32;
    choc::audio::WAVAudioFileFormat<true> wavformat;
    auto writer = wavformat.createWriter(outfilename, props);
    double benchmarkaccum = 0.0;
    int benchcounter = 0;
    int outcounter = 0;
    juce::ScopedNoDenormals nodenomarmals;
    auto start = std::chrono::high_resolution_clock::now();
    while (outcounter < outlensamples)
    {
        if (outcounter / ImageSynth::blocksize % 512 == 0)
        {
            std::cout << 100.0 / outlensamples * outcounter << "%\r";
        }

        syn->process_block((float **)outbuffer.getView().data.channels);
        writer->appendFrames(outbuffer.getView());
        outcounter += ImageSynth::blocksize;
    }
    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::microseconds>(end - start);
    std::cout << "\n";
    double rtratio = outlenseconds / (duration.count() / 1000000.0);
    std::cout << "render took " << duration.count() / 1000000.0 << " seconds, " << rtratio
              << "x realtime\n";
}

inline void render_image_synth_json_settings(std::string jsonpath)
{
    try
    {
        auto json = choc::file::loadFileAsString(jsonpath);
        auto state = choc::json::parse(json);
        render_image_synth(state);
    }
    catch (std::exception &e)
    {
        std::cout << e.what() << "\n";
    }
}

int main(int argc, char **argv)
{
    if (argc >= 2)
    {
        render_image_synth_json_settings(argv[1]);
        return 0;
    }

    // test_juce_file_native_handle();
    // test_spectral_descriptors();
}
