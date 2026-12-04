#pragma once

struct Gray16Image
{
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint16_t> pixels;
    bool is_valid() const { return width > 0 && height > 0; }

    // unsafe access, ensure yourself the coordinates are within the
    // valid area!
    uint16_t pixel(uint32_t x, uint32_t y) const { return pixels[y * width + x]; }
    // allows negative coordinates
    uint16_t pixel_safe_clamp(int32_t x, int32_t y) const
    {
        x = std::clamp(x, 0, (int)width - 1);
        y = std::clamp(y, 0, (int)height - 1);
        return pixels[y * width + x];
    }
    uint16_t pixel_safe_zero(uint32_t x, uint32_t y) const
    {
        if (x < width && y < height)
            return pixels[y * width + x];
        return 0;
    }
    float normalized(uint32_t x, uint32_t y) const { return pixel(x, y) / 65535.0f; }
    float normalized_safe_zero(uint32_t x, uint32_t y) const
    {
        return pixel_safe_zero(x, y) / 65535.0f;
    }
    void fill_all(uint16_t pix)
    {
        for (uint32_t x = 0; x < width; ++x)
        {
            for (uint32_t y = 0; y < height; ++y)
            {
                pixels[y * width + x] = pix;
            }
        }
    }
    uint16_t max_value() const
    {
        uint16_t maxv = 0;
        for (uint32_t x = 0; x < width; ++x)
        {
            for (uint32_t y = 0; y < height; ++y)
            {
                maxv = std::max(maxv, pixels[y * width + x]);
            }
        }
        return maxv;
    }
    void normalize()
    {
        float maxv = max_value();
        if (maxv > 0)
        {
            float scaler = 65535.0 / maxv;
            for (uint32_t y = 0; y < height; ++y)
                for (uint32_t x = 0; x < width; ++x)
                {

                    pixels[y * width + x] *= scaler;
                }
        }
    }
    Gray16Image rescaled_bilinear(uint32_t target_w, uint32_t target_h) const
    {
        Gray16Image result;
        result.width = target_w;
        result.height = target_h;

        // Nothing to do for degenerate targets
        if (target_w == 0 || target_h == 0)
            return result;

        // Empty source -> empty result
        if (width == 0 || height == 0 || pixels.size() < size_t(width) * height)
            return result;

        // Fast path: identical size
        if (target_w == width && target_h == height)
        {
            result.pixels = pixels;
            return result;
        }

        result.pixels.resize(size_t(target_w) * target_h);

        const double scale_x = static_cast<double>(width) / target_w;
        const double scale_y = static_cast<double>(height) / target_h;

        for (uint32_t dy = 0; dy < target_h; ++dy)
        {
            // Map dst center -> src continuous coordinate
            double sy = (dy + 0.5) * scale_y - 0.5;
            if (sy < 0.0)
                sy = 0.0;

            const uint32_t y0 = static_cast<uint32_t>(sy);
            const uint32_t y1 = std::min(y0 + 1, height - 1);
            const double fy = sy - y0;

            const uint16_t *row0 = pixels.data() + size_t(y0) * width;
            const uint16_t *row1 = pixels.data() + size_t(y1) * width;
            uint16_t *dst = result.pixels.data() + size_t(dy) * target_w;

            for (uint32_t dx = 0; dx < target_w; ++dx)
            {
                double sx = (dx + 0.5) * scale_x - 0.5;
                if (sx < 0.0)
                    sx = 0.0;

                const uint32_t x0 = static_cast<uint32_t>(sx);
                const uint32_t x1 = std::min(x0 + 1, width - 1);
                const double fx = sx - x0;

                const double p00 = row0[x0];
                const double p10 = row0[x1];
                const double p01 = row1[x0];
                const double p11 = row1[x1];

                const double top = p00 + (p10 - p00) * fx;
                const double bot = p01 + (p11 - p01) * fx;
                double v = top + (bot - top) * fy;

                v = std::round(v);
                if (v < 0.0)
                    v = 0.0;
                if (v > 65535.0)
                    v = 65535.0;

                dst[dx] = static_cast<uint16_t>(v);
            }
        }

        return result;
    }
};
