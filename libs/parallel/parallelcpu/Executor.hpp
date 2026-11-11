#pragma once

#include <mutex>
#include <vector>

#include <Lattice/kernel/PipelineAPI.hpp>
#include <data/Table.hpp>
#include <parallel/Program.hpp>
#include <tasks/Team.hpp>

#include "Kernel.hpp"

namespace Parallel::Cpu {

/// Стадия шага для исполнителя: модель и её ядро на CPU или непрозрачная стадия — барьер.
struct Stage {
    StageModelAPI* model = nullptr;
    KernelAPI* kernel = nullptr;
    Lattice::PipelineAPI* opaque = nullptr;
};

/// Шаг по программе на одной дорожке CPU: инструкции по порядку, прямыми вызовами. Версии полей
/// живут в домене `memory`, строки части делит доля пула; непрозрачная стадия — свой `run()`.
/// Стадии задаёт `setStages`, программа строится заново на следующем шаге; читаются последние
/// версии полей.
class Executor final : public Lattice::PipelineAPI {
public:
    Executor(Data::Table& table, Transfer::DomainAPI& memory, const Tasks::Team& team)
        : table_(table), memory_(memory), team_(team) {}

    /// Ждёт конца идущего шага.
    void setStages(std::vector<Stage> stages);
    void run() override;

    /// Программа последнего шага; читать между шагами.
    const Program& program() const noexcept { return program_; }

private:
    Transfer::ReadLease latest(std::type_index field, uint32_t part);

    Data::Table& table_;
    Transfer::DomainAPI& memory_;
    const Tasks::Team& team_;
    std::mutex mutex_;
    std::vector<Stage> stages_;
    bool stale_ = true;
    Program program_;
};

}
