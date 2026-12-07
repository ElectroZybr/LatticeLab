#include "FrameCapture.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <exception>
#include <limits>
#include <stdexcept>

#include <lattice-tools/Exception.hpp>
#include <wgpu/CommandList.hpp>
#include <wgpu/Device.hpp>
#include <wgpu/Resources.hpp>

#include "FrameTarget.hpp"
#include "RenderPass.hpp"
#include "Viewport.hpp"

namespace {
using Error = Lattice::Exception<CapturedFrame>;

PixelFormat pixelFormatFor(Wgpu::TextureFormat format) {
    if (format == Wgpu::TextureFormat::BGRA8Unorm) return PixelFormat::BGRA8;
    if (format == Wgpu::TextureFormat::RGBA8Unorm) return PixelFormat::RGBA8;
    throw Error("FrameCapture only supports BGRA8Unorm and RGBA8Unorm scene color formats");
}
}

struct FrameCapturer::Impl {
    enum class SlotState { Free, PendingMap, InFlight, Ready };

    struct Slot {
        SlotState state = SlotState::Free;
        std::unique_ptr<Wgpu::Buffer> staging;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t row = 0;
        uint64_t bytes = 0;
        uint64_t sequence = 0;
        std::vector<uint8_t> pixels;
        std::exception_ptr error;
    };

    Wgpu::Device& device;
    Wgpu::TextureFormat format;
    PixelFormat pixelFormat;

    TextureTarget target;
    std::unique_ptr<Wgpu::Texture> depth;
    std::unique_ptr<Viewport> viewport;
    Scene* viewportScene = nullptr;

    std::array<Slot, 2> slots;
    std::vector<std::vector<uint8_t>> pool;
    uint64_t nextSequence = 1;
    std::optional<size_t> pendingSlot;

    explicit Impl(Scene& scene)
        : device(scene.layout().device()), format(scene.layout().colorFormat()), pixelFormat(pixelFormatFor(format)),
          target(device, format) {}

    ~Impl() {
        while (!isIdle()) {
            device.wait();
            device.serve();
        }
    }

    bool isIdle() const {
        device.serve();
        return std::ranges::none_of(slots, [](const Slot& slot) {
            return slot.state == SlotState::PendingMap || slot.state == SlotState::InFlight;
        });
    }

    std::optional<size_t> acquireFreeSlot() {
        device.serve();
        for (size_t i = 0; i < slots.size(); ++i)
            if (slots[i].state == SlotState::Free) return i;
        return std::nullopt;
    }

    std::vector<uint8_t> takeBuffer(size_t bytes) {
        if (!pool.empty()) {
            auto buffer = std::move(pool.back());
            pool.pop_back();
            buffer.resize(bytes);
            return buffer;
        }
        return std::vector<uint8_t>(bytes);
    }

    void prepareSlot(size_t index, Wgpu::CommandList& commands, Wgpu::Texture& texture) {
        Slot& slot = slots[index];
        slot.width = texture.width();
        slot.height = texture.height();
        constexpr uint32_t Align = Wgpu::CommandList::RowAlignment;
        slot.row = (slot.width * 4 + Align - 1) / Align * Align;
        slot.bytes = uint64_t(slot.row) * slot.height;
        slot.sequence = nextSequence++;
        slot.error = nullptr;
        if (!slot.staging || slot.staging->size() < slot.bytes) {
            slot.staging = std::make_unique<Wgpu::Buffer>(
                device, Wgpu::BufferDesc{.size = slot.bytes,
                                         .usage = Wgpu::BufferUsage::MapRead | Wgpu::BufferUsage::CopyDestination,
                                         .label = "capture/staging"});
        }
        commands.copyTexture(texture, *slot.staging, slot.row);
        slot.state = SlotState::PendingMap;
        pendingSlot = index;
    }

    void startReadback(size_t index) {
        Slot& slot = slots[index];
        if (slot.state != SlotState::PendingMap) return;
        slot.state = SlotState::InFlight;
        const size_t packed = size_t(slot.width) * 4;
        slot.pixels = takeBuffer(packed * slot.height);
        const uint32_t height = slot.height;
        const uint32_t row = slot.row;
        const uint64_t bytes = slot.bytes;

        device.mapReadAsync(
            *slot.staging, bytes,
            [&slot, packed, height, row, bytes](std::span<const std::byte> data) {
                if (data.size() < bytes) {
                    slot.error = std::make_exception_ptr(Error("Mapped GPU buffer smaller than expected"));
                    return;
                }
                for (uint32_t y = 0; y < height; ++y)
                    std::memcpy(slot.pixels.data() + size_t(y) * packed, data.data() + size_t(y) * row, packed);
            },
            [&slot](std::exception_ptr err) {
                if (err) slot.error = err;
                slot.state = SlotState::Ready;
            });
    }

    std::optional<RawFrame> popOldestReady() {
        device.serve();
        size_t best = slots.size();
        uint64_t minSeq = std::numeric_limits<uint64_t>::max();
        for (size_t i = 0; i < slots.size(); ++i) {
            if (slots[i].state == SlotState::Ready && slots[i].sequence < minSeq) {
                minSeq = slots[i].sequence;
                best = i;
            }
        }
        if (best == slots.size()) return std::nullopt;
        // Preserve strict FIFO ordering: wait until no earlier sequence number is still PendingMap/InFlight.
        for (const Slot& slot : slots) {
            if ((slot.state == SlotState::PendingMap || slot.state == SlotState::InFlight) && slot.sequence < minSeq)
                return std::nullopt;
        }
        Slot& slot = slots[best];
        std::exception_ptr err = std::exchange(slot.error, nullptr);
        RawFrame frame{slot.width, slot.height, pixelFormat, std::move(slot.pixels)};
        slot.state = SlotState::Free;
        if (err) std::rethrow_exception(err);
        return frame;
    }
};

FrameCapturer::FrameCapturer(Scene& scene) : impl_(std::make_unique<Impl>(scene)) {}

FrameCapturer::~FrameCapturer() = default;

PixelFormat FrameCapturer::pixelFormat() const noexcept { return impl_->pixelFormat; }

bool FrameCapturer::submit(Scene& scene, Camera& camera, uint32_t width, uint32_t height) {
    if (width == 0 || height == 0)
        throw std::invalid_argument("FrameCapturer::submit requires positive width and height");
    const auto slotIndex = impl_->acquireFreeSlot();
    if (!slotIndex) return false;

    if (&scene.layout().device() != &impl_->device)
        throw std::invalid_argument("FrameCapturer cannot render a Scene from another GPU device");
    if (scene.layout().colorFormat() != impl_->format)
        throw std::invalid_argument("FrameCapturer cannot render a Scene with a different color format");

    impl_->target.resize({width, height});
    if (!impl_->depth || impl_->depth->width() != width || impl_->depth->height() != height) {
        impl_->depth = std::make_unique<Wgpu::Texture>(impl_->device,
                                                       Wgpu::TextureDesc{.width = width,
                                                                         .height = height,
                                                                         .format = scene.layout().depthFormat(),
                                                                         .usage = Wgpu::TextureUsage::RenderAttachment,
                                                                         .label = "capture/depth"});
    }
    if (!impl_->viewport || impl_->viewportScene != &scene) {
        impl_->viewport = std::make_unique<Viewport>(scene);
        impl_->viewportScene = &scene;
    }
    impl_->viewport->setCamera(&camera);
    impl_->viewport->place({width, height});

    WGPUTextureView view = impl_->target.acquire();
    if (!view || !impl_->target.texture()) throw Error("FrameCapturer could not acquire offscreen render target view");

    Wgpu::CommandList commands{impl_->device};
    {
        const Lattice::Rgb bg = scene.background;
        RenderPass pass{commands, view, {bg.r, bg.g, bg.b, 1.0f}, impl_->depth.get()};
        impl_->viewport->render(pass, {width, height});
        pass.end();
    }
    impl_->prepareSlot(*slotIndex, commands, *impl_->target.texture());
    commands.submit();
    impl_->target.present();
    beginReadback();
    return true;
}

bool FrameCapturer::copyFrom(Wgpu::CommandList& commands, Wgpu::Texture& texture) {
    if (texture.width() == 0 || texture.height() == 0) return false;
    const auto slotIndex = impl_->acquireFreeSlot();
    if (!slotIndex) return false;
    impl_->prepareSlot(*slotIndex, commands, texture);
    return true;
}

void FrameCapturer::beginReadback() {
    if (!impl_->pendingSlot) return;
    const size_t index = *impl_->pendingSlot;
    impl_->pendingSlot.reset();
    impl_->startReadback(index);
}

std::optional<RawFrame> FrameCapturer::poll() { return impl_->popOldestReady(); }

std::vector<RawFrame> FrameCapturer::drain() {
    while (!impl_->isIdle()) {
        impl_->device.wait();
        impl_->device.serve();
    }
    std::vector<RawFrame> out;
    while (auto frame = impl_->popOldestReady()) out.push_back(std::move(*frame));
    return out;
}

bool FrameCapturer::idle() const { return impl_->isIdle(); }

void FrameCapturer::recycle(std::vector<uint8_t>&& buffer) {
    if (buffer.capacity() == 0 || impl_->pool.size() >= 4) return;
    impl_->pool.push_back(std::move(buffer));
}

CapturedFrame captureFrame(Scene& scene, Camera& camera, uint32_t width, uint32_t height) {
    FrameCapturer capturer(scene);
    if (!capturer.submit(scene, camera, width, height))
        throw Error("captureFrame staging slot unexpectedly unavailable");
    auto frames = capturer.drain();
    if (frames.empty()) throw Error("Failed to read back captured GPU frame");

    RawFrame raw = std::move(frames.front());
    if (raw.format == PixelFormat::BGRA8) {
        for (size_t i = 0; i + 3 < raw.pixels.size(); i += 4) std::swap(raw.pixels[i + 0], raw.pixels[i + 2]);
    }
    return CapturedFrame{raw.width, raw.height, std::move(raw.pixels)};
}
