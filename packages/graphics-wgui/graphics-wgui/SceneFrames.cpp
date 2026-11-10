#include "SceneFrames.hpp"

#include <cstring>
#include <wgpu/CommandList.hpp>

SceneFrames::SceneFrames(Wgpu::Device& device, Viewport& viewport)
    : device_(device),
      render_(device, std::make_unique<TextureTarget>(device, viewport.scene().layout().colorFormat())),
      target_(static_cast<TextureTarget*>(&render_.target())) {
    render_.setViewports({&viewport});
}

// Wgui sizes a source on every (re)opened stream: a frame drawn before, of an earlier size or an earlier showing, is
// not handed out.
void SceneFrames::resize(uint32_t width, uint32_t height) {
    target_->resize({width, height});
    ++epoch_;
    ready_ = false;
    fresh_ = true;
}

void SceneFrames::pointer(float x, float y) { render_.cursor() = {x, y}; }

FrameSourceAPI::Frame SceneFrames::tick(bool draw) {
    device_.serve();
    const auto now = Clock::now();
    // The first frame of a (re)opened stream is drawn and read back within this tick: until it comes the page shows
    // a picture from before, so a tick of delay is a visible jump.
    if (draw && fresh_) {
        finish();
        this->draw(now);
        finish();
    }
    Frame frame;
    if (ready_) {
        ready_ = false;
        fresh_ = false;
        frame = {pixels_, size_.x, size_.y, uint64_t(drawn)};
        ++handed_;
        if (now - second_ >= std::chrono::seconds(1)) {
            fps = handed_ / std::chrono::duration<double>(now - second_).count();
            second_ = now;
            handed_ = 0;
        }
    }
    if (draw && !inFlight_) this->draw(now);
    return frame;
}

void SceneFrames::finish() {
    while (inFlight_) {
        device_.wait();
        device_.serve();
    }
}

bool SceneFrames::idle() const {
    device_.serve();
    return !inFlight_;
}

void SceneFrames::draw(Clock::time_point now) {
    const glm::uvec2 size = target_->size();
    if (!size.x || !size.y) return;
    render_.frame(0);
    Wgpu::Texture* texture = target_->texture();
    if (!texture) return;

    constexpr uint32_t Align = Wgpu::CommandList::RowAlignment;
    const uint32_t row = (size.x * 4 + Align - 1) / Align * Align;
    const uint64_t bytes = uint64_t(row) * size.y;
    if (!staging_ || staging_->size() < bytes)
        staging_ = std::make_unique<Wgpu::Buffer>(
            device_, Wgpu::BufferDesc{.size = bytes,
                                      .usage = Wgpu::BufferUsage::MapRead | Wgpu::BufferUsage::CopyDestination,
                                      .label = "frames/staging"});
    Wgpu::CommandList commands{device_};
    commands.copyTexture(*texture, *staging_, row);
    commands.submit();

    inFlight_ = true;
    device_.mapReadAsync(
        *staging_, bytes,
        [this, size, row, now, epoch = epoch_](std::span<const std::byte> data) {
            if (epoch != epoch_) return;
            const size_t packed = size_t(size.x) * 4;
            pixels_.resize(packed * size.y);
            for (uint32_t y = 0; y < size.y; ++y)
                std::memcpy(pixels_.data() + y * packed, data.data() + size_t(y) * row, packed);
            size_ = size;
            ++drawn;
            frameMs = std::chrono::duration<double, std::milli>(Clock::now() - now).count();
            ready_ = true;
        },
        [this](std::exception_ptr) { inFlight_ = false; });
}
