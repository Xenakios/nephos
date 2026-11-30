#pragma once
// #include "common.hpp"

namespace rack
{
namespace math
{
/** Linearly interpolates an array `p` with index `x`.
The array at `p` must be at least length `floor(x) + 2`.
*/
/** Linearly interpolates between `a` and `b`, from `p = 0` to `p = 1`.
 */
inline float crossfade(float a, float b, float p) { return a + (b - a) * p; }

inline float interpolateLinear(const float *p, float x)
{
    int xi = x;
    float xf = x - xi;
    return crossfade(p[xi], p[xi + 1], xf);
}

} // namespace math
namespace dsp
{

/** Computes the minimum-phase bandlimited step (MinBLEP)
z: number of zero-crossings
o: oversample factor
output: must be length `2 * z * o`.
https://www.cs.cmu.edu/~eli/papers/icmc01-hardsync.pdf
*/
void minBlepImpulse(int z, int o, float *output);

template <typename T> inline T blackmanHarris(T p)
{
    return +T(0.35875) - T(0.48829) * std::cos(T(2 * M_PI) * p) +
           T(0.14128) * std::cos(T(4 * M_PI) * p) - T(0.01168) * std::cos(T(6 * M_PI) * p);
}
/** Simple radix-2 Cooley-Tukey FFT. n must be a power of 2. */
template <typename T> void fft(std::complex<T> *x, int n, bool inverse = false)
{
    // Bit reversal permutation
    for (int i = 1, j = 0; i < n; i++)
    {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(x[i], x[j]);
    }

    // Cooley-Tukey butterflies
    for (int len = 2; len <= n; len <<= 1)
    {
        T ang = (inverse ? 1 : -1) * 2 * M_PI / len;
        std::complex<T> wn(std::cos(ang), std::sin(ang));
        for (int i = 0; i < n; i += len)
        {
            std::complex<T> w(1);
            for (int j = 0; j < len / 2; j++)
            {
                std::complex<T> u = x[i + j];
                std::complex<T> v = x[i + j + len / 2] * w;
                x[i + j] = u + v;
                x[i + j + len / 2] = u - v;
                w *= wn;
            }
        }
    }

    if (inverse)
    {
        for (int i = 0; i < n; i++)
            x[i] /= T(n);
    }
}
/** Computes the minimum-phase bandlimited step (minBLEP), an impulse step response that rises from
0 to 1. Z: number of zero-crossings on each side of the original symmetric sync signal O: oversample
factor output: must be length `(2 * Z) * O`.

Algorithm from "Hard Sync Without Aliasing" by Eli Brandt (2001).
https://www.cs.cmu.edu/~eli/papers/icmc01-hardsync.pdf
*/
inline void minBlepImpulse(int z, int o, float *output)
{
    // Symmetric sinc impulse with `z` zero-crossings on each side
    int n = 2 * z * o;
    std::complex<double> *x = new std::complex<double>[n];
    for (int i = 0; i < n; i++)
    {
        double p = (double)i / o - z;
        x[i] = (p == 0.0) ? 1.0 : std::sin(M_PI * p) / (M_PI * p);
    }

    // Apply window
    for (int i = 0; i < n; i++)
    {
        x[i] *= blackmanHarris(i / (double)(n - 1));
    }

#if 1
    // Reconstruct impulse response with minimum phase
    fft(x, n);

    // Take log of magnitude and set phase to zero.
    // Limit frequency bin to e^-10
    for (int i = 0; i < n; i++)
    {
        x[i] = std::log(std::abs(x[i]));
    }

    // Transform to cepstral domain.
    fft(x, n, true);

    // Apply minimum-phase window in cepstral domain
    // Double positive quefrencies, zero negative quefrencies
    for (int i = 1; i < n / 2; i++)
    {
        x[i] *= 2.0;
    }
    for (int i = n / 2; i < n; i++)
    {
        x[i] = 0.0;
    }

    // Transform back to frequency domain
    fft(x, n);

    // Take complex exponential of each bin
    for (int i = 0; i < n; i++)
    {
        x[i] = std::exp(x[i]);
    }

    // Transform to time domain
    fft(x, n, true);
#endif

    // Integrate. First sample x[0] should be 0.
    double total = 0.0;
    for (int i = 0; i < n; i++)
    {
        output[i] = total;
        total += x[i].real() / o;
    }

    // Renormalize so last virtual sample x[n] should be exactly 1
    for (int i = 0; i < n; i++)
    {
        output[i] /= total;
    }

    delete[] x;
}

template <int Z, int O, typename T = float> struct MinBlepGenerator
{
    T buf[2 * Z] = {};
    int pos = 0;
    float impulse[2 * Z * O + 1];

    MinBlepGenerator()
    {
        minBlepImpulse(Z, O, impulse);
        impulse[2 * Z * O] = 1.f;
    }

    /** Places a discontinuity with magnitude `x` at -1 < p <= 0 relative to the current frame */
    void insertDiscontinuity(float p, T x)
    {
        if (!(-1 < p && p <= 0))
            return;
        for (int j = 0; j < 2 * Z; j++)
        {
            float minBlepIndex = ((float)j - p) * O;
            int index = (pos + j) % (2 * Z);
            buf[index] += x * (-1.f + math::interpolateLinear(impulse, minBlepIndex));
        }
    }

    T process()
    {
        T v = buf[pos];
        buf[pos] = T(0);
        pos = (pos + 1) % (2 * Z);
        return v;
    }
};

} // namespace dsp
} // namespace rack
