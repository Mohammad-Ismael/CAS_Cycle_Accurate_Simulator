#include "../include/engine.hpp"
#include "../include/frontend/lexer.hpp"
#include "../include/kernel/logic_ops.hpp"
#include "../include/kernel/codegen.hpp"
#include "../include/kernel/native_jit.hpp"
#include "../include/kernel/llvm_jit.hpp"
#include "../include/kernel/vpi_runtime.hpp"

#include <algorithm>
#if defined(__linux__) || defined(__unix__) || defined(__APPLE__)
#include <elf.h>
#include <fcntl.h>
#include <unistd.h>
#endif

Engine::Engine() : evaluator(*this), scheduler(*this) {}

void Engine::load_elaboration(ElaborationResult&& elab_res) {
    netlist = std::move(elab_res.netlist);
    net_map = std::move(elab_res.net_map);
    canonical_net_map = std::move(elab_res.canonical_net_map);
    alias_members = std::move(elab_res.alias_members);
    slice_bindings = std::move(elab_res.slice_bindings);
    memory_bindings = std::move(elab_res.memory_bindings);
    memory_continuous_assigns = std::move(elab_res.memory_continuous_assigns);
    generated_processes = std::move(elab_res.generated_processes);
    generated_continuous_assigns = std::move(elab_res.generated_continuous_assigns);
    continuous_assigns = std::move(elab_res.continuous_assigns);
    resolved_continuous_assigns.clear();
    std::unordered_map<uint64_t, size_t> slice_to_rca;
    for (const auto& ca : continuous_assigns) {
        uint64_t key = ((uint64_t)ca.target.net_id << 32) | ((uint64_t)ca.target.offset << 16) | (uint64_t)ca.target.width;
        auto it = slice_to_rca.find(key);
        ContinuousAssignDriver drv;
        drv.is_gate = false;
        drv.gate_idx = 0;
        drv.scope = ca.scope;
        drv.rhs = ca.rhs;
        if (it == slice_to_rca.end()) {
            size_t idx = resolved_continuous_assigns.size();
            slice_to_rca[key] = idx;
            ResolvedContinuousAssign rca;
            rca.target = ca.target;
            rca.drivers.push_back(drv);
            resolved_continuous_assigns.push_back(std::move(rca));
        } else {
            resolved_continuous_assigns[it->second].drivers.push_back(drv);
        }
    }
    gates = std::move(elab_res.gates);
    for (size_t g_idx = 0; g_idx < gates.size(); ++g_idx) {
        const auto& g = gates[g_idx];
        uint64_t key = ((uint64_t)g.out_target.net_id << 32) | ((uint64_t)g.out_target.offset << 16) | (uint64_t)g.out_target.width;
        auto it = slice_to_rca.find(key);
        ContinuousAssignDriver drv;
        drv.is_gate = true;
        drv.gate_idx = g_idx;
        drv.scope = g.scope;
        drv.rhs = nullptr;
        if (it == slice_to_rca.end()) {
            size_t idx = resolved_continuous_assigns.size();
            slice_to_rca[key] = idx;
            ResolvedContinuousAssign rca;
            rca.target = g.out_target;
            rca.drivers.push_back(drv);
            resolved_continuous_assigns.push_back(std::move(rca));
        } else {
            resolved_continuous_assigns[it->second].drivers.push_back(drv);
        }
    }
    module_path_delays = std::move(elab_res.module_path_delays);
    timing_checks = std::move(elab_res.timing_checks);
    var_dimensions = std::move(elab_res.var_dimensions);
    memory_map = std::move(elab_res.memory_map);
    queue_map = std::move(elab_res.queue_map);
    queue_names.clear();
    for (const auto& kv : queue_map) {
        auto d = kv.first.rfind('.');
        queue_names.insert((d != std::string::npos) ? kv.first.substr(d + 1) : kv.first);
        queue_names.insert(kv.first);
    }
    dynamic_array_map = std::move(elab_res.dynamic_array_map);
    dynamic_array_names.clear();
    for (const auto& kv : dynamic_array_map) {
        auto d = kv.first.rfind('.');
        dynamic_array_names.insert((d != std::string::npos) ? kv.first.substr(d + 1) : kv.first);
        dynamic_array_names.insert(kv.first);
    }
    assoc_array_map = std::move(elab_res.assoc_array_map);
    assoc_array_names.clear();
    for (const auto& kv : assoc_array_map) {
        auto d = kv.first.rfind('.');
        assoc_array_names.insert((d != std::string::npos) ? kv.first.substr(d + 1) : kv.first);
        assoc_array_names.insert(kv.first);
    }
    timescale_map = std::move(elab_res.timescale_map);
    global_prec_fs = elab_res.global_prec_fs;
    scopes_with_timeunit = std::move(elab_res.scopes_with_timeunit);
    scope_cu_id = std::move(elab_res.scope_cu_id);
    task_map = std::move(elab_res.task_map);
    param_map = std::move(elab_res.param_map);
    param_val_map = std::move(elab_res.param_val_map);
    processes = std::move(elab_res.processes);
    for (auto& bp : processes) {
        bp.cached_time_unit_fs = get_scope_timeunit_fs(bp.scope);
        bp.cached_delay_scale = (global_prec_fs > 0)
            ? (double)bp.cached_time_unit_fs / (double)global_prec_fs
            : 1.0;
    }
    for (auto& rtc : timing_checks) {
        uint64_t u_fs = get_scope_timeunit_fs(rtc.scope);
        uint64_t r = (global_prec_fs > 0 && u_fs >= global_prec_fs) ? (u_fs / global_prec_fs) : 1;
        rtc.limit_ticks *= r;
        rtc.threshold_ticks *= r;
    }
    comb_target_net_ids = std::move(elab_res.comb_target_net_ids);
    function_map = std::move(elab_res.function_map);
    unbounded_params = std::move(elab_res.unbounded_params);
    named_events = std::move(elab_res.named_events);
    named_event_map = std::move(elab_res.named_event_map);
    enum_types = std::move(elab_res.enum_types);
    var_to_enum_type = std::move(elab_res.var_to_enum_type);
    enum_constant_map = std::move(elab_res.enum_constant_map);
    struct_types = std::move(elab_res.struct_types);
    var_to_struct_type = std::move(elab_res.var_to_struct_type);
    simple_types = std::move(elab_res.simple_types);
    unpacked_array_types = std::move(elab_res.unpacked_array_types);
    interface_port_map = std::move(elab_res.interface_port_map);
    modport_binding_map = std::move(elab_res.modport_binding_map);
    clocking_blocks = std::move(elab_res.clocking_blocks);
    clocking_block_map = std::move(elab_res.clocking_block_map);
    default_clocking_map = std::move(elab_res.default_clocking_map);
    class_defs = std::move(elab_res.class_defs);
    class_handle_names = std::move(elab_res.class_handle_names);
    var_to_class_type = std::move(elab_res.var_to_class_type);
    for (const auto& ich : elab_res.initial_class_handles) {
        auto obj = allocate_class_object(ich.second);
        if (ich.first < netlist.size()) {
            netlist[ich.first].value = LogicVal(64, obj->handle_id, 0);
            netlist[ich.first].prev_value = LogicVal(64, obj->handle_id, 0);
        }
    }
    covergroup_defs = std::move(elab_res.covergroup_defs);
    covergroup_handle_names = std::move(elab_res.covergroup_handle_names);
    var_to_covergroup_type = std::move(elab_res.var_to_covergroup_type);
    sva_assertions = std::move(elab_res.sva_assertions);
    property_defs = std::move(elab_res.property_defs);
    sequence_defs = std::move(elab_res.sequence_defs);
    assertion_names = std::move(elab_res.assertion_names);
    property_names = std::move(elab_res.property_names);
    sequence_names = std::move(elab_res.sequence_names);
    sva_local_var_names = std::move(elab_res.sva_local_var_names);
    dpi_import_map = std::move(elab_res.dpi_import_map);
    dpi_export_map = std::move(elab_res.dpi_export_map);
    chandle_names = std::move(elab_res.chandle_names);
    open_array_names = std::move(elab_res.open_array_names);
    semaphore_handle_names = std::move(elab_res.semaphore_handle_names);
    mailbox_handle_names = std::move(elab_res.mailbox_handle_names);
    interface_instances = std::move(elab_res.interface_instances);
    virtual_interface_names = std::move(elab_res.virtual_interface_names);
    for (size_t i = 0; i < processes.size(); ++i) {
        processes[i].pid = i;
    }
    active_scope_name = elab_res.top_scope;
    DpiRegistry::set_active_scope_by_name(active_scope_name);
    DpiRegistry::set_active_engine(this);
    bind_all_ast_nodes();
    build_fanout_graph();

    if (init_reg_mode != InitRegMode::X) {
        for (auto& net : netlist) {
            if (net.kind == NetKind::VAR) {
                if (init_reg_mode == InitRegMode::ZERO) {
                    net.value = LogicVal::make_known(net.width, 0, net.is_signed);
                } else if (init_reg_mode == InitRegMode::ONE) {
                    net.value = LogicVal::make_ones(net.width, net.is_signed);
                }
                net.prev_value = net.value;
            }
        }
        for (auto& kv : memory_map) {
            auto& mem = kv.second;
            for (auto& w : mem.words) {
                if (init_reg_mode == InitRegMode::ZERO) {
                    w = LogicVal::make_known(mem.word_width, 0, false);
                } else if (init_reg_mode == InitRegMode::ONE) {
                    w = LogicVal::make_ones(mem.word_width, false);
                }
            }
        }
    }
}

LogicVal Engine::dispatch_dpi_export(const std::string& c_name, const std::vector<LogicVal>& args) {
    std::string scope = DpiRegistry::get_active_scope_name();
    if (scope.empty()) {
        scope = active_scope_name;
    }
    if (scope.rfind("top.", 0) == 0) scope = scope.substr(4);
    else if (scope.rfind("TOP.", 0) == 0) scope = scope.substr(4);

    std::string sv_name = c_name;
    bool is_task = false;

    std::string scoped_export = scope.empty() ? c_name : (scope + "." + c_name);
    if (dpi_export_map.find(scoped_export) != dpi_export_map.end()) {
        sv_name = dpi_export_map[scoped_export]->sv_name;
        is_task = dpi_export_map[scoped_export]->is_task;
    } else if (scoped_export.rfind("top.", 0) == 0 && dpi_export_map.find(scoped_export.substr(4)) != dpi_export_map.end()) {
        sv_name = dpi_export_map[scoped_export.substr(4)]->sv_name;
        is_task = dpi_export_map[scoped_export.substr(4)]->is_task;
        scope = scope.substr(4);
    } else if (scoped_export.rfind("TOP.", 0) == 0 && dpi_export_map.find(scoped_export.substr(4)) != dpi_export_map.end()) {
        sv_name = dpi_export_map[scoped_export.substr(4)]->sv_name;
        is_task = dpi_export_map[scoped_export.substr(4)]->is_task;
        scope = scope.substr(4);
    } else if (dpi_export_map.find(c_name) != dpi_export_map.end()) {
        sv_name = dpi_export_map[c_name]->sv_name;
        is_task = dpi_export_map[c_name]->is_task;
    }

    std::string scoped_target = scope.empty() ? sv_name : (scope + "." + sv_name);
    FunctionNode* fn = nullptr;
    if (function_map.find(scoped_target) != function_map.end()) {
        fn = function_map[scoped_target];
    } else if (scoped_target.rfind("top.", 0) == 0 && function_map.find(scoped_target.substr(4)) != function_map.end()) {
        scoped_target = scoped_target.substr(4);
        fn = function_map[scoped_target];
    } else if (scoped_target.rfind("TOP.", 0) == 0 && function_map.find(scoped_target.substr(4)) != function_map.end()) {
        scoped_target = scoped_target.substr(4);
        fn = function_map[scoped_target];
    } else if (function_map.find(sv_name) != function_map.end()) {
        fn = function_map[sv_name];
    }

    if (fn) {
        bool is_real_ret = (fn->return_type_name == "real" || fn->return_type_name == "shortreal" ||
                            fn->return_type_name == "real_t" || fn->return_type_name == "shortreal_t");
        LogicVal ret = is_real_ret ? LogicVal::make_real(0.0) : LogicVal::make_known(fn->return_width, 0);
        bool ok = evaluator.get_expr_eval().eval_function(scoped_target, args, ret);
        if (!ok) {
            evaluator.get_expr_eval().eval_function(fn->name, args, ret);
        }
        scheduler.propagate_comb();
        return ret;
    }

    TaskNode* tn = nullptr;
    if (task_map.find(scoped_target) != task_map.end()) {
        tn = task_map[scoped_target];
    } else if (scoped_target.rfind("top.", 0) == 0 && task_map.find(scoped_target.substr(4)) != task_map.end()) {
        scoped_target = scoped_target.substr(4);
        tn = task_map[scoped_target];
    } else if (scoped_target.rfind("TOP.", 0) == 0 && task_map.find(scoped_target.substr(4)) != task_map.end()) {
        scoped_target = scoped_target.substr(4);
        tn = task_map[scoped_target];
    } else if (task_map.find(sv_name) != task_map.end()) {
        tn = task_map[sv_name];
    }

    if (tn) {
        std::string frame_name = (scope.empty() ? "" : (scope + ".")) + tn->name + "__call";
        evaluator.get_expr_eval().get_context().push_frame(frame_name);
        if (tn->ports.size() == 1 && tn->ports[0].width > 32 && args.size() > 1) {
            uint64_t combined_aval = 0;
            uint64_t combined_bval = 0;
            for (size_t k = 0; k < args.size() && k < 2; ++k) {
                combined_aval |= ((uint64_t)args[k].aval << (k * 32));
                combined_bval |= ((uint64_t)args[k].bval << (k * 32));
            }
            LogicVal wide_arg(tn->ports[0].width, combined_aval, combined_bval, tn->ports[0].is_signed);
            evaluator.get_expr_eval().get_context().declare_local(tn->ports[0].name, tn->ports[0].width, tn->ports[0].is_signed, tn->ports[0].type_name);
            evaluator.get_expr_eval().get_context().set_local_value(tn->ports[0].name, wide_arg);
        } else {
            for (size_t i = 0; i < tn->ports.size() && i < args.size(); ++i) {
                evaluator.get_expr_eval().get_context().declare_local(tn->ports[i].name, tn->ports[i].width, tn->ports[i].is_signed, tn->ports[i].type_name);
                evaluator.get_expr_eval().get_context().set_local_value(tn->ports[i].name, args[i]);
            }
        }
        BoundProcess bp{scope.empty() ? tn->scope : scope, nullptr, 0, false};
        for (auto& s : tn->body) {
            evaluator.execute_statement(s.get(), bp);
            if (!scheduler.is_active()) break;
        }
        evaluator.get_expr_eval().get_context().pop_frame();
        scheduler.propagate_comb();
        return LogicVal(0, 0, 0);
    }

    throw std::runtime_error("[DPI-FNF] Exported routine '" + c_name + "' (SV target: '" + sv_name + "') not found in scope '" + scope + "'");
}

static std::string json_escape_str(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out += c;
    }
    return out;
}

void Engine::record_display_location(const char* kind, const std::string& file, int line) {
    if (!display_loc_out || file.empty() || line <= 0) return;
    *display_loc_out << "{\"kind\":\"" << (kind ? kind : "$display")
                     << "\",\"file\":\"" << json_escape_str(file)
                     << "\",\"line\":" << line
                     << ",\"time\":" << get_sim_time() << "}\n";
}

void Engine::export_topology_json(const std::vector<std::unique_ptr<ModuleNode>>& modules,
                                  const std::string& top_module_name,
                                  const std::string& path) const {
    std::ofstream out(path);
    if (!out.is_open()) return;
    out << "{\n";
    out << "  \"top_module\": \"" << json_escape_str(top_module_name) << "\",\n";
    out << "  \"summary\": {\n";
    out << "    \"nets\": " << netlist.size() << ",\n";
    out << "    \"processes\": " << processes.size() << ",\n";
    out << "    \"continuous_assigns\": " << continuous_assigns.size() << ",\n";
    out << "    \"memories\": " << memory_map.size() << ",\n";
    out << "    \"slice_bindings\": " << slice_bindings.size() << "\n";
    out << "  },\n";
    out << "  \"modules\": [\n";
    for (size_t mi = 0; mi < modules.size(); ++mi) {
        const auto& mod = modules[mi];
        if (!mod) continue;
        out << "    {\n";
        out << "      \"name\": \"" << json_escape_str(mod->name) << "\",\n";
        out << "      \"file\": \"" << json_escape_str(mod->defined_in_file) << "\",\n";
        out << "      \"line\": " << mod->defined_on_line << ",\n";
        out << "      \"nets_count\": " << mod->signals.size() << ",\n";
        out << "      \"processes_count\": " << mod->processes.size() << ",\n";
        out << "      \"ports\": [";
        for (size_t pi = 0; pi < mod->ports.size(); ++pi) {
            const auto& p = mod->ports[pi];
            if (pi > 0) out << ", ";
            out << "{\"name\":\"" << json_escape_str(p.name)
                << "\",\"direction\":\"" << json_escape_str(p.direction) << "\"}";
        }
        out << "]\n";
        out << "    }" << (mi + 1 < modules.size() ? "," : "") << "\n";
    }
    out << "  ]\n";
    out << "}\n";
}

void Engine::elaborate(std::vector<std::unique_ptr<ModuleNode>>& modules,
                       const std::string& top_module_name,
                       std::ostream* debug_out) {
    auto t_start = std::chrono::high_resolution_clock::now();
    Elaborator elaborator;
    elaborator.top_param_overrides = top_param_overrides;
    auto elab_res = elaborator.elaborate(modules, top_module_name, debug_out);
    auto t_elab = std::chrono::high_resolution_clock::now();
    load_elaboration(std::move(elab_res));
    auto t_load = std::chrono::high_resolution_clock::now();
    if (!work_dir.empty()) {
        std::string resolved_top = top_module_name;
        if (resolved_top.empty() && !modules.empty() && modules[0]) {
            resolved_top = modules[0]->name;
        }
        export_topology_json(modules, resolved_top, work_dir + "/topology.json");
    }
    if (elab_log_out) {
        *elab_log_out << "[TIMING] elaborator.elaborate=" << std::chrono::duration<double, std::milli>(t_elab - t_start).count() << " ms"
                      << " load_elaboration=" << std::chrono::duration<double, std::milli>(t_load - t_elab).count() << " ms\n";
    }
}

std::string Engine::resolve_scoped_name(const std::string& scope, const std::string& name) const {
    size_t dot_pos = name.find('.');
    while (dot_pos != std::string::npos) {
        std::string prefix = name.substr(0, dot_pos);
        std::string suffix = name.substr(dot_pos + 1);
        std::string scoped_prefix = scope.empty() ? prefix : (scope + "." + prefix);

        auto it = interface_port_map.find(scoped_prefix);
        if (it != interface_port_map.end()) {
            std::string bound = it->second;
            while (interface_port_map.find(bound) != interface_port_map.end()) {
                bound = interface_port_map.at(bound);
            }
            return bound + "." + suffix;
        }
        auto it2 = interface_port_map.find(prefix);
        if (it2 != interface_port_map.end()) {
            std::string bound = it2->second;
            while (interface_port_map.find(bound) != interface_port_map.end()) {
                bound = interface_port_map.at(bound);
            }
            return bound + "." + suffix;
        }
        size_t bpos = prefix.find('[');
        if (bpos != std::string::npos) {
            std::string base_prefix = prefix.substr(0, bpos);
            std::string idx_str = prefix.substr(bpos);
            std::string scoped_base = scope.empty() ? base_prefix : (scope + "." + base_prefix);
            auto it_b = interface_port_map.find(scoped_base);
            if (it_b != interface_port_map.end()) {
                std::string bound = it_b->second + idx_str;
                while (interface_port_map.find(bound) != interface_port_map.end()) {
                    bound = interface_port_map.at(bound);
                }
                return bound + "." + suffix;
            }
            auto it_b2 = interface_port_map.find(base_prefix);
            if (it_b2 != interface_port_map.end()) {
                std::string bound = it_b2->second + idx_str;
                while (interface_port_map.find(bound) != interface_port_map.end()) {
                    bound = interface_port_map.at(bound);
                }
                return bound + "." + suffix;
            }
        }
        dot_pos = name.find('.', dot_pos + 1);
    }
    return scope.empty() ? name : (scope + "." + name);
}

size_t Engine::get_net_id(const std::string& scope, const std::string& name) const {
    static thread_local std::unordered_map<std::string, size_t> s_net_id_cache;
    std::string cache_key;
    cache_key.reserve(scope.size() + name.size() + 1);
    cache_key.append(scope);
    cache_key.push_back('\0');
    cache_key.append(name);
    auto it_c = s_net_id_cache.find(cache_key);
    if (it_c != s_net_id_cache.end()) return it_c->second;

    auto do_lookup = [&]() -> size_t {
        std::string cur_scope = scope;
        while (true) {
            std::string resolved = resolve_scoped_name(cur_scope, name);
            auto it = net_map.find(resolved);
            if (it != net_map.end()) return it->second;

            std::string scoped = cur_scope.empty() ? name : (cur_scope + "." + name);
            auto it3 = net_map.find(scoped);
            if (it3 != net_map.end()) return it3->second;

            if (!cur_scope.empty()) {
                std::string colon_scoped = cur_scope + "::" + name;
                auto itc = net_map.find(colon_scoped);
                if (itc != net_map.end()) return itc->second;
            }

            if (cur_scope.empty()) break;
            auto dot = cur_scope.rfind('.');
            if (dot == std::string::npos) cur_scope = "";
            else cur_scope = cur_scope.substr(0, dot);
        }

        auto it2 = net_map.find(name);
        if (it2 != net_map.end()) return it2->second;

        auto it_unit = net_map.find("$unit." + name);
        if (it_unit != net_map.end()) return it_unit->second;

        if (scope == "$unit" || scope.empty()) {
            for (const auto& pair : net_map) {
                auto d = pair.first.rfind('.');
                std::string uq = (d != std::string::npos) ? pair.first.substr(d + 1) : pair.first;
                if (uq == name) return pair.second;
            }
        }

        return (size_t)-1;
    };

    size_t res = do_lookup();
    s_net_id_cache[std::move(cache_key)] = res;
    return res;
}



void Engine::preload_dram_elf() {
#if defined(__linux__) || defined(__unix__) || defined(__APPLE__)
    std::string preload_elf = "";
    for (const auto& pa : plusargs) {
        if (pa.rfind("+PRELOAD=", 0) == 0) preload_elf = pa.substr(9);
        else if (pa.rfind("+elf_file=", 0) == 0 && preload_elf.empty()) preload_elf = pa.substr(10);
    }
    if (preload_elf.empty()) return;

    MemoryArray* dram_mem = nullptr;
    MemoryArray* init_val_mem = nullptr;
    for (auto& kv : memory_map) {
        if (kv.first.find("i_sram") != std::string::npos && kv.first.find("i_tc_sram_wrapper.i_tc_sram.sram") != std::string::npos) {
            dram_mem = &kv.second;
        }
        if (kv.first.find("i_sram") != std::string::npos && kv.first.find("i_tc_sram_wrapper.i_tc_sram.init_val") != std::string::npos) {
            init_val_mem = &kv.second;
        }
    }
    if (!dram_mem) {
        for (auto& kv : memory_map) {
            if (kv.first.find("sram") != std::string::npos && kv.second.words.size() >= 1024) {
                dram_mem = &kv.second;
                break;
            }
        }
    }
    if (!dram_mem) return;

    int fd = open(preload_elf.c_str(), O_RDONLY);
    if (fd < 0) return;
    Elf64_Ehdr ehdr;
    if (read(fd, &ehdr, sizeof(ehdr)) == sizeof(ehdr) &&
        ehdr.e_ident[EI_MAG0] == ELFMAG0 && ehdr.e_ident[EI_MAG1] == ELFMAG1 &&
        ehdr.e_ident[EI_MAG2] == ELFMAG2 && ehdr.e_ident[EI_MAG3] == ELFMAG3) {
        lseek(fd, ehdr.e_phoff, SEEK_SET);
        std::vector<Elf64_Phdr> phdrs(ehdr.e_phnum);
        if (read(fd, phdrs.data(), sizeof(Elf64_Phdr) * ehdr.e_phnum) == (ssize_t)(sizeof(Elf64_Phdr) * ehdr.e_phnum)) {
            size_t loaded_bytes = 0;
            for (const auto& ph : phdrs) {
                if (ph.p_type == PT_LOAD && ph.p_filesz > 0 && ph.p_vaddr >= 0x80000000ULL) {
                    uint64_t dram_offset = ph.p_vaddr - 0x80000000ULL;
                    std::vector<uint8_t> seg_data(ph.p_filesz);
                    lseek(fd, ph.p_offset, SEEK_SET);
                    if (read(fd, seg_data.data(), ph.p_filesz) == (ssize_t)ph.p_filesz) {
                        for (size_t k = 0; k < ph.p_filesz; ++k) {
                            size_t w_idx = (dram_offset + k) / 8;
                            size_t b_idx = (dram_offset + k) % 8;
                            if (dram_mem->is_valid_index((int64_t)w_idx)) {
                                size_t off = dram_mem->to_word_offset((int64_t)w_idx);
                                uint64_t mask = ~(0xFFULL << (b_idx * 8));
                                dram_mem->words[off].aval = (dram_mem->words[off].aval & mask) | ((uint64_t)seg_data[k] << (b_idx * 8));
                                dram_mem->words[off].bval &= mask;
                                if (init_val_mem && init_val_mem->is_valid_index((int64_t)w_idx)) {
                                    size_t init_off = init_val_mem->to_word_offset((int64_t)w_idx);
                                    init_val_mem->words[init_off].aval = (init_val_mem->words[init_off].aval & mask) | ((uint64_t)seg_data[k] << (b_idx * 8));
                                    init_val_mem->words[init_off].bval &= mask;
                                }
                                loaded_bytes++;
                            }
                        }
                    }
                }
            }
            dram_mem->change_counter++;
            if (init_val_mem) init_val_mem->change_counter++;
            if (sim_log_out) {
                *sim_log_out << "[CAS PRELOAD] Loaded " << loaded_bytes << " bytes from " << preload_elf << " into " << dram_mem->name << " (" << dram_mem->words.size() << " words, w0=0x" << std::hex << dram_mem->get_word(0).aval << std::dec << ")\n";
            }
        }
    }
    close(fd);
#endif
}

void Engine::run(std::ostream* debug_out) {
    std::ostream* phase4_out = elab_log_out ? elab_log_out : debug_out;
    std::ostream* phase5_out = sim_log_out ? sim_log_out : debug_out;
    if (phase4_out) {
        *phase4_out << "[PHASE 4: Scheduler Initialization]\n";
        *phase4_out << "  -> Hierarchical Nets Elaborated : " << netlist.size() << "\n";
        *phase4_out << "  -> Slice Interconnects Bound    : " << slice_bindings.size() << "\n";
        *phase4_out << "  -> Built-in Gates Instantiated  : " << gates.size() << "\n";
        *phase4_out << "  -> Continuous Assigns Bound     : " << continuous_assigns.size() << "\n";
        *phase4_out << "  -> Memory Arrays Allocated      : " << memory_map.size() << "\n";
        *phase4_out << "  -> Memory Continuous Assigns    : " << memory_continuous_assigns.size() << "\n";
        *phase4_out << "  -> Concurrent Processes Bound   : " << processes.size() << "\n";
        size_t total_rca_edges = 0;
        size_t nets_with_rca = 0;
        size_t max_rca = 0;
        for (const auto& rca_list : fanout.net_to_rca) {
            if (!rca_list.empty()) {
                nets_with_rca++;
                total_rca_edges += rca_list.size();
                max_rca = std::max(max_rca, rca_list.size());
            }
        }
        size_t total_proc_edges = 0;
        size_t nets_with_proc = 0;
        size_t max_proc = 0;
        for (const auto& proc_list : fanout.net_to_comb_proc) {
            if (!proc_list.empty()) {
                nets_with_proc++;
                total_proc_edges += proc_list.size();
                max_proc = std::max(max_proc, proc_list.size());
            }
        }
        *phase4_out << "  -> Static Fanout Extracted      : " << total_rca_edges << " RCA edges (" << nets_with_rca << " nets, max deg " << max_rca << "), "
                    << total_proc_edges << " Comb Proc edges (" << nets_with_proc << " nets, max deg " << max_proc << ")\n";
        size_t compiled_rcas = 0;
        size_t pure_2state_rcas = 0;
        for (const auto& rca : resolved_continuous_assigns) {
            if (rca.compiled_expr.is_compiled) {
                compiled_rcas++;
                if (rca.compiled_expr.is_pure_2state_64) pure_2state_rcas++;
            }
        }
        *phase4_out << "  -> Bytecode Compiled RCAs       : " << compiled_rcas << " / " << resolved_continuous_assigns.size()
                    << " (" << pure_2state_rcas << " pure 2-state 64-bit)\n";
        size_t total_comb_procs = 0;
        size_t compiled_procs = 0;
        size_t pure_2state_procs = 0;
        for (const auto& bp : processes) {
            if (bp.proc && (bp.proc->type == ProcessType::COMBINATIONAL || bp.proc->is_always_comb || bp.proc->is_always_latch)) {
                total_comb_procs++;
                if (bp.is_bytecode_compiled) {
                    compiled_procs++;
                    if (bp.compiled_body.is_pure_2state_64) pure_2state_procs++;
                }
            }
        }
        *phase4_out << "  -> Bytecode Compiled Comb Procs : " << compiled_procs << " / " << total_comb_procs
                    << " (" << pure_2state_procs << " pure 2-state 64-bit)\n";
    }
    if (phase5_out) {
        *phase5_out << "[PHASE 5: Simulation Runtime (Modular IEEE 1800 Kernel)]\n";
        *phase5_out << "--------------------------------------------------------\n";
    }

    if (vcd_dumper.is_allowed() && !vcd_dumper.is_enabled()) {
        vcd_dumper.enable(work_dir + "/waves.vcd");
        vcd_dumper.init_header(netlist, 0);
    }

    VpiRuntime::set_active_engine(this);
    VpiRuntime::dispatch_start_of_simulation(this);

    scheduler.run_simulation();

    VpiRuntime::dispatch_end_of_simulation(this);

    if (vcd_dumper.is_enabled()) {
        std::string dumped_file = vcd_dumper.get_filename();
        vcd_dumper.close();
        if (phase5_out) {
            *phase5_out << "[CAS VCD] Trace successfully dumped to: " << dumped_file << "\n";
        }
    }

    if (phase5_out) {
        *phase5_out << "--------------------------------------------------------\n";
        uint64_t t_ns = (global_prec_fs > 0) ? (scheduler.get_sim_time() * global_prec_fs / 1000000ULL) : scheduler.get_sim_time();
        *phase5_out << "[CAS SUMMARY] Simulation completed cleanly at T = " << t_ns << " ns.\n" << std::flush;
    }
}

EngineStats Engine::get_stats() {
    EngineStats s;
    s.net_count = netlist.size();
    s.net_cap = netlist.capacity();
    s.proc_count = processes.size();
    s.proc_cap = processes.capacity();
    s.slice_count = slice_bindings.size();
    s.slice_cap = slice_bindings.capacity();
    s.gate_count = gates.size();
    s.gate_cap = gates.capacity();
    s.ca_count = continuous_assigns.size();
    s.ca_cap = continuous_assigns.capacity();
    s.ram_count = memory_map.size();

    size_t words = 0;
    for (const auto& kv : memory_map) {
        words += kv.second.words.capacity();
    }
    s.ram_total_words = words;
    s.net_map_keys = net_map.size();
    s.net_map_buckets = net_map.bucket_count();
    s.net_map_load = net_map.load_factor();

    s.events_dispatched = scheduler.get_events_dispatched();
    s.delta_cycles = scheduler.get_delta_cycles();
    s.nba_commits = scheduler.get_nba_commits();
    return s;
}

size_t Engine::get_clocking_block_id(const std::string& cb_name, const std::string& scope) const {
    if (!cb_name.empty()) {
        std::string scoped = scope.empty() ? cb_name : (scope + "." + cb_name);
        auto it = clocking_block_map.find(scoped);
        if (it != clocking_block_map.end()) return it->second;
        auto it2 = clocking_block_map.find(cb_name);
        if (it2 != clocking_block_map.end()) return it2->second;
    } else {
        auto it = default_clocking_map.find(scope);
        if (it != default_clocking_map.end()) return it->second;
        if (!default_clocking_map.empty()) return default_clocking_map.begin()->second;
    }
    return (size_t)-1;
}

bool Engine::is_clocking_block(const std::string& name) const {
    return clocking_block_map.find(name) != clocking_block_map.end();
}

bool Engine::subroutine_has_blocking_timing_control(const StatementNode* stmt) const {
    if (!stmt) return false;
    if (dynamic_cast<const DelayStatementNode*>(stmt)) return true;
    if (dynamic_cast<const EventControlStatementNode*>(stmt)) return true;
    if (dynamic_cast<const CycleDelayStatementNode*>(stmt)) return true;
    if (dynamic_cast<const ForeverStatementNode*>(stmt)) return true;
    if (dynamic_cast<const WaitForkStatementNode*>(stmt)) return true;
    if (dynamic_cast<const WaitEventTriggeredStatementNode*>(stmt)) return true;

    if (auto block = dynamic_cast<const BlockStatementNode*>(stmt)) {
        for (const auto& s : block->statements) {
            if (subroutine_has_blocking_timing_control(s.get())) return true;
        }
    }
    if (auto if_stmt = dynamic_cast<const IfStatementNode*>(stmt)) {
        for (const auto& s : if_stmt->then_branch) {
            if (subroutine_has_blocking_timing_control(s.get())) return true;
        }
        for (const auto& s : if_stmt->else_branch) {
            if (subroutine_has_blocking_timing_control(s.get())) return true;
        }
    }
    if (auto case_stmt = dynamic_cast<const CaseStatementNode*>(stmt)) {
        for (const auto& item : case_stmt->items) {
            for (const auto& s : item.statements) {
                if (subroutine_has_blocking_timing_control(s.get())) return true;
            }
        }
    }
    if (auto for_stmt = dynamic_cast<const ForStatementNode*>(stmt)) {
        for (const auto& s : for_stmt->body) {
            if (subroutine_has_blocking_timing_control(s.get())) return true;
        }
    }
    if (auto wh_stmt = dynamic_cast<const WhileStatementNode*>(stmt)) {
        for (const auto& s : wh_stmt->body) {
            if (subroutine_has_blocking_timing_control(s.get())) return true;
        }
    }
    if (auto rep_stmt = dynamic_cast<const RepeatStatementNode*>(stmt)) {
        for (const auto& s : rep_stmt->body) {
            if (subroutine_has_blocking_timing_control(s.get())) return true;
        }
    }
    if (auto frk = dynamic_cast<const ForkStatementNode*>(stmt)) {
        for (const auto& s : frk->branches) {
            if (subroutine_has_blocking_timing_control(s.get())) return true;
        }
    }
    if (auto tc = dynamic_cast<const TaskCallNode*>(stmt)) {
        TaskNode* nested_task = nullptr;
        if (task_map.find(tc->task_name) != task_map.end()) nested_task = task_map.at(tc->task_name);
        if (nested_task) {
            for (const auto& s : nested_task->get_body()) {
                if (subroutine_has_blocking_timing_control(s.get())) return true;
            }
        }
    }
    return false;
}

void Engine::execute_sva_subroutine(const std::string& name, const std::vector<LogicVal>& args, const std::string& scope) {
    if (name == "$display") {
        if (!is_display_allowed()) return;
        std::cout << "[CAS $display] ";
        for (size_t i = 0; i < args.size(); ++i) {
            std::cout << args[i].aval << " ";
        }
        std::cout << "\n";
        return;
    }

    std::string scoped_name = scope.empty() ? name : (scope + "." + name);
    FunctionNode* target_fn = nullptr;
    std::string fn_lookup_name = "";
    if (function_map.find(scoped_name) != function_map.end()) {
        target_fn = function_map.at(scoped_name);
        fn_lookup_name = scoped_name;
    } else if (function_map.find(name) != function_map.end()) {
        target_fn = function_map.at(name);
        fn_lookup_name = name;
    }

    if (target_fn) {
        for (const auto& s : target_fn->body) {
            if (subroutine_has_blocking_timing_control(s.get())) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: sequence match subroutine '" + name + "' contains blocking timing controls per IEEE 1800-2023 section 16.11");
            }
        }
        LogicVal dummy;
        evaluator.get_expr_eval().eval_function(fn_lookup_name, args, dummy);
        return;
    }

    TaskNode* target_task = nullptr;
    if (task_map.find(scoped_name) != task_map.end()) {
        target_task = task_map.at(scoped_name);
    } else if (task_map.find(name) != task_map.end()) {
        target_task = task_map.at(name);
    }

    if (target_task) {
        for (const auto& s : target_task->get_body()) {
            if (subroutine_has_blocking_timing_control(s.get())) {
                throw std::runtime_error("[CAS-DTINPCIL] Dynamic type in non-procedural context: sequence match subroutine '" + name + "' contains blocking timing controls per IEEE 1800-2023 section 16.11");
            }
        }
        TaskActivationFrame frame(name, target_task);
        for (size_t i = 0; i < target_task->ports.size(); ++i) {
            const auto& p = target_task->ports[i];
            uint32_t w = 32;
            if (p.msb_expr && p.lsb_expr) {
                auto msb_n = dynamic_cast<NumberNode*>(p.msb_expr.get());
                auto lsb_n = dynamic_cast<NumberNode*>(p.lsb_expr.get());
                if (msb_n && lsb_n) {
                    w = (msb_n->aval >= lsb_n->aval) ? (msb_n->aval - lsb_n->aval + 1) : (lsb_n->aval - msb_n->aval + 1);
                }
            }
            frame.local_frame.declare_var(p.name, w, p.is_signed);
            if (p.direction == "input" || p.direction == "inout") {
                if (i < args.size()) {
                    frame.local_frame.get_var(p.name)->value = LogicOps::cast_width(args[i], w, p.is_signed);
                }
            }
        }
        BoundProcess bp{target_task->scope.empty() ? scope : target_task->scope, nullptr, 0, false};
        bp.call_stack.push_back(std::move(frame));
        for (auto& s : target_task->get_body()) {
            evaluator.execute_statement(s.get(), bp);
        }
        return;
    }

    throw std::runtime_error("Unknown sequence match subroutine: " + name);
}

VirtualInterfaceHandle Engine::lookup_virtual_interface(const std::string& name, const std::string& scope, ClassObject* current_this, const BoundProcess* bp) {
    std::string clean_name = name;
    if (clean_name.rfind("this.", 0) == 0) {
        clean_name = clean_name.substr(5);
    } else if (clean_name.rfind("super.", 0) == 0) {
        clean_name = clean_name.substr(6);
    }

    // 1. Current 'this' object
    if (current_this) {
        if (current_this->has_virtual_interface(clean_name)) {
            auto h = current_this->get_virtual_interface(clean_name);
            h.is_valid_vif = true;
            return h;
        }
        if (current_this->has_property(clean_name)) {
            uint64_t hid = current_this->get_property(clean_name).aval;
            if (is_virtual_interface_handle(hid)) {
                auto h = get_vif_handle(hid);
                h.is_valid_vif = true;
                return h;
            }
        }
    }

    // 2. Active frame in Evaluator / ExprEvaluator
    if (evaluator.get_expr_eval().get_context().has_active_frame()) {
        const LocalVar* lv = evaluator.get_expr_eval().get_context().lookup_local(clean_name);
        if (lv) {
            if (lv->is_virtual_interface || lv->vif_handle != 0 || is_virtual_interface_handle(lv->value.aval)) {
                VirtualInterfaceHandle h;
                if (lv->vif_handle != 0) h = get_vif_handle(lv->vif_handle);
                else if (is_virtual_interface_handle(lv->value.aval)) h = get_vif_handle(lv->value.aval);
                else { h.iface_type = lv->interface_name; h.modport = lv->modport_name; }
                h.is_valid_vif = true;
                return h;
            }
        }
    }

    // 3. Process Call Stack
    if (bp && !bp->call_stack.empty()) {
        for (auto it = bp->call_stack.rbegin(); it != bp->call_stack.rend(); ++it) {
            const LocalVar* lv = it->local_frame.get_var(clean_name);
            if (lv) {
                if (lv->is_virtual_interface || lv->vif_handle != 0 || is_virtual_interface_handle(lv->value.aval)) {
                    VirtualInterfaceHandle h;
                    if (lv->vif_handle != 0) h = get_vif_handle(lv->vif_handle);
                    else if (is_virtual_interface_handle(lv->value.aval)) h = get_vif_handle(lv->value.aval);
                    else { h.iface_type = lv->interface_name; h.modport = lv->modport_name; }
                    h.is_valid_vif = true;
                    return h;
                }
            }
            if (it->this_obj) {
                if (it->this_obj->has_virtual_interface(clean_name)) {
                    auto h = it->this_obj->get_virtual_interface(clean_name);
                    h.is_valid_vif = true;
                    return h;
                }
                if (it->this_obj->has_property(clean_name)) {
                    uint64_t hid = it->this_obj->get_property(clean_name).aval;
                    if (is_virtual_interface_handle(hid)) {
                        auto h = get_vif_handle(hid);
                        h.is_valid_vif = true;
                        return h;
                    }
                }
            }
        }
    }

    // 4. Netlist (module-level virtual interface variable)
    size_t nid = get_net_id(scope, clean_name);
    if (nid != (size_t)-1) {
        if (netlist[nid].is_virtual_interface || is_virtual_interface_handle(netlist[nid].value.aval)) {
            VirtualInterfaceHandle h;
            if (is_virtual_interface_handle(netlist[nid].value.aval)) {
                h = get_vif_handle(netlist[nid].value.aval);
            } else {
                h.iface_type = netlist[nid].interface_name;
                h.modport = netlist[nid].modport_name;
            }
            h.is_valid_vif = true;
            return h;
        }
    }

    // 5. Check if clean_name itself is an interface instance path
    std::string scoped_path = scope.empty() ? clean_name : (scope + "." + clean_name);
    if (interface_instances.find(scoped_path) != interface_instances.end()) {
        uint64_t hid = const_cast<Engine*>(this)->get_or_create_vif_handle(scoped_path, "");
        auto h = get_vif_handle(hid);
        h.is_valid_vif = true;
        return h;
    }
    if (interface_instances.find(clean_name) != interface_instances.end()) {
        uint64_t hid = const_cast<Engine*>(this)->get_or_create_vif_handle(clean_name, "");
        auto h = get_vif_handle(hid);
        h.is_valid_vif = true;
        return h;
    }

    return VirtualInterfaceHandle();
}

size_t Engine::resolve_vif_net_id(const VirtualInterfaceHandle& vif, const std::string& member_name) {
    if (vif.inst_path.empty()) {
        throw std::runtime_error("[CAS-DTINPCIL] Null virtual interface dereference: attempted to access member '" + member_name + "' on uninitialized virtual interface handle per IEEE 1800-2023 section 25.9");
    }
    std::string full_net = vif.inst_path + "." + member_name;
    if (net_map.find(full_net) != net_map.end()) {
        return net_map.at(full_net);
    }
    if (net_map.find(member_name) != net_map.end()) {
        return net_map.at(member_name);
    }
    throw std::runtime_error("Virtual interface member not found in netlist: " + full_net);
}

uint64_t Engine::get_scope_timeunit_fs(const std::string& scope) const {
    std::string eff_tu = "";
    if (!scope.empty()) {
        auto it = timescale_map.find(scope);
        if (it != timescale_map.end() && !it->second.first.empty()) eff_tu = it->second.first;
    }
    if (eff_tu.empty() && !scope.empty()) {
        auto dot = scope.find('.');
        if (dot != std::string::npos) {
            std::string mod_n = scope.substr(0, dot);
            auto it = timescale_map.find(mod_n);
            if (it != timescale_map.end() && !it->second.first.empty()) eff_tu = it->second.first;
        }
    }
    if (eff_tu.empty()) {
        auto it = timescale_map.find("$unit");
        if (it != timescale_map.end() && !it->second.first.empty()) eff_tu = it->second.first;
    }
    if (eff_tu.empty()) {
        auto it = timescale_map.find("");
        if (it != timescale_map.end() && !it->second.first.empty()) eff_tu = it->second.first;
    }
    if (eff_tu.empty()) eff_tu = Lexer::global_time_unit_str;
    if (eff_tu.empty()) return global_prec_fs;
    uint64_t tu_fs = Lexer::parse_time_fs(eff_tu);
    return tu_fs > 0 ? tu_fs : global_prec_fs;
}

bool Engine::has_scope_timeunit(const std::string& scope) const {
    if (scopes_with_timeunit.count(scope)) return true;
    auto dot = scope.find('.');
    if (dot != std::string::npos) {
        if (scopes_with_timeunit.count(scope.substr(0, dot))) return true;
        auto last_dot = scope.rfind('.');
        if (last_dot != std::string::npos) {
            if (scopes_with_timeunit.count(scope.substr(last_dot + 1))) return true;
        }
    }
    return false;
}