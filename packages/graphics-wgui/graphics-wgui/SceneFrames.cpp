#include "SceneFrames.hpp"

#include <cstring>
#include <wgpu/CommandList.hpp>

SceneFrames::SceneFrames(Wgpu::Device& device, Viewport& viewport)
    : device_(device), viewport_(viewport),
      render_(device, std::make_unique<TextureTarget>(device, viewport.scene().layout().colorFormat())),
      target_(static_cast<TextureTarget*>(&render_.target())) {
    render_.setViewports({&viewport});
}

void SceneFrames::syncTargetSize() {
    const auto cap = viewport_.capture();
    const bool lock = cap && cap->size && cap->size->x > 0 && cap->size->y > 0;
    const glm::uvec2 desired = lock ? *cap->size : areaSize_;
    locked_ = lock;
    if (desired == target_->size()) return;
    target_->resize(desired);
    if (ring_) ring_->resize(desired);
    ++epoch_;
    ready_ = false;
    fresh_ = true;
}

// Wgui sizes a source on every (re)opened stream: a frame drawn before, of an earlier size or an earlier showing, is
// not handed out.
void SceneFrames::resize(uint32_t width, uint32_t height) {
    areaSize_ = {width, height};
    syncTargetSize();
}

void SceneFrames::pointer(float x, float y) { render_.cursor() = {x, y}; }

// Whether this tick's frame goes in a shared buffer: the page takes them, `delivery` allows, the OS and device can.
// Read every tick, so a change of `delivery` takes effect on the next frame.
bool SceneFrames::sharing() {
    if (!offered_ || unshareable_ || delivery != "shared") return false;
    if (!ring_) {
        ring_ = SharedRing::create(device_);
        if (!ring_) return !(unshareable_ = true);
        ring_->resize(target_->size());
    }
    return true;
}

// A new path drops what the old one left (a readback in flight, a ready frame, shared buffers), and its first frame
// comes in the same tick, as on a (re)opened stream.
void SceneFrames::switchPath(bool shared) {
    shared_ = shared;
    if (!shared) ring_.reset();
    ++epoch_;
    ready_ = false;
    fresh_ = true;
    handed_.clear();
}

bool SceneFrames::share(bool enable) {
    offered_ = enable;
    return sharing();
}

void SceneFrames::released(uint32_t buffer) {
    if (ring_) ring_->released(buffer);
}

void SceneFrames::count(Clock::time_point now) {
    everHanded_ = true;
    constexpr auto Window = std::chrono::milliseconds(250);
    handed_.push_back(now);
    while (handed_.size() > 2 && now - handed_.front() > Window) handed_.pop_front();
    if (handed_.size() >= 2) {
        const double dt = std::chrono::duration<double>(now - handed_.front()).count();
        if (dt > 0.0) fps = double(handed_.size() - 1) / dt;
    }
}

// The rendered texture into a free shared buffer on the GPU; the frame is handed once its fence is signaled.
FrameSourceAPI::Frame SceneFrames::tickShared(bool draw) {
    const auto now = Clock::now();
    const auto push = [&] {
        render_.frame(0);
        if (auto* texture = target_->texture(); texture && ring_->push(*texture, uint64_t(drawn) + 1)) ++drawn;
    };
    const bool syncFirst = fresh_ && !everHanded_;
    if (draw && fresh_ && !ring_->hasDrawing()) push();
    auto frame = ring_->ready(syncFirst ? 50 : (fresh_ ? 4 : 0));
    if (!frame) {
        if (draw && !fresh_) push();
        return {};
    }
    fresh_ = false;
    count(now);
    if (draw) push();
    frame->contain = locked_;
    return *frame;
}

FrameSourceAPI::Frame SceneFrames::tick(bool draw) {
    device_.serve();
    syncTargetSize();
    if (const bool shared = sharing(); shared != shared_) switchPath(shared);
    if (shared_) {
        auto frame = tickShared(draw);
        if (!ring_->failed()) return frame;
        // No shared buffers on this machine after all: copied from this tick on, the first frame without a delay.
        unshareable_ = true;
        switchPath(false);
    }
    const auto now = Clock::now();
    // Wait synchronously only for the very first frame before any picture was shown.
    if (draw && fresh_ && !everHanded_) {
        finish();
        this->draw(now);
        finish();
    }
    Frame frame;
    if (ready_) {
        ready_ = false;
        fresh_ = false;
        frame = {.pixels = pixels_, .width = size_.x, .height = size_.y, .number = uint64_t(drawn), .contain = locked_};
        count(now);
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
    return !inFlight_ && (!ring_ || ring_->idle());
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
