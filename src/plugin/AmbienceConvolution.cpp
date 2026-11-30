#include "AmbienceConvolution.h"
#include "chowdsp_fft.h"
#include <vector>
#include <array>

#include <juce_cryptography/juce_cryptography.h>
#include <algorithm>
#include <cmath>
#include <limits>
#if defined(__SSE2__) || defined(_M_AMD64) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace bsl {
namespace {
#if defined(__SSE2__) || defined(_M_AMD64) || defined(_M_X64)
// Fixed-size SSE real-spectrum kernel, preserving the backend arithmetic order.
// Only selected for a 32-point transform with the SSE storage layout.
void convolve32(void*, const float* a, const float* b, float* output, float scale)
{
    const float dc = output[0] + a[0] * b[0] * scale;
    const float nyquist = output[4] + a[4] * b[4] * scale;
    const auto scaling = _mm_set1_ps(scale);
    for (int i = 0; i < 32; i += 8)
    {
        const auto ar = _mm_load_ps(a + i), ai = _mm_load_ps(a + i + 4);
        const auto br = _mm_load_ps(b + i), bi = _mm_load_ps(b + i + 4);
        const auto real = _mm_sub_ps(_mm_mul_ps(ar, br), _mm_mul_ps(ai, bi));
        const auto imag = _mm_add_ps(_mm_mul_ps(ai, br), _mm_mul_ps(ar, bi));
        _mm_store_ps(output + i, _mm_add_ps(_mm_load_ps(output + i), _mm_mul_ps(real, scaling)));
        _mm_store_ps(output + i + 4, _mm_add_ps(_mm_load_ps(output + i + 4), _mm_mul_ps(imag, scaling)));
    }
    output[0] = dc;
    output[4] = nyquist;
}
#endif

juce::AudioBuffer<float> readResponse(const juce::File& file, const char* hash, int frames, double sourceRate = 48000.0)
{
    juce::MemoryBlock bytes;
    if (file.getSize() > 1024 * 1024 || !file.loadFileAsData(bytes)
        || juce::SHA256(bytes).toHexString() != hash)
        return {};
    juce::WavAudioFormat format;
    std::unique_ptr<juce::AudioFormatReader> reader(format.createReaderFor(
        new juce::MemoryInputStream(bytes, true), true));
    if (!reader || reader->numChannels != 2 || reader->sampleRate != sourceRate
        || reader->lengthInSamples != frames)
        return {};
    juce::AudioBuffer<float> result(2, frames);
    if (!reader->read(&result, 0, frames, 0, true, true))
        return {};
    return result;
}

bool validResponse(const juce::AudioBuffer<float>& response)
{
    if (response.getNumChannels() != 2 || response.getNumSamples() <= 0)
        return false;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < response.getNumSamples(); ++i)
            if (!std::isfinite(response.getSample(ch, i)))
                return false;
    return true;
}
} // namespace

// Uniform partitions preserve the reference FFT accumulation order. Storage is
// allocated only during preparation; partial callbacks reuse the current block.
class AmbienceConvolution::UniformConvolution
{
    struct Buffer {
        struct Delete { void operator()(float* p) const noexcept { ::operator delete[](p, std::align_val_t {64}); } };
        int size;
        std::unique_ptr<float[], Delete> values;
        explicit Buffer(int n) : size(n), values(static_cast<float*>(
            ::operator new[](static_cast<std::size_t>(n) * sizeof(float), std::align_val_t {64}))) { clear(); }
        Buffer(const Buffer& other) : Buffer(other.size) { std::copy_n(other.values.get(), size, data()); }
        Buffer(Buffer&&) noexcept = default;
        float* data() noexcept { return values.get(); }
        void clear() noexcept { std::fill_n(data(), size, 0.0f); }
    };
    struct Channel {
        std::vector<Buffer> spectra, history;
        Buffer input, work, tail, product, output, overlap;
        int offset = 0, slot = 0;
        Channel(int size, int parts, int rings)
            : spectra(static_cast<std::size_t>(parts), Buffer(size)),
              history(static_cast<std::size_t>(rings), Buffer(size)),
              input(size), work(size), tail(size), product(size), output(size), overlap(size) {}
    };
public:
    UniformConvolution(const juce::AudioBuffer<float>& response, std::size_t maximumBlockSize)
    {
        // The FFT backend's smallest real transform is 32 samples.
        block_ = 8;
        while (static_cast<std::size_t>(block_) < maximumBlockSize && block_ < (1 << 20))
            block_ *= 2;
        size_ = block_ * (block_ <= 128 ? 4 : 2);
        stride_ = (size_ - block_) / block_;
        parts_ = response.getNumSamples() / (size_ - block_) + 1;
        rings_ = parts_ * stride_;
        setup_ = chowdsp::fft::fft_new_setup(size_, chowdsp::fft::FFT_REAL, true);
        if (!setup_) return;
#if defined(__SSE2__) || defined(_M_AMD64) || defined(_M_X64)
        if (size_ == 32 && chowdsp::fft::fft_simd_width_bytes(setup_) == 16)
            convolve_ = convolve32;
#endif
        for (int ch = 0; ch < 2; ++ch)
        {
            channels_[ch] = std::make_unique<Channel>(size_, parts_, rings_);
            auto& c = *channels_[ch];
            for (int k = 0; k < parts_; ++k)
            {
                c.input.clear();
                const int start = k * (size_ - block_);
                const int count = std::min(size_ - block_, response.getNumSamples() - start);
                if (count > 0) std::copy_n(response.getReadPointer(ch) + start, count, c.input.data());
                chowdsp::fft::fft_transform_unordered(setup_, c.input.data(),
                    c.spectra[static_cast<std::size_t>(k)].data(), c.work.data(), chowdsp::fft::FFT_FORWARD);
            }
        }
        reset();
    }
    ~UniformConvolution() { if (setup_) chowdsp::fft::fft_destroy_setup(setup_); }
    bool available() const noexcept { return setup_ != nullptr; }
    void reset() noexcept
    {
        for (auto& ptr : channels_) if (ptr)
        {
            auto& c = *ptr;
            for (auto& h : c.history) h.clear();
            c.input.clear(); c.tail.clear(); c.overlap.clear();
            c.offset = c.slot = 0;
        }
    }
    void process(float* left, float* right, std::size_t frames) noexcept
    {
        float* outputs[] { left, right };
        for (int ch = 0; ch < 2; ++ch)
        {
            auto& c = *channels_[ch];
            std::size_t position = 0;
            while (position < frames)
            {
                const int count = static_cast<int>(std::min(frames - position,
                    static_cast<std::size_t>(block_ - c.offset)));
                std::copy_n(outputs[ch] + position, count, c.input.data() + c.offset);
                chowdsp::fft::fft_transform_unordered(setup_, c.input.data(),
                    c.history[static_cast<std::size_t>(c.slot)].data(), c.work.data(), chowdsp::fft::FFT_FORWARD);
                if (c.offset == 0)
                {
                    c.tail.clear();
                    for (int k = 1; k < parts_; ++k)
                        convolve_(setup_,
                            c.history[static_cast<std::size_t>((c.slot + stride_ * k) % rings_)].data(),
                            c.spectra[static_cast<std::size_t>(k)].data(), c.tail.data(), 1.0f / static_cast<float>(size_));
                }
                std::copy_n(c.tail.data(), size_, c.product.data());
                convolve_(setup_, c.history[static_cast<std::size_t>(c.slot)].data(),
                    c.spectra[0].data(), c.product.data(), 1.0f / static_cast<float>(size_));
                chowdsp::fft::fft_transform_unordered(setup_, c.product.data(), c.output.data(),
                    c.work.data(), chowdsp::fft::FFT_BACKWARD);
                for (int i = 0; i < count; ++i)
                    outputs[ch][position + static_cast<std::size_t>(i)] =
                        c.output.data()[c.offset + i] + c.overlap.data()[c.offset + i];
                c.offset += count;
                position += static_cast<std::size_t>(count);
                if (c.offset == block_)
                {
                    for (int i = block_; i < size_ - block_; ++i) c.output.data()[i] += c.overlap.data()[i];
                    std::copy_n(c.output.data() + block_, size_ - block_, c.overlap.data());
                    c.input.clear();
                    c.offset = 0;
                    c.slot = (c.slot + rings_ - 1) % rings_;
                }
            }
        }
    }
private:
    int block_ = 0, size_ = 0, stride_ = 0, parts_ = 0, rings_ = 0;
    void* setup_ = nullptr;
    decltype(&chowdsp::fft::fft_convolve_unordered) convolve_ = chowdsp::fft::fft_convolve_unordered;
    std::array<std::unique_ptr<Channel>, 2> channels_;
};

AmbienceConvolution::AmbienceConvolution() = default;
AmbienceConvolution::~AmbienceConvolution() = default;

bool AmbienceConvolution::prepareFromFactory(const juce::File& directory, double sampleRate,
                                             std::size_t maximumBlockSize)
{
    auto room = readResponse(directory.getChildFile("Room.wav"),
        "f32926b50f9f140ee66ad5ba6002c3d2cf545a52d675234db05f744065407dcc", 18892);
    auto plate = readResponse(directory.getChildFile("Plate.wav"),
        "207fe7ae2e07ae3905c1d1c6accf46dfb4f10efee31d431073c7afd5a7b37872", 101808);
    prepare(std::move(room), std::move(plate), 48000.0, sampleRate, maximumBlockSize);
    return isAvailable();
}

juce::AudioBuffer<float> AmbienceConvolution::loadDriveResponse(const juce::File& directory,
                                                              double sampleRate)
{
    const auto response = readResponse(directory.getChildFile("Drive.wav"),
        "34f70f831ddef41e7d287beaa80adbae97d07df963e9fc55567f7f51aa340339", 32, 96000.0);
    return prepareResponse(response, 96000.0, sampleRate);
}

juce::AudioBuffer<float> AmbienceConvolution::prepareResponse(
    const juce::AudioBuffer<float>& source, double sourceRate, double sampleRate)
{
    if (!validResponse(source) || !std::isfinite(sourceRate) || sourceRate <= 0.0
        || !std::isfinite(sampleRate) || sampleRate <= 0.0)
        return {};
    const double requestedLength = std::max(1.0, std::nearbyint(
        static_cast<double>(source.getNumSamples()) * sampleRate / sourceRate));
    if (!std::isfinite(requestedLength)
        || requestedLength > static_cast<double>(std::numeric_limits<int>::max() - 200))
        return {};
    const auto length = static_cast<int>(requestedLength);
    juce::AudioBuffer<float> result(2, length);
    if (sourceRate == sampleRate)
    {
        for (int ch = 0; ch < 2; ++ch)
            result.copyFrom(ch, 0, source, ch, 0, length);
    }
    else
    {
        result.clear();
        const double ratio = sampleRate / sourceRate;
        // Native d427e0: unwindowed sinc, offsets -200..200, truncation
        // toward zero for source indices. Keep accumulation in float.
        // The native downsample filter touches a deep-copied temporary, while
        // sinc reads the owned source (d43f5e -> d41bb0 -> d427e0/cef3c0).
        // Reproduce that source path without filtering the input here.
        for (int i = 0; i < length; ++i)
        {
            const double position = static_cast<double>(i) / ratio;
            for (int offset = -200; offset <= 200; ++offset)
            {
                const auto index = static_cast<int>(position + static_cast<double>(offset));
                if (index < 0 || index >= source.getNumSamples())
                    continue;
                const double distance = position - static_cast<double>(index);
                const double angle = juce::MathConstants<double>::pi * distance;
                const float weight = static_cast<float>(distance == 0.0 ? 1.0 : std::sin(angle) / angle);
                for (int ch = 0; ch < 2; ++ch)
                    result.addSample(ch, i, weight * source.getSample(ch, index));
            }
        }
    }
    float energy = 0.0f;
    for (int ch = 0; ch < 2; ++ch)
    {
        float sum = 0.0f;
        for (int i = 0; i < length; ++i)
        {
            const float value = result.getSample(ch, i);
            sum += value * value;
        }
        energy = std::max(energy, sum);
    }
    result.applyGain(energy < 1.0e-8f ? 1.0f : 0.125f / std::sqrt(energy));
    return result;
}

void AmbienceConvolution::prepare(juce::AudioBuffer<float> room, juce::AudioBuffer<float> plate,
                                  double sourceRate, double sampleRate,
                                  std::size_t maximumBlockSize)
{
    room = prepareResponse(room, sourceRate, sampleRate);
    plate = prepareResponse(plate, sourceRate, sampleRate);
    roomAvailable_ = validResponse(room);
    plateAvailable_ = validResponse(plate);
    room_.reset();
    if (roomAvailable_)
    {
        room_ = std::make_unique<UniformConvolution>(room, maximumBlockSize);
        roomAvailable_ = room_->available();
    }
    plate_.reset();
    if (plateAvailable_)
    {
        plate_ = std::make_unique<UniformConvolution>(plate, maximumBlockSize);
        plateAvailable_ = plate_->available();
    }
}

void AmbienceConvolution::reset() noexcept
{
    if (roomAvailable_) room_->reset();
    if (plateAvailable_) plate_->reset();
}

void AmbienceConvolution::process(float* roomLeft, float* roomRight, float* plateLeft,
                                  float* plateRight, std::size_t frames) noexcept
{
    const auto run = [frames](auto& convolver, bool available, float* left, float* right) {
        if (!available)
        {
            std::fill_n(left, frames, 0.0f);
            std::fill_n(right, frames, 0.0f);
            return;
        }
        convolver->process(left, right, frames);
    };
    run(room_, roomAvailable_, roomLeft, roomRight);
    run(plate_, plateAvailable_, plateLeft, plateRight);
}
} // namespace bsl
