#pragma once

#include <datawgpu/FieldView.hpp>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <parallel/PartIo.hpp>
#include <wgpu/CommandList.hpp>
#include <wgpu/Timer.hpp>
#include <wgpu/Resources.hpp>

namespace Parallel::Wgpu {

/// Поля части в памяти GPU: буфер версии и места колонок в нём.
struct Views {
    template<class Tag>
    static auto read(const ::Transfer::ReadLease& lease, size_t rows) {
        return Data::Wgpu::read<Tag>(lease, rows);
    }
    template<class Tag>
    static auto write(::Transfer::WriteLease& lease, size_t rows) {
        return Data::Wgpu::write<Tag>(lease, rows);
    }
};
using PartIo = Parallel::PartIo<Views>;

/// Параметры ядра — uniform-буфер на каждый запуск в буфере команд (часть, а для чтения чужих
/// частей — пара частей): записи буферов выполняются до команд submit, общий буфер дал бы всем
/// запускам значения последнего.
class Uniforms {
public:
    Uniforms(::Wgpu::Device& device, size_t bytes, std::string label)
        : device_(device), bytes_(bytes), label_(std::move(label)) {}
    template<class T>
    ::Wgpu::Buffer& write(size_t slot, const T& value) {
        while (buffers_.size() <= slot)
            buffers_.push_back(std::make_unique<::Wgpu::Buffer>(
                device_,
                ::Wgpu::BufferDesc{.size = bytes_,
                                   .usage = ::Wgpu::BufferUsage::Uniform | ::Wgpu::BufferUsage::CopyDestination,
                                   .label = label_}));
        device_.writeBuffer(*buffers_[slot], 0, std::as_bytes(std::span(&value, 1)));
        return *buffers_[slot];
    }

private:
    ::Wgpu::Device& device_;
    size_t bytes_;
    std::string label_;
    std::vector<std::unique_ptr<::Wgpu::Buffer>> buffers_;
};

/// Ядро стадии на GPU: записывает в команды работу над всеми строками части; выходы готовы,
/// когда очередь выполнит команды.
struct KernelAPI {
    virtual ~KernelAPI() = default;
    virtual void record(::Wgpu::CommandList& commands, const PartIo& io) = 0;
    /// Если задан — время проходов ядра на GPU (для трассы и бенчей).
    ::Wgpu::Timer* timer = nullptr;
};

}
