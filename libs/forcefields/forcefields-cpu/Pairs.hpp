#pragma once

#include <cstddef>
#include <span>

#include <compute-cpu/Pass.hpp>
#include <forcefields/Signature.hpp>
#include <geometry/Space.hpp>

namespace ForceFields::Cpu {

/// Columns of positions all pairs are taken from, and of forces of the rows that feel them.
struct Positions { std::span<const float> x, y, z; };
struct Forces { std::span<float> x, y, z; };

/**
 @brief Every pair, brute force: rows [begin, end) feel all rows of `positions`.

 Each row sums its own force, so ranges of rows run on threads of their own without
 sharing a write. Returns half the energy of the pairs of these rows: a pair is counted by
 both of its rows.
*/
double addPairForces(const LjParams& potential, const Geometry::Space& space, Positions positions, Forces forces,
                     size_t begin, size_t end);

/// The same when rows are split into parts: rows [begin, end) of part `own` feel every row of
/// every part, summed in part order — the same sum as over one table of the parts in a row.
double addPairForces(const LjParams& potential, const Geometry::Space& space, std::span<const Positions> parts,
                     size_t own, Forces forces, size_t begin, size_t end);

/// Предвычисление матрицы смешения Лоренца — Бертло `LjMixTable` на CPU.
void mixLjScalar(Compute::CpuPass& pass, const Data::Cpu::Field<ElementLj>& elements, const LjConfig& cfg,
                 Compute::Write<Data::Cpu::Tensor<LjPair, 2>> mix);

/// Compute-ядро полного перебора Леннарда-Джонса: строки `[pass.begin(), pass.end())` текущей части
/// прибавляют силы от всех частей `allPos` в `force` (`Sum<Force>`) по таблице смешений `mix`.
void pairsScalar(Compute::CpuPass& pass, const Compute::All<Data::Cpu::Field<Pos>>& allPos,
                 const Compute::All<Data::Cpu::Field<DataId>>& allIds, Compute::Sum<Data::Cpu::Field<Force>> force,
                 const Boundaries::SpaceBox& box, const Data::Cpu::Tensor<LjPair, 2>& mix);

} // namespace ForceFields::Cpu
