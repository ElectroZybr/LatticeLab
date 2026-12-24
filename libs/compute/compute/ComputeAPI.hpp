#pragma once

#include <memory>
#include <string>
#include <type_traits>
#include <utility>

#include <lattice-tools/Exception.hpp>
#include <lattice-tools/TypeName.hpp>

#include "Function.hpp"

namespace Compute {

/// Узкий интерфейс регистрации реализаций ядер в едином каталоге `Compute` (без доступа к `Runtime`).
struct KernelRegistry {
    virtual ~KernelRegistry() = default;
    virtual void registerImpl(std::string opKey, ImplEntry entry) = 0;

    template<class Desc, class FnPtr, class... Opts>
        requires(std::is_pointer_v<FnPtr> && std::is_function_v<std::remove_pointer_t<FnPtr>>)
    void registerImpl(std::string variant, FnPtr func, Opts&&... opts) {
        using Pass = typename KernelTraits<FnPtr>::PassType;
        ImplEntry entry = BackendImplFactory<Pass>::make(std::move(variant), func, std::forward<Opts>(opts)...);
        const auto expected = SignatureTraits<typename Desc::Signature>::args();
        if (entry.args != expected)
            throw Lattice::Exception<KernelRegistry>("registerImpl<{}>('{}'): signature mismatch",
                                                     Lattice::typeName<Desc>(), entry.variant);
        registerImpl(std::string(Lattice::typeKey<Desc>()), std::move(entry));
    }

    template<class Desc, class FnSig, class... Opts>
        requires std::is_function_v<FnSig>
    void registerImpl(std::string variant, std::type_identity_t<FnSig>* func, Opts&&... opts) {
        registerImpl<Desc, FnSig*>(std::move(variant), func, std::forward<Opts>(opts)...);
    }
};

/// Контракт узла-вклада в шаг (`interactions`): возвращает составную или листовую `Function` со своими ресурсами.
struct FunctionSourceAPI {
    virtual ~FunctionSourceAPI() = default;
    virtual Function function() = 0;
};

/// RAII-хэндл программы, зарегистрированной в сервисе `Compute`.
class ProgramHandle final {
public:
    struct Control {
        virtual ~Control() = default;
        virtual void update(Function fn) = 0;
        virtual void step() = 0;
        virtual void close() = 0;
    };

    ProgramHandle() = default;
    explicit ProgramHandle(std::unique_ptr<Control> control) noexcept : control_(std::move(control)) {}
    ~ProgramHandle() { close(); }
    ProgramHandle(ProgramHandle&&) noexcept = default;
    ProgramHandle& operator=(ProgramHandle&& other) noexcept {
        if (this != &other) {
            close();
            control_ = std::move(other.control_);
        }
        return *this;
    }
    ProgramHandle(const ProgramHandle&) = delete;
    ProgramHandle& operator=(const ProgramHandle&) = delete;

    explicit operator bool() const noexcept { return control_ != nullptr; }
    void update(Function fn) {
        if (control_) control_->update(std::move(fn));
    }
    void step() {
        if (control_) control_->step();
    }
    void close() {
        if (control_) {
            control_->close();
            control_.reset();
        }
    }

private:
    std::unique_ptr<Control> control_;
};

/// Контракт единого сервиса вычислений процесса (`Compute`):
/// каталог реализаций ядер и исполнение программ (`Function`) на устройствах процесса.
struct ComputeAPI : KernelRegistry {
    ~ComputeAPI() override = default;
    virtual ProgramHandle createProgram(std::string name, Function fn = Function{}) = 0;
};

} // namespace Compute
