#pragma once
#include <cstdint>
#include <cstddef>
#include <ostream>
#include <vector>
#include "kernel/codegen.hpp"

struct Net;

namespace cas_codegen_ext {

void emit_ext_helpers(std::ostream& out);

bool decompile_4s_rca(const ResolvedContinuousAssign& rca, size_t id, size_t num_nets,
                      const std::vector<Net>* netlist, std::ostream& out);

bool decompile_4s_proc(const BoundProcess& bp, size_t id, size_t num_nets,
                       const std::vector<Net>* netlist, std::ostream& out);

bool decompile_wide_rca(const ResolvedContinuousAssign& rca, size_t id, size_t num_nets,
                        const std::vector<Net>* netlist, std::ostream& out);

bool decompile_wide_proc(const BoundProcess& bp, size_t id, size_t num_nets,
                         const std::vector<Net>* netlist, std::ostream& out);

bool decompile_4s_seq_proc(const BoundProcess& bp, size_t id, size_t num_nets,
                           const std::vector<Net>* netlist, std::ostream& out,
                           std::vector<uint32_t>& out_dst_nets,
                           bool* out_has_whole_write = nullptr);

bool decompile_wide_seq_proc(const BoundProcess& bp, size_t id, size_t num_nets,
                             const std::vector<Net>* netlist, std::ostream& out,
                             std::vector<uint32_t>& out_dst_nets,
                             bool* out_has_whole_write = nullptr);

} // namespace cas_codegen_ext
