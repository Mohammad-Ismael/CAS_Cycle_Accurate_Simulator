#include "elaborator_internal.hpp"

void Elaborator::elaborate_module_procs(ModuleNode* mod, const std::string& scope,
                                        const std::unordered_map<std::string, ModuleNode*>& module_defs,
                                        std::ostream* debug_out) {
    for (auto& ca : mod->continuous_assigns) {
        if (ca->target_name.empty() && ca->concat_targets.empty() && !ca->stream_target) {
            continue;
        }
        std::string scoped_target = ca->target_name.empty() ? "" : (scope + "." + ca->target_name);
        if (!ca->target_name.empty()) {
        if (result.covergroup_handle_names.find(scoped_target) != result.covergroup_handle_names.end() ||
            result.covergroup_handle_names.find(ca->target_name) != result.covergroup_handle_names.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to covergroup handle '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 19");
        }
        if (result.class_handle_names.find(scoped_target) != result.class_handle_names.end() ||
            result.class_handle_names.find(ca->target_name) != result.class_handle_names.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to class handle '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 8.4");
        }
        if (result.queue_map.find(scoped_target) != result.queue_map.end() ||
            result.queue_map.find(ca->target_name) != result.queue_map.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to queue '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 7.10.4");
        }
        if (result.dynamic_array_map.find(scoped_target) != result.dynamic_array_map.end() ||
            result.dynamic_array_map.find(ca->target_name) != result.dynamic_array_map.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to dynamic array '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 7.5");
        }
        if (result.assoc_array_map.find(scoped_target) != result.assoc_array_map.end() ||
            result.assoc_array_map.find(ca->target_name) != result.assoc_array_map.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to associative array '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 7.8");
        }
        if (result.property_names.find(scoped_target) != result.property_names.end() ||
            result.property_names.find(ca->target_name) != result.property_names.end() ||
            mod->property_map.find(ca->target_name) != mod->property_map.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to property '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 16");
        }
        if (result.sequence_names.find(scoped_target) != result.sequence_names.end() ||
            result.sequence_names.find(ca->target_name) != result.sequence_names.end() ||
            mod->sequence_map.find(ca->target_name) != mod->sequence_map.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to sequence '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 16");
        }
        if (result.assertion_names.find(scoped_target) != result.assertion_names.end() ||
            result.assertion_names.find(ca->target_name) != result.assertion_names.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to assertion '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 16");
        }
        if (result.chandle_names.find(scoped_target) != result.chandle_names.end() ||
            result.chandle_names.find(ca->target_name) != result.chandle_names.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to chandle '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 35.5.4");
        }
        if (result.semaphore_handle_names.find(scoped_target) != result.semaphore_handle_names.end() ||
            result.semaphore_handle_names.find(ca->target_name) != result.semaphore_handle_names.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to semaphore '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 15.3");
        }
        if (result.mailbox_handle_names.find(scoped_target) != result.mailbox_handle_names.end() ||
            result.mailbox_handle_names.find(ca->target_name) != result.mailbox_handle_names.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to mailbox '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 15.4");
        }
        if (result.open_array_names.find(scoped_target) != result.open_array_names.end() ||
            result.open_array_names.find(ca->target_name) != result.open_array_names.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to open array '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 35.5.6.1");
        }
        if (result.sva_local_var_names.find(scoped_target) != result.sva_local_var_names.end() ||
            result.sva_local_var_names.find(ca->target_name) != result.sva_local_var_names.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment to sequence or property local variable '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 16.10");
        }
        std::string base_target = ca->target_name;
        auto dot_p = ca->target_name.find('.');
        if (dot_p != std::string::npos) {
            base_target = ca->target_name.substr(0, dot_p);
        }
        std::string scoped_base_target = scope + "." + base_target;
        if (result.virtual_interface_names.find(scoped_target) != result.virtual_interface_names.end() ||
            result.virtual_interface_names.find(ca->target_name) != result.virtual_interface_names.end() ||
            result.virtual_interface_names.find(scoped_base_target) != result.virtual_interface_names.end() ||
            result.virtual_interface_names.find(base_target) != result.virtual_interface_names.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment driving through virtual interface '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 25.9");
        }
        if (mod->is_program) {
            bool drives_external = false;
            for (const auto& p : mod->ports) {
                if (p.name == ca->target_name && (p.direction == "output" || p.direction == "inout")) {
                    drives_external = true;
                    break;
                }
            }
            if (ca->target_name.find('.') != std::string::npos) {
                drives_external = true;
            }
            if (drives_external) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: continuous assignment in program '" + mod->name + "' driving external net '" + ca->target_name + "' is illegal per IEEE 1800-2023 section 24.3");
            }
        }
        }
        std::function<void(ExpressionNode*)> check_expr = [&](ExpressionNode* expr) {
            if (!expr) return;
            if (auto id = dynamic_cast<IdentifierNode*>(expr)) {
                std::string s_id = scope + "." + id->name;
                if (result.covergroup_handle_names.find(s_id) != result.covergroup_handle_names.end() ||
                    result.covergroup_handle_names.find(id->name) != result.covergroup_handle_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: covergroup handle '" + id->name + "' used in continuous assignment per IEEE 1800-2023 section 19");
                }
                if (result.class_handle_names.find(s_id) != result.class_handle_names.end() ||
                    result.class_handle_names.find(id->name) != result.class_handle_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: class handle '" + id->name + "' used in continuous assignment per IEEE 1800-2023 section 8.4");
                }
                if (result.queue_map.find(s_id) != result.queue_map.end() ||
                    result.queue_map.find(id->name) != result.queue_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: queue '" + id->name + "' used in continuous assignment per IEEE 1800-2023 section 7.10.4");
                }
                if (result.dynamic_array_map.find(s_id) != result.dynamic_array_map.end() ||
                    result.dynamic_array_map.find(id->name) != result.dynamic_array_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: dynamic array '" + id->name + "' used in continuous assignment per IEEE 1800-2023 section 7.5");
                }
                if (result.assoc_array_map.find(s_id) != result.assoc_array_map.end() ||
                    result.assoc_array_map.find(id->name) != result.assoc_array_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: associative array '" + id->name + "' used in continuous assignment per IEEE 1800-2023 section 7.8");
                }
                if (result.property_names.find(s_id) != result.property_names.end() ||
                    result.property_names.find(id->name) != result.property_names.end() ||
                    mod->property_map.find(id->name) != mod->property_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: property '" + id->name + "' used in continuous assignment per IEEE 1800-2023 section 16");
                }
                if (result.sequence_names.find(s_id) != result.sequence_names.end() ||
                    result.sequence_names.find(id->name) != result.sequence_names.end() ||
                    mod->sequence_map.find(id->name) != mod->sequence_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: sequence '" + id->name + "' used in continuous assignment per IEEE 1800-2023 section 16");
                }
                if (result.assertion_names.find(s_id) != result.assertion_names.end() ||
                    result.assertion_names.find(id->name) != result.assertion_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: assertion '" + id->name + "' used in continuous assignment per IEEE 1800-2023 section 16");
                }
                if (result.chandle_names.find(s_id) != result.chandle_names.end() ||
                    result.chandle_names.find(id->name) != result.chandle_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: chandle '" + id->name + "' used directly in continuous assignment per IEEE 1800-2023 section 35.5.4");
                }
                if (result.semaphore_handle_names.find(s_id) != result.semaphore_handle_names.end() ||
                    result.semaphore_handle_names.find(id->name) != result.semaphore_handle_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: semaphore '" + id->name + "' used directly in continuous assignment per IEEE 1800-2023 section 15.3");
                }
                if (result.mailbox_handle_names.find(s_id) != result.mailbox_handle_names.end() ||
                    result.mailbox_handle_names.find(id->name) != result.mailbox_handle_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: mailbox '" + id->name + "' used directly in continuous assignment per IEEE 1800-2023 section 15.4");
                }
                if (result.string_net_names.find(s_id) != result.string_net_names.end() ||
                    result.string_net_names.find(id->name) != result.string_net_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: string variable '" + id->name + "' used directly in continuous assignment per IEEE 1800-2023 section 6.16");
                }
                if (result.open_array_names.find(s_id) != result.open_array_names.end() ||
                    result.open_array_names.find(id->name) != result.open_array_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: open array handle '" + id->name + "' used directly in continuous assignment per IEEE 1800-2023 section 35.5.6.1");
                }
                if (result.sva_local_var_names.find(s_id) != result.sva_local_var_names.end() ||
                    result.sva_local_var_names.find(id->name) != result.sva_local_var_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: sequence or property local variable '" + id->name + "' used in continuous assignment per IEEE 1800-2023 section 16.10");
                }
                if (result.virtual_interface_names.find(s_id) != result.virtual_interface_names.end() ||
                    result.virtual_interface_names.find(id->name) != result.virtual_interface_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: virtual interface '" + id->name + "' used in continuous assignment per IEEE 1800-2023 section 25.9");
                }
            } else if (dynamic_cast<SequenceMatchItemNode*>(expr)) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: SVA sequence match item used in continuous assignment per IEEE 1800-2023 section 16.10 & 16.11");
            } else if (auto ma = dynamic_cast<MemberAccessNode*>(expr)) {
                std::string s_id = scope + "." + ma->var_name;
                if (result.virtual_interface_names.find(s_id) != result.virtual_interface_names.end() ||
                    result.virtual_interface_names.find(ma->var_name) != result.virtual_interface_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: virtual interface dereference '" + ma->var_name + "." + ma->member_name + "' used in continuous assignment per IEEE 1800-2023 section 25.9");
                }
                if (result.covergroup_handle_names.find(s_id) != result.covergroup_handle_names.end() ||
                    result.covergroup_handle_names.find(ma->var_name) != result.covergroup_handle_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: covergroup item '" + ma->var_name + "." + ma->member_name + "' used in continuous assignment per IEEE 1800-2023 section 19");
                }
                if (result.class_handle_names.find(s_id) != result.class_handle_names.end() ||
                    result.class_handle_names.find(ma->var_name) != result.class_handle_names.end() ||
                    ma->var_name == "this" || ma->var_name == "super") {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: class property '" + ma->var_name + "." + ma->member_name + "' used in continuous assignment per IEEE 1800-2023 section 8.4");
                }
            } else if (dynamic_cast<SysCastCallNode*>(expr)) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: '$cast' used in continuous assignment per IEEE 1800-2023 section 8.16");
            } else if (dynamic_cast<NullNode*>(expr)) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: 'null' literal used in continuous assignment per IEEE 1800-2023 section 8.4");
            } else if (dynamic_cast<ClassNewNode*>(expr)) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: class constructor 'new()' used in continuous assignment per IEEE 1800-2023 section 8.7");
            } else if (dynamic_cast<ThisNode*>(expr)) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: 'this' used in continuous assignment per IEEE 1800-2023 section 8.11");
            } else if (dynamic_cast<RandomizeCallNode*>(expr)) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: 'randomize()' used in continuous assignment per IEEE 1800-2023 section 18");
            } else if (auto idx = dynamic_cast<IndexSelectNode*>(expr)) {
                std::string s_id = scope + "." + idx->name;
                if (result.queue_map.find(s_id) != result.queue_map.end() ||
                    result.queue_map.find(idx->name) != result.queue_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: queue index select '" + idx->name + "[]' used in continuous assignment per IEEE 1800-2023 section 7.10.4");
                }
                if (result.dynamic_array_map.find(s_id) != result.dynamic_array_map.end() ||
                    result.dynamic_array_map.find(idx->name) != result.dynamic_array_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: dynamic array index select '" + idx->name + "[]' used in continuous assignment per IEEE 1800-2023 section 7.5");
                }
                if (result.assoc_array_map.find(s_id) != result.assoc_array_map.end() ||
                    result.assoc_array_map.find(idx->name) != result.assoc_array_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: associative array index select '" + idx->name + "[]' used in continuous assignment per IEEE 1800-2023 section 7.8");
                }
                check_expr(idx->msb_expr.get());
                check_expr(idx->lsb_expr.get());
            } else if (auto smc = dynamic_cast<StaticMethodCallNode*>(expr)) {
                if (Parser::global_packages.find(smc->class_type_name) == Parser::global_packages.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: static class method '" + smc->class_type_name + "::" + smc->method_name + "()' used in continuous assignment per IEEE 1800-2023 section 8.25");
                }
            } else if (auto sma = dynamic_cast<StaticMemberAccessNode*>(expr)) {
                if (Parser::global_packages.find(sma->class_type_name) == Parser::global_packages.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: static class member '" + sma->class_type_name + "::" + sma->member_name + "' used in continuous assignment per IEEE 1800-2023 section 8.25");
                }
            } else if (auto mc = dynamic_cast<MethodCallNode*>(expr)) {
                std::string s_id = scope + "." + mc->var_name;
                if (result.covergroup_handle_names.find(s_id) != result.covergroup_handle_names.end() ||
                    result.covergroup_handle_names.find(mc->var_name) != result.covergroup_handle_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: covergroup method '" + mc->var_name + "." + mc->method_name + "()' used in continuous assignment per IEEE 1800-2023 section 19");
                }
                if (result.class_handle_names.find(s_id) != result.class_handle_names.end() ||
                    result.class_handle_names.find(mc->var_name) != result.class_handle_names.end() ||
                    mc->var_name == "this") {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: class method '" + mc->var_name + "." + mc->method_name + "()' used in continuous assignment per IEEE 1800-2023 section 8.5");
                }
                if (result.queue_map.find(s_id) != result.queue_map.end() ||
                    result.queue_map.find(mc->var_name) != result.queue_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: queue method '" + mc->var_name + "." + mc->method_name + "()' used in continuous assignment per IEEE 1800-2023 section 7.10.4");
                }
                if (result.dynamic_array_map.find(s_id) != result.dynamic_array_map.end() ||
                    result.dynamic_array_map.find(mc->var_name) != result.dynamic_array_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: dynamic array method '" + mc->var_name + "." + mc->method_name + "()' used in continuous assignment per IEEE 1800-2023 section 7.5");
                }
                if (result.assoc_array_map.find(s_id) != result.assoc_array_map.end() ||
                    result.assoc_array_map.find(mc->var_name) != result.assoc_array_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: associative array method '" + mc->var_name + "." + mc->method_name + "()' used in continuous assignment per IEEE 1800-2023 section 7.8");
                }
                if (result.memory_map.find(s_id) != result.memory_map.end() ||
                    result.memory_map.find(mc->var_name) != result.memory_map.end() ||
                    result.open_array_names.find(s_id) != result.open_array_names.end() ||
                    result.open_array_names.find(mc->var_name) != result.open_array_names.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: array method '" + mc->var_name + "." + mc->method_name + "()' used in continuous assignment per IEEE 1800-2023 section 7.12");
                }
                if (mc->method_name == "len" || mc->method_name == "putc" || mc->method_name == "getc" ||
                    mc->method_name == "toupper" || mc->method_name == "tolower" || mc->method_name == "compare" ||
                    mc->method_name == "icompare" || mc->method_name == "substr" || mc->method_name == "atoi" ||
                    mc->method_name == "atohex" || mc->method_name == "atooct" || mc->method_name == "atobin" ||
                    mc->method_name == "atoreal") {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: string method '" + mc->var_name + "." + mc->method_name + "()' used in continuous assignment per IEEE 1800-2023 section 6.16");
                }
                for (auto& a : mc->args) check_expr(a.get());
            } else if (auto bin = dynamic_cast<BinaryOpNode*>(expr)) {
                if (bin->op == "==" || bin->op == "!=") {
                    auto is_null = [](ExpressionNode* e) {
                        return dynamic_cast<NullNode*>(e) != nullptr;
                    };
                    auto is_chandle_expr = [&](ExpressionNode* e) {
                        if (auto id = dynamic_cast<IdentifierNode*>(e)) {
                            std::string s_id = scope + "." + id->name;
                            return (result.chandle_names.find(s_id) != result.chandle_names.end() ||
                                    result.chandle_names.find(id->name) != result.chandle_names.end());
                        }
                        return false;
                    };
                    if ((is_chandle_expr(bin->lhs.get()) && is_null(bin->rhs.get())) ||
                        (is_null(bin->lhs.get()) && is_chandle_expr(bin->rhs.get()))) {
                        return;
                    }
                }
                check_expr(bin->lhs.get());
                check_expr(bin->rhs.get());
            } else if (auto un = dynamic_cast<UnaryOpNode*>(expr)) {
                check_expr(un->operand.get());
            } else if (auto ter = dynamic_cast<TernaryOpNode*>(expr)) {
                check_expr(ter->condition.get());
                check_expr(ter->true_expr.get());
                check_expr(ter->false_expr.get());
            } else if (auto sf = dynamic_cast<SysSampledFuncNode*>(expr)) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: SVA sampled value function '" + sf->func_name + "' used in continuous assignment per IEEE 1800-2023 section 16.9.3");
            } else if (dynamic_cast<SequenceRepetitionNode*>(expr)) {
                throw std::runtime_error("[CAS-DTINPCIL] SVA sequence repetition operator used outside sequence/property context in continuous assignment per IEEE 1800-2023 section 16.9.2");
            } else if (dynamic_cast<SequenceConcatNode*>(expr)) {
                throw std::runtime_error("[CAS-DTINPCIL] SVA sequence concatenation used outside sequence/property context in continuous assignment per IEEE 1800-2023 section 16.9.2");
            } else if (auto sc = dynamic_cast<StreamingConcatNode*>(expr)) {
                if (sc->slice_size) check_expr(sc->slice_size.get());
                for (auto& item : sc->stream_items) {
                    check_expr(item.get());
                }
            } else if (auto fc = dynamic_cast<FunctionCallNode*>(expr)) {
                if (result.dpi_import_map.find(fc->func_name) != result.dpi_import_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: DPI-C foreign function '" + fc->func_name + "' used in continuous assignment per IEEE 1800-2023 section 35");
                }
                if (result.dpi_export_map.find(fc->func_name) != result.dpi_export_map.end() ||
                    result.dpi_export_map.find(scope + "." + fc->func_name) != result.dpi_export_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: DPI-C exported function '" + fc->func_name + "' used in continuous assignment per IEEE 1800-2023 section 35");
                }
                for (auto& a : fc->args) check_expr(a.get());
            } else if (auto idx = dynamic_cast<IndexSelectNode*>(expr)) {
                size_t nid = resolve_target_net_id(idx->name, scope);
                if (nid != (size_t)-1) {
                    if (result.netlist[nid].is_vectored) {
                        throw std::runtime_error("Bit-select or part-select on vectored net '" + idx->name + "' is illegal per IEEE 1800-2023 6.9.2");
                    }
                    if (result.netlist[nid].type_name == "real" || result.netlist[nid].type_name == "shortreal" || result.netlist[nid].value.is_real) {
                        throw std::runtime_error("Bit-select or part-select on real data type is illegal: '" + idx->name + "' per IEEE 1800-2023 6.12");
                    }
                }
                if (idx->msb_expr) {
                    if (auto id_idx = dynamic_cast<IdentifierNode*>(idx->msb_expr.get())) {
                        size_t inid = resolve_target_net_id(id_idx->name, scope);
                        if (inid != (size_t)-1 && (result.netlist[inid].type_name == "real" || result.netlist[inid].value.is_real)) {
                            throw std::runtime_error("Bit-select index cannot be real: '" + id_idx->name + "' per IEEE 1800-2023 6.12");
                        }
                    }
                    check_expr(idx->msb_expr.get());
                }
                if (idx->lsb_expr) check_expr(idx->lsb_expr.get());
            }
        };
        if (ca->stream_target) {
            check_expr(ca->rhs.get());
            continue;
        }
        if (!ca->concat_targets.empty()) {
            check_expr(ca->rhs.get());
            auto concat_rhs = dynamic_cast<ConcatNode*>(ca->rhs.get());
            if (concat_rhs && concat_rhs->elements.size() == ca->concat_targets.size()) {
                for (size_t i = 0; i < ca->concat_targets.size(); ++i) {
                    const auto& tname = ca->concat_targets[i];
                    NetSliceRef t_slice{(size_t)-1, 0, 0};
                    if (i < ca->concat_target_exprs.size() && ca->concat_target_exprs[i]) {
                        try {
                            t_slice = resolve_slice_ref(ca->concat_target_exprs[i].get(), scope);
                        } catch (...) {}
                    }
                    if (t_slice.net_id == (size_t)-1) {
                        std::string scoped_t = scope.empty() ? tname : (scope + "." + tname);
                        size_t tid = (size_t)-1;
                        if (result.net_map.find(scoped_t) != result.net_map.end()) tid = result.net_map.at(scoped_t);
                        else if (result.net_map.find(tname) != result.net_map.end()) tid = result.net_map.at(tname);
                        if (tid != (size_t)-1) {
                            t_slice = NetSliceRef{tid, 0, result.netlist[tid].width};
                        }
                    }
                    if (t_slice.net_id == (size_t)-1) continue;

                    auto new_ca = std::make_unique<ContinuousAssignNode>(tname, concat_rhs->elements[i]->clone());
                    auto rhs_ptr = new_ca->rhs.get();
                    result.generated_continuous_assigns.push_back(std::move(new_ca));
                    result.continuous_assigns.push_back({scope, t_slice, rhs_ptr});
                }
            } else {
                uint32_t cur_offset = 0;
                for (int i = (int)ca->concat_targets.size() - 1; i >= 0; --i) {
                    const auto& tname = ca->concat_targets[i];
                    NetSliceRef t_slice{(size_t)-1, 0, 0};
                    if ((size_t)i < ca->concat_target_exprs.size() && ca->concat_target_exprs[i]) {
                        try {
                            t_slice = resolve_slice_ref(ca->concat_target_exprs[i].get(), scope);
                        } catch (...) {}
                    }
                    if (t_slice.net_id == (size_t)-1) {
                        std::string scoped_t = scope.empty() ? tname : (scope + "." + tname);
                        size_t tid = (size_t)-1;
                        if (result.net_map.find(scoped_t) != result.net_map.end()) tid = result.net_map.at(scoped_t);
                        else if (result.net_map.find(tname) != result.net_map.end()) tid = result.net_map.at(tname);
                        if (tid != (size_t)-1) {
                            t_slice = NetSliceRef{tid, 0, result.netlist[tid].width};
                        }
                    }
                    if (t_slice.net_id == (size_t)-1) continue;

                    size_t tid = t_slice.net_id;
                    uint32_t target_offset = t_slice.offset;
                    uint32_t w = t_slice.width;

                    std::unique_ptr<ExpressionNode> elem_rhs = nullptr;
                    if (auto id_node = dynamic_cast<IdentifierNode*>(ca->rhs.get())) {
                        if (w == 1) {
                            elem_rhs = std::make_unique<IndexSelectNode>(id_node->name, std::make_unique<NumberNode>(cur_offset, 32));
                        } else {
                            elem_rhs = std::make_unique<IndexSelectNode>(id_node->name,
                                std::make_unique<NumberNode>(cur_offset + w - 1, 32),
                                std::make_unique<NumberNode>(cur_offset, 32));
                        }
                    } else {
                        std::unique_ptr<ExpressionNode> shifted = ca->rhs->clone();
                        if (cur_offset > 0) {
                            shifted = std::make_unique<BinaryOpNode>(">>", std::move(shifted), std::make_unique<NumberNode>(cur_offset, 32));
                        }
                        uint64_t mask = (w >= 64) ? ~0ULL : ((1ULL << w) - 1);
                        elem_rhs = std::make_unique<BinaryOpNode>("&", std::move(shifted), std::make_unique<NumberNode>(mask, w));
                    }
                    cur_offset += w;

                    auto new_ca = std::make_unique<ContinuousAssignNode>(tname, std::move(elem_rhs));
                    auto rhs_ptr = new_ca->rhs.get();
                    result.generated_continuous_assigns.push_back(std::move(new_ca));
                    result.continuous_assigns.push_back({scope, {tid, target_offset, w}, rhs_ptr});
                }
            }
            continue;
        }
        if (ca->target_index_expr) {
            check_expr(ca->target_index_expr.get());
            size_t nid = resolve_target_net_id(ca->target_name, scope);
            if (nid != (size_t)-1) {
                if (result.netlist[nid].is_vectored) {
                    throw std::runtime_error("Bit-select or part-select on vectored net '" + ca->target_name + "' is illegal per IEEE 1800-2023 6.9.2");
                }
                if (result.netlist[nid].type_name == "real" || result.netlist[nid].value.is_real) {
                    throw std::runtime_error("Bit-select or part-select on real data type is illegal: '" + ca->target_name + "' per IEEE 1800-2023 6.12");
                }
            }
            check_expr(ca->rhs.get());
            size_t tid = (size_t)-1;
            std::string full_combined = ca->member_name.empty() ? ca->target_name : (ca->target_name + "." + ca->member_name);
            tid = get_net_id(scope, full_combined);
            if (tid == (size_t)-1) {
                tid = get_net_id(scope, ca->target_name);
            }
            if (tid == (size_t)-1) {
                std::string tname = full_combined;
                size_t dot_pos = tname.rfind('.');
                while (dot_pos != std::string::npos) {
                    std::string base = tname.substr(0, dot_pos);
                    size_t b_tid = get_net_id(scope, base);
                    if (b_tid != (size_t)-1) { tid = b_tid; break; }
                    dot_pos = tname.rfind('.', dot_pos - 1);
                }
            }
            if (tid == (size_t)-1 && !ca->member_name.empty()) {
                try {
                    ExpressionNode* idx_expr_to_eval = ca->target_index_expr.get();
                    if (auto idx_sel = dynamic_cast<IndexSelectNode*>(idx_expr_to_eval)) {
                        if (idx_sel->msb_expr) idx_expr_to_eval = idx_sel->msb_expr.get();
                    }
                    uint64_t inst_idx = eval_const_expr(idx_expr_to_eval, scope);
                    std::string inst_net = ca->target_name + "[" + std::to_string(inst_idx) + "]." + ca->member_name;
                    size_t inst_nid = get_net_id(scope, inst_net);
                    if (inst_nid != (size_t)-1) {
                        NetSliceRef slice{inst_nid, 0, result.netlist[inst_nid].width};
                        if (ca->has_member_select && ca->member_msb_expr) {
                            uint64_t b_msb = eval_const_expr(ca->member_msb_expr.get(), scope);
                            uint64_t b_lsb = ca->member_lsb_expr ? eval_const_expr(ca->member_lsb_expr.get(), scope) : b_msb;
                            uint64_t sub_lsb = std::min(b_msb, b_lsb);
                            uint32_t sub_w = (b_msb >= b_lsb) ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                            slice.offset += (uint32_t)sub_lsb;
                            slice.width = sub_w;
                        }
                        auto new_ca = std::make_unique<ContinuousAssignNode>(ca->target_name, ca->rhs->clone());
                        auto rhs_ptr = new_ca->rhs.get();
                        result.generated_continuous_assigns.push_back(std::move(new_ca));
                        result.continuous_assigns.push_back({scope, slice, rhs_ptr});
                        continue;
                    }
                } catch (...) {}
            }
            if (tid != (size_t)-1) {
                NetSliceRef slice{tid, 0, 1};
                uint32_t d1_width = 1;
                int64_t base_low = 0;
                std::string full_name = result.netlist[tid].name;
                auto it_vdm = result.var_dimensions.find(full_name);
                if (it_vdm == result.var_dimensions.end()) it_vdm = result.var_dimensions.find(ca->target_name);
                if (it_vdm == result.var_dimensions.end() && tid != (size_t)-1 && !result.netlist[tid].type_name.empty()) {
                    const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(result.netlist[tid].type_name);
                    if (tmeta && !tmeta->dimensions.empty()) {
                        VariableDimMetadata vdm = *tmeta;
                        vdm.name = full_name;
                        result.var_dimensions[full_name] = vdm;
                        it_vdm = result.var_dimensions.find(full_name);
                    }
                }

        if (it_vdm != result.var_dimensions.end() && !it_vdm->second.dimensions.empty()) {
                    base_low = it_vdm->second.dimensions[0].low();
                    if (it_vdm->second.dimensions.size() > 1) {
                        d1_width = 1;
                        for (size_t k = 1; k < it_vdm->second.dimensions.size(); ++k) {
                            d1_width *= (uint32_t)it_vdm->second.dimensions[k].size();
                        }
                    } else if (it_vdm->second.dimensions[0].size() > 0 && result.netlist[tid].width > (uint32_t)it_vdm->second.dimensions[0].size()) {
                        d1_width = result.netlist[tid].width / (uint32_t)it_vdm->second.dimensions[0].size();
                    }
                }
                if (auto idx_node = dynamic_cast<IndexSelectNode*>(ca->target_index_expr.get())) {
                    slice = resolve_slice_ref(idx_node, scope);
                } else {
                    uint64_t off = eval_const_expr(ca->target_index_expr.get(), scope);
                    if (base_low > 0 && off >= (uint64_t)base_low) off -= (uint64_t)base_low;
                    slice = {tid, (uint32_t)(off * d1_width), d1_width};
                }
                if (!ca->member_name.empty()) {
                    uint32_t m_off = 0;
                    uint32_t m_len = slice.width;
                    int64_t m_lsb = 0;
                    uint32_t m_ew = 1;
                    int64_t m_olow = 0;
                    if (resolve_struct_member_slice(tid, ca->member_name, scope, m_off, m_len, m_lsb, &m_ew, &m_olow)) {
                        slice.offset += m_off;
                        slice.width = m_len;
                        if (ca->has_member_select && ca->member_msb_expr) {
                            uint64_t b_msb = eval_const_expr(ca->member_msb_expr.get(), scope);
                            uint64_t b_lsb = ca->member_lsb_expr ? eval_const_expr(ca->member_lsb_expr.get(), scope) : b_msb;
                            uint64_t sub_lsb = std::min(b_msb, b_lsb);
                            int64_t base_olow = (m_ew > 1) ? m_olow : m_lsb;
                            if (base_olow > 0 && sub_lsb >= (uint64_t)base_olow) sub_lsb -= (uint64_t)base_olow;
                            uint32_t sub_w = (b_msb >= b_lsb) ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                            slice.offset += (uint32_t)sub_lsb * m_ew;
                            slice.width = sub_w * m_ew;
                        }
                    }
                }
                auto new_ca = std::make_unique<ContinuousAssignNode>(ca->target_name, ca->rhs->clone());
                auto rhs_ptr = new_ca->rhs.get();
                result.generated_continuous_assigns.push_back(std::move(new_ca));
                result.continuous_assigns.push_back({scope, slice, rhs_ptr});
            } else {
                uint32_t bit_off = 0, bit_w = 0;
                if (auto idx = dynamic_cast<IndexSelectNode*>(ca->target_index_expr.get())) {
                    if (idx->has_bit_select && idx->bit_msb_expr) {
                        try {
                            uint64_t b_msb = eval_const_expr(idx->bit_msb_expr.get(), scope);
                            uint64_t b_lsb = idx->bit_lsb_expr ? eval_const_expr(idx->bit_lsb_expr.get(), scope) : b_msb;
                            if (idx->is_plus_colon) {
                                bit_off = (uint32_t)b_msb;
                                bit_w = (uint32_t)b_lsb;
                            } else if (idx->is_minus_colon) {
                                bit_off = (uint32_t)(b_msb - b_lsb + 1);
                                bit_w = (uint32_t)b_lsb;
                            } else {
                                bit_off = (uint32_t)std::min(b_msb, b_lsb);
                                bit_w = (b_msb >= b_lsb) ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                            }
                        } catch (...) {}
                    }
                }
                result.memory_continuous_assigns.push_back({scope, ca->target_name, ca->target_index_expr->clone(), ca->rhs->clone(), ca->member_name, bit_off, bit_w});
            }
            continue;
        }
        {
            std::string t_id = scope + "." + ca->target_name;
            if (result.string_net_names.find(t_id) != result.string_net_names.end() ||
                result.string_net_names.find(ca->target_name) != result.string_net_names.end()) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: string variable '" + ca->target_name + "' driven by continuous assignment per IEEE 1800-2023 section 6.16");
            }
        }
        check_expr(ca->rhs.get());
        size_t target_id = (size_t)-1;
        std::string effective_member = ca->member_name;
        {
            std::string full_combined = effective_member.empty() ? ca->target_name : (ca->target_name + "." + effective_member);
            size_t tid = get_net_id(scope, full_combined);
            if (tid != (size_t)-1) {
                target_id = tid;
                effective_member = "";
            } else {
                std::string tname = full_combined;
                size_t dot_pos = tname.rfind('.');
                std::string memb = "";
                while (dot_pos != std::string::npos) {
                    std::string base = tname.substr(0, dot_pos);
                    memb = tname.substr(dot_pos + 1);
                    size_t bid = get_net_id(scope, base);
                    if (bid != (size_t)-1) {
                        target_id = bid;
                        effective_member = memb;
                        break;
                    }
                    dot_pos = tname.rfind('.', dot_pos - 1);
                }
            }
        }
        if (target_id != (size_t)-1) {
            uint32_t off = 0;
            uint32_t len = result.netlist[target_id].width;
            int64_t memb_lsb = 0;
            uint32_t memb_ew = 1;
            int64_t memb_olow = 0;
            if (!effective_member.empty()) {
                resolve_struct_member_slice(target_id, effective_member, scope, off, len, memb_lsb, &memb_ew, &memb_olow);
            }
            if (ca->has_member_select && ca->member_msb_expr) {
                uint64_t b_msb = eval_const_expr(ca->member_msb_expr.get(), scope);
                uint64_t b_lsb = ca->member_lsb_expr ? eval_const_expr(ca->member_lsb_expr.get(), scope) : b_msb;
                uint64_t sub_lsb = std::min(b_msb, b_lsb);
                int64_t base_olow = (memb_ew > 1) ? memb_olow : memb_lsb;
                if (base_olow > 0 && sub_lsb >= (uint64_t)base_olow) sub_lsb -= (uint64_t)base_olow;
                uint32_t sub_w = (b_msb >= b_lsb) ? (uint32_t)(b_msb - b_lsb + 1) : (uint32_t)(b_lsb - b_msb + 1);
                off += (uint32_t)sub_lsb * memb_ew;
                len = sub_w * memb_ew;
            }
            auto new_ca = std::make_unique<ContinuousAssignNode>(ca->target_name, ca->rhs->clone());
            auto rhs_ptr = new_ca->rhs.get();
            result.generated_continuous_assigns.push_back(std::move(new_ca));
            result.continuous_assigns.push_back({scope, {target_id, off, len}, rhs_ptr});
        } else {
            auto mem_it = result.memory_map.find(scoped_target);
            if (mem_it == result.memory_map.end()) mem_it = result.memory_map.find(ca->target_name);
            if (mem_it != result.memory_map.end()) {
                uint32_t depth = mem_it->second.depth;
                if (auto ucn = dynamic_cast<UnpackedConcatNode*>(ca->rhs.get())) {
                    if (ucn->is_pattern && !ucn->elements.empty()) {
                        bool all_pos = true;
                        for (const auto& elem : ucn->elements) {
                            if (dynamic_cast<PatternMemberNode*>(elem.get())) {
                                all_pos = false;
                                break;
                            }
                        }
                        if (all_pos && ucn->elements.size() != depth) {
                            throw std::runtime_error("Number of elements in array assignment pattern does not match array size for '" + ca->target_name + "' per IEEE 1800-2023 10.9");
                        }
                    }
                }
                for (uint32_t k = 0; k < depth; ++k) {
                    auto idx_node = std::make_unique<NumberNode>(k, 32);
                    std::unique_ptr<ExpressionNode> rhs_elem = nullptr;
                    if (auto id_rhs = dynamic_cast<IdentifierNode*>(ca->rhs.get())) {
                        rhs_elem = std::make_unique<IndexSelectNode>(id_rhs->name, std::make_unique<NumberNode>(k, 32));
                    } else if (auto ucn = dynamic_cast<UnpackedConcatNode*>(ca->rhs.get())) {
                        if (k < ucn->elements.size()) {
                            rhs_elem = ucn->elements[k]->clone();
                        } else {
                            rhs_elem = ca->rhs->clone();
                        }
                    } else {
                        rhs_elem = ca->rhs->clone();
                    }
                    result.memory_continuous_assigns.push_back({scope, ca->target_name, std::move(idx_node), std::move(rhs_elem), ca->member_name});
                }
            } else if (ca->target_name.find('.') == std::string::npos && effective_member.empty()) {
                std::string full_target = scope.empty() ? ca->target_name : (scope + "." + ca->target_name);
                target_id = get_or_create_net(full_target, 1, false, NetKind::WIRE);
                auto new_ca = std::make_unique<ContinuousAssignNode>(ca->target_name, ca->rhs->clone());
                auto rhs_ptr = new_ca->rhs.get();
                result.generated_continuous_assigns.push_back(std::move(new_ca));
                result.continuous_assigns.push_back({scope, {target_id, 0, 1}, rhs_ptr});
            }
        }
    }

    // IEEE 1800-2023 §10.6: Process alias statements
    for (auto& al : mod->aliases) {
        if (al->aliased_exprs.size() < 2) continue;
        NetSliceRef first_ref = resolve_slice_ref(al->aliased_exprs[0].get(), scope);
        if (result.netlist[first_ref.net_id].kind == NetKind::VAR) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: alias operand is a variable, only nets are permitted per IEEE 1800-2023 section 10.6");
        }
        for (size_t k = 1; k < al->aliased_exprs.size(); ++k) {
            NetSliceRef ref = resolve_slice_ref(al->aliased_exprs[k].get(), scope);
            if (result.netlist[ref.net_id].kind == NetKind::VAR) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: alias operand is a variable, only nets are permitted per IEEE 1800-2023 section 10.6");
            }
            if (ref.width != first_ref.width) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: bit width mismatch between aliased nets per IEEE 1800-2023 section 10.6");
            }
            NetKind k1 = result.netlist[first_ref.net_id].kind;
            NetKind k2 = result.netlist[ref.net_id].kind;
            if ((k1 == NetKind::WAND && k2 == NetKind::WOR) || (k1 == NetKind::WOR && k2 == NetKind::WAND)) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: net type mismatch in alias per IEEE 1800-2023 section 10.6");
            }
            if (first_ref.offset == 0 && ref.offset == 0 &&
                first_ref.width == result.netlist[first_ref.net_id].width &&
                ref.width == result.netlist[ref.net_id].width) {
                alias_pairs.push_back(NetAliasPair(first_ref.net_id, ref.net_id, al->declaring_file, al->declaring_line));
            } else {
                result.slice_bindings.push_back({first_ref, ref});
                result.slice_bindings.push_back({ref, first_ref});
            }
        }
    }

    for (auto& g : mod->gates) {
        GateInstance gi;
        gi.type = g->type;
        gi.scope = scope;
        gi.udp_name = g->udp_name;
        gi.instance_name = g->instance_name;
        gi.out_target = resolve_slice_ref(g->out_expr.get(), scope);
        if (result.netlist[gi.out_target.net_id].kind == NetKind::VAR) {
            throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: gate or primitive output cannot drive variable/reg '" + result.netlist[gi.out_target.net_id].name + "' per IEEE 1800-2023 section 28 & 29");
        }
        for (auto& ie : g->in_exprs) {
            if (auto id = dynamic_cast<IdentifierNode*>(ie.get())) {
                resolve_slice_ref(id, scope);
            }
            gi.in_exprs.push_back(ie.get());
        }
        result.gates.push_back(gi);
    }

    for (auto& pd : mod->path_delays) {
        uint64_t base_delay = eval_const_expr(pd->delay_expr.get(), scope);
        uint64_t delay_ticks = base_delay * Lexer::get_timescale_ratio();
        for (const auto& s_name : pd->sources) {
            std::string scoped_s = scope + "." + s_name;
            auto it_s = result.net_map.find(scoped_s);
            if (it_s == result.net_map.end()) continue;
            size_t s_id = it_s->second;
            if (result.netlist[s_id].kind == NetKind::VAR) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: specify path terminal '" + scoped_s + "' cannot be a variable/reg per IEEE 1800-2023 section 32");
            }
            for (const auto& d_name : pd->destinations) {
                std::string scoped_d = scope + "." + d_name;
                auto it_d = result.net_map.find(scoped_d);
                if (it_d == result.net_map.end()) continue;
                size_t d_id = it_d->second;
                if (result.netlist[d_id].kind == NetKind::VAR) {
                    throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: specify path terminal '" + scoped_d + "' cannot be a variable/reg per IEEE 1800-2023 section 32");
                }
                ModulePathDelay mpd;
                mpd.src_net_id = s_id;
                mpd.dst_net_id = d_id;
                mpd.cond_expr = pd->cond_expr.get();
                mpd.scope = scope;
                mpd.delay_ticks = delay_ticks;
                result.module_path_delays.push_back(mpd);
                result.netlist[d_id].value = LogicVal::make_x(result.netlist[d_id].width);
                result.netlist[d_id].prev_value = LogicVal::make_x(result.netlist[d_id].width);
            }
        }
    }

    elaborate_module_timing_checks(result, mod, scope, [&](ExpressionNode* e) { return eval_const_expr(e, scope); });

    for (const auto& ev_name : mod->events) {
        std::string scoped_ev = scope + "." + ev_name;
        size_t ev_id = result.named_events.size();
        result.named_events.push_back({scoped_ev, (uint64_t)-1, {}});
        result.named_event_map[scoped_ev] = ev_id;
        if (result.named_event_map.find(ev_name) == result.named_event_map.end()) {
            result.named_event_map[ev_name] = ev_id;
        }
    }

    for (auto& cb_node : mod->clocking_blocks) {
        ClockingBlockInstance cb_inst;
        cb_inst.name = cb_node->name;
        cb_inst.scope = scope;
        cb_inst.is_default = cb_node->is_default;
        cb_inst.clock_edge = cb_node->clock_edge;
        cb_inst.clock_signal = cb_node->clock_signal;
        cb_inst.default_input_skew = cb_node->default_input_skew;
        cb_inst.default_output_skew = cb_node->default_output_skew;

        uint64_t timescale_ratio = Lexer::get_timescale_ratio();
        if (timescale_ratio == 0) timescale_ratio = 1;

        if (cb_node->default_input_skew == "1step") {
            cb_inst.default_input_skew_type = SkewType::STEP;
        }

        uint64_t def_out_ticks = 0;
        if (!cb_node->default_output_skew.empty() && cb_node->default_output_skew != "0" && cb_node->default_output_skew != "1step") {
            try {
                def_out_ticks = std::stoull(cb_node->default_output_skew) * timescale_ratio;
            } catch (...) {}
        }
        cb_inst.default_output_skew_ticks = def_out_ticks;

        std::string clk_scoped = scope.empty() ? cb_node->clock_signal : (scope + "." + cb_node->clock_signal);
        if (result.net_map.find(clk_scoped) != result.net_map.end()) {
            cb_inst.clock_net_id = result.net_map.at(clk_scoped);
        } else if (result.net_map.find(cb_node->clock_signal) != result.net_map.end()) {
            cb_inst.clock_net_id = result.net_map.at(cb_node->clock_signal);
        }

        for (const auto& item : cb_node->items) {
            ClockingSignalInfo sinfo;
            sinfo.direction = item.direction;
            sinfo.signal_name = item.signal_name;
            std::string eff_skew = item.skew.empty() 
                ? (item.direction == "input" ? cb_node->default_input_skew : cb_node->default_output_skew) 
                : item.skew;
            sinfo.skew = eff_skew;

            if (eff_skew == "1step" || eff_skew == "#1step") {
                sinfo.is_1step = true;
                sinfo.skew_type = SkewType::STEP;
                sinfo.skew_ticks = 0;
            } else if (!eff_skew.empty() && eff_skew != "0") {
                sinfo.skew_type = SkewType::TIME;
                try {
                    sinfo.skew_ticks = std::stoull(eff_skew) * timescale_ratio;
                } catch (...) {
                    sinfo.skew_ticks = 0;
                }
            } else {
                sinfo.skew_type = SkewType::NONE;
                sinfo.skew_ticks = 0;
            }

            std::string sig_scoped = scope.empty() ? item.signal_name : (scope + "." + item.signal_name);
            if (result.net_map.find(sig_scoped) != result.net_map.end()) {
                sinfo.net_id = result.net_map.at(sig_scoped);
            } else if (result.net_map.find(item.signal_name) != result.net_map.end()) {
                sinfo.net_id = result.net_map.at(item.signal_name);
            }
            cb_inst.signals[item.signal_name] = sinfo;
            cb_inst.signal_names.push_back(item.signal_name);
        }

        size_t cb_idx = result.clocking_blocks.size();
        result.clocking_blocks.push_back(std::move(cb_inst));
        std::string full_cb_name = scope.empty() ? cb_node->name : (scope + "." + cb_node->name);
        result.clocking_block_map[full_cb_name] = cb_idx;
        result.clocking_block_map[cb_node->name] = cb_idx;

        if (cb_node->is_default || mod->default_clocking_name == cb_node->name) {
            result.default_clocking_map[scope] = cb_idx;
        }
    }

    std::function<void(StatementNode*)> check_dcns = [&](StatementNode* s) {
        if (!s) return;
        if (auto cd = dynamic_cast<CycleDelayStatementNode*>(s)) {
            if (cd->clocking_name.empty()) {
                if (mod->default_clocking_name.empty()) {
                    throw std::runtime_error("[CAS-DTINPCIL] [CAS-DCNS] Default clocking not specified: Cycle delay operator requires a default clocking to be specified.");
                }
            } else {
                if (mod->clocking_block_map.find(cd->clocking_name) == mod->clocking_block_map.end()) {
                    throw std::runtime_error("[CAS-DTINPCIL] [CAS-DCNS] Default clocking not specified: Cycle delay operator requires a default clocking to be specified.");
                }
            }
        } else if (auto blk = dynamic_cast<BlockStatementNode*>(s)) {
            for (auto& child : blk->statements) check_dcns(child.get());
        } else if (auto if_s = dynamic_cast<IfStatementNode*>(s)) {
            for (auto& child : if_s->then_branch) check_dcns(child.get());
            for (auto& child : if_s->else_branch) check_dcns(child.get());
        } else if (auto for_s = dynamic_cast<ForStatementNode*>(s)) {
            for (auto& child : for_s->body) check_dcns(child.get());
        } else if (auto wh_s = dynamic_cast<WhileStatementNode*>(s)) {
            for (auto& child : wh_s->body) check_dcns(child.get());
        } else if (auto rep_s = dynamic_cast<RepeatStatementNode*>(s)) {
            for (auto& child : rep_s->body) check_dcns(child.get());
        } else if (auto fo_s = dynamic_cast<ForeverStatementNode*>(s)) {
            for (auto& child : fo_s->body) check_dcns(child.get());
        } else if (auto fork_s = dynamic_cast<ForkStatementNode*>(s)) {
            for (auto& child : fork_s->branches) check_dcns(child.get());
        }
    };
    std::unordered_map<std::string, bool> is_string_sig;
    for (const auto& s : mod->signals) {
        if (s.type_name == "string") {
            is_string_sig[s.name] = true;
        }
    }
    std::function<void(const StatementNode*)> check_string_assigns = [&](const StatementNode* s) {
        if (!s) return;
        if (auto ba = dynamic_cast<const BlockingAssignNode*>(s)) {
            if (!ba->lhs_targets.empty()) {
                const std::string& tgt = ba->lhs_targets[0];
                if (!is_string_sig[tgt]) {
                    if (auto id_rhs = dynamic_cast<const IdentifierNode*>(ba->rhs.get())) {
                        if (is_string_sig[id_rhs->name]) {
                            throw std::runtime_error("String variable '" + id_rhs->name + "' cannot be assigned to integral variable '" + tgt + "' per IEEE 1800-2023 section 6.16");
                        }
                    }
                }
            }
        } else if (auto nba = dynamic_cast<const NonBlockingAssignNode*>(s)) {
            if (!is_string_sig[nba->target]) {
                if (auto id_rhs = dynamic_cast<const IdentifierNode*>(nba->rhs.get())) {
                    if (is_string_sig[id_rhs->name]) {
                        throw std::runtime_error("String variable '" + id_rhs->name + "' cannot be assigned to integral variable '" + nba->target + "' per IEEE 1800-2023 section 6.16");
                    }
                }
            }
        } else if (auto blk = dynamic_cast<const BlockStatementNode*>(s)) {
            for (const auto& sub : blk->statements) check_string_assigns(sub.get());
        } else if (auto ifs = dynamic_cast<const IfStatementNode*>(s)) {
            for (const auto& sub : ifs->then_branch) check_string_assigns(sub.get());
            for (const auto& sub : ifs->else_branch) check_string_assigns(sub.get());
        } else if (auto fors = dynamic_cast<const ForStatementNode*>(s)) {
            for (const auto& sub : fors->body) check_string_assigns(sub.get());
        } else if (auto whs = dynamic_cast<const WhileStatementNode*>(s)) {
            for (const auto& sub : whs->body) check_string_assigns(sub.get());
        } else if (auto frk = dynamic_cast<const ForkStatementNode*>(s)) {
            for (const auto& sub : frk->branches) check_string_assigns(sub.get());
        }
    };
    for (auto& proc : mod->processes) {
        for (auto& s : proc->body) {
            check_string_assigns(s.get());
            check_dcns(s.get());
        }
    }
    for (auto& t : mod->tasks) {
        for (auto& s : t->body) {
            check_dcns(s.get());
        }
    }

    for (auto& proc : mod->processes) {
        for (const auto& sens : proc->sensitivity_list) {
            if (sens.edge == EdgeType::POSEDGE || sens.edge == EdgeType::NEGEDGE) {
                size_t nid = resolve_target_net_id(sens.signal_name, scope);
                if (nid != (size_t)-1 && (result.netlist[nid].type_name == "real" || result.netlist[nid].type_name == "shortreal" || result.netlist[nid].value.is_real)) {
                    throw std::runtime_error("Edge event control (posedge/negedge) illegal on real type: '" + sens.signal_name + "' per IEEE 1800-2023 6.12");
                }
            }
        }
        auto proc_copy = proc->clone();
        if (proc_copy->type == ProcessType::SEQUENTIAL && !proc_copy->sensitivity_list.empty()) {
            bool all_events = true;
            for (const auto& sens : proc_copy->sensitivity_list) {
                std::string scoped_sig = scope.empty() ? sens.signal_name : (scope + "." + sens.signal_name);
                if (result.named_event_map.find(scoped_sig) == result.named_event_map.end() &&
                    result.named_event_map.find(sens.signal_name) == result.named_event_map.end()) {
                    all_events = false;
                    break;
                }
            }
            if (all_events) {
                proc_copy->type = ProcessType::ALWAYS;
                std::vector<std::unique_ptr<StatementNode>> new_body;
                new_body.push_back(std::make_unique<EventControlStatementNode>(proc_copy->sensitivity_list[0].edge, proc_copy->sensitivity_list[0].signal_name));
                for (auto& s : proc_copy->body) {
                    new_body.push_back(std::move(s));
                }
                proc_copy->body = std::move(new_body);
                proc_copy->sensitivity_list.clear();
            }
        }
        if (proc_copy->type == ProcessType::ALWAYS && proc_copy->sensitivity_list.empty()) {
            bool has_timing = false;
            for (const auto& s : proc_copy->body) {
                if (stmt_has_timing_control(s.get())) { has_timing = true; break; }
            }
            if (!has_timing) {
                throw std::runtime_error("error: always process does not have any delay. A runtime infinite loop will occur. Elaboration failed");
            }
        }
        BoundProcess bp(scope, proc_copy.get(), 0, false);
        bp.module_wildcard_imports = mod->wildcard_imports;
        bp.module_explicit_imports = mod->explicit_imports;
        bp.pid = result.processes.size();
        if (mod->is_program) {
            bp.is_reactive = true;
            bp.is_program_process = true;
        }
        result.generated_processes.push_back(std::move(proc_copy));
        bp.proc = result.generated_processes.back().get();
        for (const auto& s : bp.proc->body) {
            if (auto blk = dynamic_cast<BlockStatementNode*>(s.get())) {
                if (!blk->name.empty()) bp.named_blocks.push_back(blk->name);
            }
        }
        result.processes.push_back(std::move(bp));
    }

    // IEEE 1800-2023 §27: Unroll generate blocks
    for (auto& gnode : mod->generate_nodes) {
        unroll_generate_node(gnode.get(), scope, "", 0, false, debug_out);
    }
    elaborate_module_sva(result, mod, scope);

    for (auto& inst : mod->instantiations) {
        auto it = module_defs.find(inst->module_type);
        if (it == module_defs.end() || !it->second->is_interface) {
            elaborate_instantiation_node(inst.get(), scope, module_defs, debug_out);
        }
    }
}
