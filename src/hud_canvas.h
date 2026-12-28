#pragma once

#include <cstdint>
#include <memory>
#include <vector>

namespace viewexer {

enum HudFontFlags : int {
    HUD_FONT_REGULAR = 0,
    HUD_FONT_BOLD = 1 << 0,
};

enum HudCornerFlags : int {
    HUD_CORNER_NONE = 0,
    HUD_CORNER_TOP_LEFT = 1 << 0,
    HUD_CORNER_TOP_RIGHT = 1 << 1,
    HUD_CORNER_BOTTOM_RIGHT = 1 << 2,
    HUD_CORNER_BOTTOM_LEFT = 1 << 3,
    HUD_CORNER_ALL = 15,
};

class HudGraphicsContext {
public:
    HudGraphicsContext();
    ~HudGraphicsContext();

    HudGraphicsContext(const HudGraphicsContext&) = delete;
    HudGraphicsContext& operator=(const HudGraphicsContext&) = delete;

    bool init();
    void shutdown();
    bool ready() const;

    float measure_text(int font_flags, float font_size, const char* utf8, int len) const;

    struct Impl;
    Impl* impl() const { return impl_.get(); }

private:
    std::unique_ptr<Impl> impl_;
};

class HudCanvas {
public:
    explicit HudCanvas(HudGraphicsContext* ctx);
    ~HudCanvas();

    HudCanvas(const HudCanvas&) = delete;
    HudCanvas& operator=(const HudCanvas&) = delete;

    bool begin_frame(int width, int height);
    void end_frame();
    void clear();

    void set_clip(int x, int y, int w, int h);
    void set_font(int font_flags);

    void fill_rect(float x, float y, float w, float h, const float rgba[4]);
    void frame_rect(float x, float y, float w, float h, float thickness, const float rgba[4]);
    void round_rect(float x, float y, float w, float h, float radius, const float rgba[4]);
    void line(float x1, float y1, float x2, float y2, float width, const float rgba[4]);

    void rounded_box(float x, float y, float w, float h,
                     float radius, int corners,
                     const float inner_top[4], const float inner_bottom[4],
                     const float outline[4], float outline_width);

    void draw_text(float x, float y_baseline, const char* utf8, int len,
                   float font_size, const float rgba[4]);

    void draw_centered_text(float rx, float ry, float rw, float rh,
                            const char* utf8, int len,
                            int font_flags, float font_size,
                            const float rgba[4], float x_offset = 0.0f);

    const uint32_t* pixels() const { return pixels_.empty() ? nullptr : pixels_.data(); }
    int width() const { return width_; }
    int height() const { return height_; }

private:
    bool ensure_target(int width, int height);

    HudGraphicsContext* ctx_ = nullptr;
    struct Impl;
    std::unique_ptr<Impl> impl_;

    int width_ = 0;
    int height_ = 0;
    int font_flags_ = HUD_FONT_REGULAR;
    bool drawing_ = false;
    bool clip_active_ = false;
    std::vector<uint32_t> pixels_;
};

} // namespace viewexer
