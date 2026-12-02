#include "elaborator_internal.hpp"

void Elaborator::elaborate_module(ModuleNode* mod, const std::string& scope,
                                 const std::unordered_map<std::string, ModuleNode*>& module_defs,
                                 const std::vector<ParamOverride>* overrides,
                                 const std::string& parent_scope,
                                 std::ostream* debug_out) {
    ModuleNode* prev_module = current_module;
    current_module = mod;
    result.scope_cu_id[scope] = mod->compilation_unit_id;
    if (debug_out) {
        *debug_out << "[ELAB] " << mod->name << " [" << scope << "]\n";
        *debug_out << "  -> Scoping module '" << mod->name << "' as [" << scope << "]\n";
    }
    elaborate_module_params_and_types(mod, scope, overrides, parent_scope, debug_out);
    elaborate_module_ports_and_nets(mod, scope, module_defs, parent_scope, debug_out);
    elaborate_module_procs(mod, scope, module_defs, debug_out);
    current_module = prev_module;
}

ElaborationResult Elaborator::elaborate(std::vector<std::unique_ptr<ModuleNode>>& modules,
                                        const std::string& top_module_name,
                                        std::ostream* debug_out) {
    elaborate_packages_and_classes(modules, debug_out);
    std::unordered_map<std::string, ModuleNode*> module_defs;
    for (auto& mod : modules) {
        module_defs[mod->name] = mod.get();
    }
    current_module_defs = &module_defs;

    std::string effective_top_name = top_module_name;
    active_config = nullptr;
    active_instance_cell_map.clear();
    active_cell_rebind_map.clear();
    valid_instance_paths.clear();

    if (!top_module_name.empty()) {
        auto cfg_it = Parser::global_configs.find(top_module_name);
        if (cfg_it != Parser::global_configs.end()) {
            active_config = cfg_it->second.get();
            effective_top_name = active_config->design_top_module;
            if (debug_out) {
                *debug_out << "  -> Selected Configuration: '" << active_config->name << "'\n"
                           << "     - Design Top Module: '" << effective_top_name << "'\n";
            }
        }
    }

    std::vector<ModuleNode*> top_modules;
    ModuleNode* top = nullptr;

    if (!effective_top_name.empty()) {
        if (module_defs.find(effective_top_name) != module_defs.end()) {
            top = module_defs.at(effective_top_name);
            top_modules.push_back(top);
            if (debug_out) *debug_out << "  -> Using explicit top module: '" << top->name << "'\n";
        } else {
            throw std::runtime_error("Elaboration error: Top module '" + effective_top_name + "' was not found in parsed sources.");
        }
    } else {
        std::unordered_map<std::string, bool> is_instantiated;
        for (auto& mod : modules) {
            if (mod->is_interface || mod->is_program) continue;
            for (auto& inst : mod->instantiations) {
                is_instantiated[inst->module_type] = true;
            }
        }
        for (auto& mod : modules) {
            if (mod->is_interface || mod->is_program) continue;
            if (!is_instantiated[mod->name]) {
                if (mod->name.rfind("tb_", 0) == 0 || mod->name.find("_tb") != std::string::npos || 
                    mod->name.find("testbench") != std::string::npos || mod->name.find("regression") != std::string::npos) {
                    top = mod.get();
                    top_modules.push_back(top);
                    break;
                }
            }
        }
        if (top_modules.empty()) {
            for (auto& mod : modules) {
                if (mod->is_interface || mod->is_program) continue;
                if (!is_instantiated[mod->name]) {
                    top_modules.push_back(mod.get());
                }
            }
        }
        if (top_modules.empty()) {
            for (auto& mod : modules) {
                if (!mod->is_interface && !mod->is_program) { top_modules.push_back(mod.get()); break; }
            }
        }
        if (top_modules.empty() && !modules.empty()) top_modules.push_back(modules.front().get());
        if (top_modules.empty()) {
            if (debug_out) *debug_out << "  -> No modules found in parsed source.\n";
            return std::move(result);
        }
        top = top_modules.front();
        if (debug_out) *debug_out << "  -> Auto-detected top-level root module: '" << top->name << "'\n";
    }

    // If no explicit configuration was selected, check if a configuration targets this top module
    if (!active_config && top) {
        for (const auto& kv : Parser::global_configs) {
            if (kv.second->design_top_module == top->name) {
                active_config = kv.second.get();
                if (debug_out) {
                    *debug_out << "  -> Auto-applied Configuration: '" << active_config->name 
                               << "' for top module '" << top->name << "'\n";
                }
                break;
            }
        }
    }

    if (active_config) {
        active_instance_cell_map = active_config->instance_cell_map;
        active_cell_rebind_map = active_config->cell_rebind_map;
    }

    defparam_overrides.clear();
    defparam_val_overrides.clear();

    // Map instance hierarchy across the design tree starting at top
    std::unordered_map<std::string, ModuleNode*> instance_to_module;
    std::function<void(ModuleNode*, const std::string&)> map_hierarchy = 
        [&](ModuleNode* cur_mod, const std::string& cur_scope) {
            if (!cur_mod) return;
            instance_to_module[cur_scope] = cur_mod;
            valid_instance_paths.insert(cur_scope);
            for (const auto& inst : cur_mod->instantiations) {
                std::string child_cell = inst->module_type;
                if (active_config) {
                    std::string full_inst_path = cur_scope + "." + inst->instance_name;
                    if (active_instance_cell_map.find(full_inst_path) != active_instance_cell_map.end()) {
                        child_cell = active_instance_cell_map.at(full_inst_path);
                    } else if (active_cell_rebind_map.find(child_cell) != active_cell_rebind_map.end()) {
                        child_cell = active_cell_rebind_map.at(child_cell);
                    }
                }
                std::string child_scope = cur_scope + "." + inst->instance_name;
                auto it = module_defs.find(child_cell);
                if (it != module_defs.end()) {
                    map_hierarchy(it->second, child_scope);
                }
            }
        };
    for (auto* m : top_modules) {
        map_hierarchy(m, m->name);
    }

    // Collect pending defparam statements across all instantiated modules
    struct PendingDefparam {
        std::string declaring_scope;
        ModuleNode* declaring_mod;
        std::string hier_path;
        ExpressionNode* expr;
        std::string file;
        size_t line;
    };
    std::vector<PendingDefparam> pending_defparams;

    for (const auto& kv : instance_to_module) {
        const std::string& inst_scope = kv.first;
        ModuleNode* mod = kv.second;
        for (const auto& dp : mod->defparams) {
            pending_defparams.push_back({inst_scope, mod, dp.hierarchical_path, dp.value_expr.get(), dp.declaring_file, dp.declaring_line});
        }
    }

    struct ResolvedDefparam {
        std::string target_inst_scope;
        std::string target_param;
        std::string declaring_scope;
        ExpressionNode* expr;
        std::string file;
        size_t line;
    };
    std::vector<ResolvedDefparam> resolved_defparams;

    for (const auto& pdef : pending_defparams) {
        size_t last_dot = pdef.hier_path.rfind('.');
        std::string target_param;
        std::string rel_inst_path;
        if (last_dot == std::string::npos) {
            target_param = pdef.hier_path;
            rel_inst_path = "";
        } else {
            rel_inst_path = pdef.hier_path.substr(0, last_dot);
            target_param = pdef.hier_path.substr(last_dot + 1);
        }

        std::string target_inst_scope = "";
        if (rel_inst_path.empty()) {
            target_inst_scope = pdef.declaring_scope;
        } else {
            std::string cand1 = pdef.declaring_scope + "." + rel_inst_path;
            if (instance_to_module.find(cand1) != instance_to_module.end()) {
                target_inst_scope = cand1;
            } else if (instance_to_module.find(rel_inst_path) != instance_to_module.end()) {
                target_inst_scope = rel_inst_path;
            } else {
                std::string cur = pdef.declaring_scope;
                while (!cur.empty()) {
                    std::string cand = cur + "." + rel_inst_path;
                    if (instance_to_module.find(cand) != instance_to_module.end()) {
                        target_inst_scope = cand;
                        break;
                    }
                    auto pdot = cur.rfind('.');
                    if (pdot == std::string::npos) break;
                    cur = cur.substr(0, pdot);
                }
            }
        }

        if (target_inst_scope.empty() || instance_to_module.find(target_inst_scope) == instance_to_module.end()) {
            throw std::runtime_error("[CAS-DTINPCIL] defparam targets non-existent hierarchical path '" + pdef.hier_path + "' per IEEE 1800-2023 section 23.10.1");
        }

        ModuleNode* target_mod = instance_to_module.at(target_inst_scope);
        const ParameterDef* target_pdef = nullptr;
        for (const auto& p : target_mod->parameters) {
            if (p.name == target_param) {
                target_pdef = &p;
                break;
            }
        }

        if (!target_pdef) {
            throw std::runtime_error("[CAS-DTINPCIL] defparam targets non-existent parameter '" + target_param + "' on hierarchical path '" + pdef.hier_path + "' per IEEE 1800-2023 section 23.10.1");
        }

        if (target_pdef->is_localparam) {
            throw std::runtime_error("[CAS-DTINPCIL] defparam cannot override localparam '" + target_param + "' on hierarchical path '" + pdef.hier_path + "' per IEEE 1800-2023 section 6.20.4 & 23.10.1");
        }

        resolved_defparams.push_back({target_inst_scope, target_param, pdef.declaring_scope, pdef.expr, pdef.file, pdef.line});
    }

    bool changed = true;
    for (int pass = 0; pass < 10 && changed; ++pass) {
        changed = false;
        for (const auto& rdp : resolved_defparams) {
            LogicVal lval = eval_const_logic_val(rdp.expr, rdp.declaring_scope);
            uint64_t val = lval.aval;
            auto& inst_map = defparam_overrides[rdp.target_inst_scope];
            auto& inst_val_map = defparam_val_overrides[rdp.target_inst_scope];
            auto it = inst_map.find(rdp.target_param);
            if (it == inst_map.end() || it->second != val || inst_val_map[rdp.target_param] != lval) {
                inst_map[rdp.target_param] = val;
                inst_val_map[rdp.target_param] = lval;
                result.param_map[rdp.target_inst_scope + "." + rdp.target_param] = val;
                result.param_val_map[rdp.target_inst_scope + "." + rdp.target_param] = lval;
                changed = true;
            }
        }
    }

    if (debug_out) {
        for (const auto& kv : defparam_overrides) {
            for (const auto& p : kv.second) {
                if (defparam_val_overrides.count(kv.first) && defparam_val_overrides.at(kv.first).count(p.first) && defparam_val_overrides.at(kv.first).at(p.first).is_string) {
                    *debug_out << "  -> Defparam applied: " << kv.first << "." << p.first << " = \"" << defparam_val_overrides.at(kv.first).at(p.first).str_val << "\"\n";
                } else {
                    *debug_out << "  -> Defparam applied: " << kv.first << "." << p.first << " = " << p.second << "\n";
                }
            }
        }
    }

    for (auto* m : top_modules) {
        elaborate_module(m, m->name, module_defs, nullptr, "", debug_out);
    }
    result.top_scope = top->name;

    uint64_t min_prec = 0;
    for (const auto& kv : result.timescale_map) {
        if (!kv.second.second.empty()) {
            uint64_t p_fs = Lexer::parse_time_fs(kv.second.second);
            if (p_fs > 0 && (min_prec == 0 || p_fs < min_prec)) {
                min_prec = p_fs;
            }
        }
    }
    if (min_prec > 0) {
        result.global_prec_fs = min_prec;
    }

    // IEEE 1800-2023 §10.6: Net Aliasing & Canonical Net Unification
    struct NetDSU {
        std::vector<size_t> parent;
        void init(size_t n) {
            parent.resize(n);
            for (size_t i = 0; i < n; ++i) parent[i] = i;
        }
        size_t find(size_t i) {
            if (i >= parent.size()) return i;
            if (parent[i] == i) return i;
            return parent[i] = find(parent[i]);
        }
        void unite(size_t i, size_t j) {
            size_t r1 = find(i);
            size_t r2 = find(j);
            if (r1 != r2) {
                if (r1 < r2) parent[r2] = r1;
                else parent[r1] = r2;
            }
        }
    };

    NetDSU dsu;
    dsu.init(result.netlist.size());
    for (const auto& pair : alias_pairs) {
        dsu.unite(pair.net_id1, pair.net_id2);
    }

    result.canonical_net_map.resize(result.netlist.size());
    result.alias_members.resize(result.netlist.size());
    for (size_t i = 0; i < result.netlist.size(); ++i) {
        size_t canon = dsu.find(i);
        result.canonical_net_map[i] = canon;
        result.alias_members[canon].push_back(i);
    }

    // Remap all references in net_map to canonical NetIDs
    for (auto& kv : result.net_map) {
        kv.second = dsu.find(kv.second);
    }

    for (auto& ca : result.continuous_assigns) {
        ca.target.net_id = dsu.find(ca.target.net_id);
    }

    for (auto& g : result.gates) {
        g.out_target.net_id = dsu.find(g.out_target.net_id);
    }

    for (auto& mpd : result.module_path_delays) {
        mpd.src_net_id = dsu.find(mpd.src_net_id);
        mpd.dst_net_id = dsu.find(mpd.dst_net_id);
    }

    for (auto& tc : result.timing_checks) {
        if (tc.ref_net_id != (size_t)-1) tc.ref_net_id = dsu.find(tc.ref_net_id);
        if (tc.data_net_id != (size_t)-1) tc.data_net_id = dsu.find(tc.data_net_id);
        if (tc.notifier_net_id != (size_t)-1) tc.notifier_net_id = dsu.find(tc.notifier_net_id);
    }

    std::vector<SliceBinding> remapped_bindings;
    for (auto& bind : result.slice_bindings) {
        bind.src.net_id = dsu.find(bind.src.net_id);
        bind.dst.net_id = dsu.find(bind.dst.net_id);
        if (bind.src.net_id == bind.dst.net_id && bind.src.offset == bind.dst.offset && bind.src.width == bind.dst.width) {
            continue;
        }
        remapped_bindings.push_back(bind);
    }
    result.slice_bindings = std::move(remapped_bindings);

    for (auto& bp : result.processes) {
        if (bp.wait_target.net_id != (size_t)-1) {
            bp.wait_target.net_id = dsu.find(bp.wait_target.net_id);
        }
    }

    for (auto& cb : result.clocking_blocks) {
        if (cb.clock_net_id != (size_t)-1) {
            cb.clock_net_id = dsu.find(cb.clock_net_id);
        }
        for (auto& sig_kv : cb.signals) {
            if (sig_kv.second.net_id != (size_t)-1) {
                sig_kv.second.net_id = dsu.find(sig_kv.second.net_id);
            }
        }
    }

    // Validate that all instance rules target valid hierarchical paths [CAS-DTINPCIL]
    if (active_config) {
        for (const auto& kv : active_config->instance_cell_map) {
            const std::string& rule_path = kv.first;
            if (valid_instance_paths.find(rule_path) == valid_instance_paths.end()) {
                throw std::runtime_error("error: [CAS-DTINPCIL] Configuration instance rule targets invalid or non-existent hierarchical path '" + rule_path + "'");
            }
        }
    }

    // IEEE Std 1800-2023 §9.2.2.4: Driver Exclusivity & ICPD Check
    struct NetBitDriverInfo {
        std::unordered_set<size_t> writing_procs;
        bool driven_by_strict_proc = false;
        bool targeted_by_pca = false;
        bool has_continuous_assign = false;
        size_t continuous_assign_count = 0;
    };

    std::vector<std::vector<NetBitDriverInfo>> net_bit_drivers(result.netlist.size());
    for (size_t i = 0; i < result.netlist.size(); ++i) {
        uint32_t w = result.netlist[i].width > 0 ? result.netlist[i].width : 1;
        if (w > 1024 && debug_out) {
            *debug_out << "[DRIVER_CHECK] Large net: " << result.netlist[i].name << " width=" << w << "\n";
        }
        if (w > 65536) {
            // Cap driver checking width to avoid allocating gigabytes for unrolled memories / huge vectors
            w = 1;
        }
        net_bit_drivers[i].resize(w);
    }

    struct TargetWriteInfo {
        std::string name;
        int64_t lsb = -1;
        int64_t msb = -1;
        int64_t lsb2 = -1;
        int64_t msb2 = -1;
        bool has_dim2 = false;
    };

    auto get_base_var_name = [](const std::string& name) {
        size_t pos = name.find_first_of(".[");
        if (pos != std::string::npos) return name.substr(0, pos);
        return name;
    };

    std::function<void(StatementNode*, std::unordered_set<std::string>&)> collect_local_vars =
        [&](StatementNode* stmt, std::unordered_set<std::string>& local_vars) {
            if (!stmt) return;
            if (auto blk = dynamic_cast<BlockStatementNode*>(stmt)) {
                for (auto& s : blk->statements) collect_local_vars(s.get(), local_vars);
            } else if (auto if_s = dynamic_cast<IfStatementNode*>(stmt)) {
                for (auto& s : if_s->then_branch) collect_local_vars(s.get(), local_vars);
                for (auto& s : if_s->else_branch) collect_local_vars(s.get(), local_vars);
            } else if (auto for_s = dynamic_cast<ForStatementNode*>(stmt)) {
                collect_local_vars(for_s->init_stmt.get(), local_vars);
                collect_local_vars(for_s->step_stmt.get(), local_vars);
                for (auto& s : for_s->body) collect_local_vars(s.get(), local_vars);
            } else if (auto wh_s = dynamic_cast<WhileStatementNode*>(stmt)) {
                for (auto& s : wh_s->body) collect_local_vars(s.get(), local_vars);
            } else if (auto rep_s = dynamic_cast<RepeatStatementNode*>(stmt)) {
                for (auto& s : rep_s->body) collect_local_vars(s.get(), local_vars);
            } else if (auto fo_s = dynamic_cast<ForeverStatementNode*>(stmt)) {
                for (auto& s : fo_s->body) collect_local_vars(s.get(), local_vars);
            } else if (auto cs_s = dynamic_cast<CaseStatementNode*>(stmt)) {
                for (auto& item : cs_s->items) {
                    for (auto& s : item.statements) collect_local_vars(s.get(), local_vars);
                }
            } else if (auto fe_s = dynamic_cast<ForeachStatementNode*>(stmt)) {
                if (!fe_s->loop_var.empty()) local_vars.insert(fe_s->loop_var);
                for (auto& s : fe_s->body) collect_local_vars(s.get(), local_vars);
            } else if (auto vd = dynamic_cast<VarDeclStatementNode*>(stmt)) {
                if (!vd->var_name.empty()) local_vars.insert(vd->var_name);
            }
        };

    std::function<void(StatementNode*, const std::string&, const std::unordered_set<std::string>&, std::vector<TargetWriteInfo>&, std::vector<TargetWriteInfo>&)> collect_writes =
        [&](StatementNode* stmt, const std::string& scope, const std::unordered_set<std::string>& local_vars, std::vector<TargetWriteInfo>& norm_targets, std::vector<TargetWriteInfo>& pca_targets) {
            if (!stmt) return;
            if (auto blk = dynamic_cast<BlockStatementNode*>(stmt)) {
                for (auto& s : blk->statements) collect_writes(s.get(), scope, local_vars, norm_targets, pca_targets);
            } else if (auto if_s = dynamic_cast<IfStatementNode*>(stmt)) {
                for (auto& s : if_s->then_branch) collect_writes(s.get(), scope, local_vars, norm_targets, pca_targets);
                for (auto& s : if_s->else_branch) collect_writes(s.get(), scope, local_vars, norm_targets, pca_targets);
            } else if (auto for_s = dynamic_cast<ForStatementNode*>(stmt)) {
                collect_writes(for_s->init_stmt.get(), scope, local_vars, norm_targets, pca_targets);
                collect_writes(for_s->step_stmt.get(), scope, local_vars, norm_targets, pca_targets);
                for (auto& s : for_s->body) collect_writes(s.get(), scope, local_vars, norm_targets, pca_targets);
            } else if (auto wh_s = dynamic_cast<WhileStatementNode*>(stmt)) {
                for (auto& s : wh_s->body) collect_writes(s.get(), scope, local_vars, norm_targets, pca_targets);
            } else if (auto rep_s = dynamic_cast<RepeatStatementNode*>(stmt)) {
                for (auto& s : rep_s->body) collect_writes(s.get(), scope, local_vars, norm_targets, pca_targets);
            } else if (auto fo_s = dynamic_cast<ForeverStatementNode*>(stmt)) {
                for (auto& s : fo_s->body) collect_writes(s.get(), scope, local_vars, norm_targets, pca_targets);
            } else if (auto cs_s = dynamic_cast<CaseStatementNode*>(stmt)) {
                for (auto& item : cs_s->items) {
                    for (auto& s : item.statements) collect_writes(s.get(), scope, local_vars, norm_targets, pca_targets);
                }
            } else if (auto ba = dynamic_cast<BlockingAssignNode*>(stmt)) {
                for (const auto& t : ba->lhs_targets) {
                    if (local_vars.count(t) || local_vars.count(get_base_var_name(t))) continue;
                    TargetWriteInfo tw{t, -1, -1, -1, -1, false};
                    if (ba->bit_idx) {
                        try {
                            int64_t v = (int64_t)eval_const_expr(ba->bit_idx.get(), scope);
                            if (ba->bit_lsb) {
                                int64_t v2 = (int64_t)eval_const_expr(ba->bit_lsb.get(), scope);
                                tw.msb = std::max(v, v2);
                                tw.lsb = std::min(v, v2);
                            } else {
                                tw.msb = v;
                                tw.lsb = v;
                            }
                        } catch (...) {
                            tw.lsb = -1;
                            tw.msb = -1;
                        }
                    }
                    if (ba->bit_idx2) {
                        try {
                            int64_t v = (int64_t)eval_const_expr(ba->bit_idx2.get(), scope);
                            if (ba->bit_lsb2) {
                                int64_t v2 = (int64_t)eval_const_expr(ba->bit_lsb2.get(), scope);
                                tw.msb2 = std::max(v, v2);
                                tw.lsb2 = std::min(v, v2);
                            } else {
                                tw.msb2 = v;
                                tw.lsb2 = v;
                            }
                            tw.has_dim2 = true;
                        } catch (...) {
                            tw.lsb2 = -1;
                            tw.msb2 = -1;
                        }
                    }
                    norm_targets.push_back(tw);
                }
            } else if (auto nba = dynamic_cast<NonBlockingAssignNode*>(stmt)) {
                if (!local_vars.count(nba->target) && !local_vars.count(get_base_var_name(nba->target))) {
                    TargetWriteInfo tw{nba->target, -1, -1, -1, -1, false};
                    if (nba->bit_idx) {
                        try {
                            int64_t v = (int64_t)eval_const_expr(nba->bit_idx.get(), scope);
                            if (nba->bit_lsb) {
                                int64_t v2 = (int64_t)eval_const_expr(nba->bit_lsb.get(), scope);
                                tw.msb = std::max(v, v2);
                                tw.lsb = std::min(v, v2);
                            } else {
                                tw.msb = v;
                                tw.lsb = v;
                            }
                        } catch (...) {
                            tw.lsb = -1;
                            tw.msb = -1;
                        }
                    }
                    if (nba->bit_idx2) {
                        try {
                            int64_t v = (int64_t)eval_const_expr(nba->bit_idx2.get(), scope);
                            if (nba->bit_lsb2) {
                                int64_t v2 = (int64_t)eval_const_expr(nba->bit_lsb2.get(), scope);
                                tw.msb2 = std::max(v, v2);
                                tw.lsb2 = std::min(v, v2);
                            } else {
                                tw.msb2 = v;
                                tw.lsb2 = v;
                            }
                            tw.has_dim2 = true;
                        } catch (...) {
                            tw.lsb2 = -1;
                            tw.msb2 = -1;
                        }
                    }
                    norm_targets.push_back(tw);
                }
            } else if (auto mem = dynamic_cast<MemAssignNode*>(stmt)) {
                if (!local_vars.count(mem->mem_name) && !local_vars.count(get_base_var_name(mem->mem_name))) {
                    TargetWriteInfo tw{mem->mem_name, -1, -1};
                    if (mem->addr_expr) {
                        try {
                            int64_t v = (int64_t)eval_const_expr(mem->addr_expr.get(), scope);
                            tw.lsb = v;
                            tw.msb = v;
                        } catch (...) {
                            tw.lsb = -1;
                            tw.msb = -1;
                        }
                    }
                    norm_targets.push_back(tw);
                }
            } else if (auto pa = dynamic_cast<ProceduralAssignNode*>(stmt)) {
                if (!local_vars.count(pa->target) && !local_vars.count(get_base_var_name(pa->target))) {
                    pca_targets.push_back({pa->target, -1, -1});
                }
            } else if (auto pda = dynamic_cast<ProceduralDeassignNode*>(stmt)) {
                if (!local_vars.count(pda->target) && !local_vars.count(get_base_var_name(pda->target))) {
                    pca_targets.push_back({pda->target, -1, -1});
                }
            }
        };

    for (size_t i = 0; i < result.processes.size(); ++i) {
        auto& bp = result.processes[i];
        bool is_strict_proc = bp.proc->is_always_ff || bp.proc->is_always_comb || bp.proc->is_always_latch;

        if (is_strict_proc) {
            std::function<void(const StatementNode*)> check_strict_stmts = [&](const StatementNode* s) {
                if (!s) return;
                if (dynamic_cast<const DelayStatementNode*>(s)) {
                    throw std::runtime_error("[CAS-STC] Delay statement (#) is illegal inside always_comb / always_latch / always_ff per IEEE 1800-2023 §9.2.2");
                }
                if (dynamic_cast<const EventControlStatementNode*>(s)) {
                    throw std::runtime_error("[CAS-STC] Event control (@) is illegal inside always_comb / always_latch / always_ff per IEEE 1800-2023 §9.2.2");
                }
                if (dynamic_cast<const WaitConditionStatementNode*>(s) ||
                    dynamic_cast<const WaitForkStatementNode*>(s) ||
                    dynamic_cast<const WaitEventTriggeredStatementNode*>(s)) {
                    throw std::runtime_error("[CAS-STC] Wait statement is illegal inside always_comb / always_latch / always_ff per IEEE 1800-2023 §9.2.2");
                }
                if (bp.proc->is_always_comb || bp.proc->is_always_latch) {
                    if (dynamic_cast<const ForkStatementNode*>(s)) {
                        throw std::runtime_error("[CAS-STC] Fork-join statement is illegal inside always_comb / always_latch per IEEE 1800-2023 §9.2.2");
                    }
                }
                if (auto ba = dynamic_cast<const BlockingAssignNode*>(s)) {
                    if (ba->intra_delay > 0 || ba->has_intra_event) {
                        throw std::runtime_error("[CAS-STC] Intra-assignment timing control is illegal inside always_comb / always_latch / always_ff per IEEE 1800-2023 §9.2.2");
                    }
                }
                if (auto nba = dynamic_cast<const NonBlockingAssignNode*>(s)) {
                    if (!bp.proc->is_always_ff && (nba->intra_delay > 0 || nba->has_intra_event)) {
                        throw std::runtime_error("[CAS-STC] Intra-assignment timing control is illegal inside always_comb / always_latch per IEEE 1800-2023 §9.2.2");
                    }
                }
                if (auto blk = dynamic_cast<const BlockStatementNode*>(s)) {
                    for (const auto& sub : blk->statements) check_strict_stmts(sub.get());
                } else if (auto if_s = dynamic_cast<const IfStatementNode*>(s)) {
                    for (const auto& sub : if_s->then_branch) check_strict_stmts(sub.get());
                    for (const auto& sub : if_s->else_branch) check_strict_stmts(sub.get());
                } else if (auto cs = dynamic_cast<const CaseStatementNode*>(s)) {
                    for (const auto& ci : cs->items) {
                        for (const auto& sub : ci.statements) check_strict_stmts(sub.get());
                    }
                } else if (auto for_s = dynamic_cast<const ForStatementNode*>(s)) {
                    for (const auto& sub : for_s->body) check_strict_stmts(sub.get());
                } else if (auto wh = dynamic_cast<const WhileStatementNode*>(s)) {
                    for (const auto& sub : wh->body) check_strict_stmts(sub.get());
                } else if (auto rep = dynamic_cast<const RepeatStatementNode*>(s)) {
                    for (const auto& sub : rep->body) check_strict_stmts(sub.get());
                } else if (auto fo = dynamic_cast<const ForeverStatementNode*>(s)) {
                    for (const auto& sub : fo->body) check_strict_stmts(sub.get());
                } else if (auto fe = dynamic_cast<const ForeachStatementNode*>(s)) {
                    for (const auto& sub : fe->body) check_strict_stmts(sub.get());
                }
            };
            for (const auto& s : bp.proc->body) {
                check_strict_stmts(s.get());
            }
            if (bp.proc->is_always_latch) {
                bool reads_any = false;
                std::function<void(const ExpressionNode*)> check_expr_reads = [&](const ExpressionNode* e) {
                    if (!e || reads_any) return;
                    if (dynamic_cast<const IdentifierNode*>(e) || dynamic_cast<const IndexSelectNode*>(e) || dynamic_cast<const MemberAccessNode*>(e)) {
                        reads_any = true;
                        return;
                    }
                    if (auto un = dynamic_cast<const UnaryOpNode*>(e)) check_expr_reads(un->operand.get());
                    else if (auto bin = dynamic_cast<const BinaryOpNode*>(e)) { check_expr_reads(bin->lhs.get()); check_expr_reads(bin->rhs.get()); }
                    else if (auto tern = dynamic_cast<const TernaryOpNode*>(e)) { check_expr_reads(tern->condition.get()); check_expr_reads(tern->true_expr.get()); check_expr_reads(tern->false_expr.get()); }
                    else if (auto cat = dynamic_cast<const ConcatNode*>(e)) { for (const auto& el : cat->elements) check_expr_reads(el.get()); }
                    else if (auto fc = dynamic_cast<const FunctionCallNode*>(e)) { for (const auto& a : fc->args) check_expr_reads(a.get()); }
                };
                std::function<void(const StatementNode*)> check_stmt_reads = [&](const StatementNode* s) {
                    if (!s || reads_any) return;
                    if (auto ba = dynamic_cast<const BlockingAssignNode*>(s)) {
                        check_expr_reads(ba->rhs.get());
                        check_expr_reads(ba->bit_idx.get());
                        check_expr_reads(ba->bit_lsb.get());
                    } else if (auto nba = dynamic_cast<const NonBlockingAssignNode*>(s)) {
                        check_expr_reads(nba->rhs.get());
                        check_expr_reads(nba->bit_idx.get());
                        check_expr_reads(nba->bit_lsb.get());
                    } else if (auto if_s = dynamic_cast<const IfStatementNode*>(s)) {
                        check_expr_reads(if_s->condition.get());
                        for (const auto& sub : if_s->then_branch) check_stmt_reads(sub.get());
                        for (const auto& sub : if_s->else_branch) check_stmt_reads(sub.get());
                    } else if (auto blk = dynamic_cast<const BlockStatementNode*>(s)) {
                        for (const auto& sub : blk->statements) check_stmt_reads(sub.get());
                    } else if (auto cs = dynamic_cast<const CaseStatementNode*>(s)) {
                        check_expr_reads(cs->selector.get());
                        for (const auto& item : cs->items) {
                            if (item.match_expr) check_expr_reads(item.match_expr.get());
                            for (const auto& exp : item.match_exprs) check_expr_reads(exp.get());
                            for (const auto& sub : item.statements) check_stmt_reads(sub.get());
                        }
                    }
                };
                for (const auto& s : bp.proc->body) check_stmt_reads(s.get());
                if (!reads_any) {
                    throw std::runtime_error("[CAS-LATCH] always_latch procedure body shall read at least one variable to determine latch behavior per IEEE 1800-2023 §9.2.2.3");
                }
            }
        }

        std::unordered_set<std::string> local_vars;
        for (auto& s : bp.proc->body) {
            collect_local_vars(s.get(), local_vars);
        }
        std::vector<TargetWriteInfo> norm_targets, pca_targets;
        for (auto& s : bp.proc->body) {
            collect_writes(s.get(), bp.scope, local_vars, norm_targets, pca_targets);
        }

        for (const auto& tw : norm_targets) {
            size_t raw_nid = resolve_target_net_id(tw.name, bp.scope);
            if (raw_nid != (size_t)-1) {
                size_t nid = result.canonical_net_map.empty() ? raw_nid : result.canonical_net_map[raw_nid];
                if (bp.proc->type == ProcessType::COMBINATIONAL) {
                    result.comb_target_net_ids.insert(nid);
                    result.comb_target_net_ids.insert(raw_nid);
                    if (nid < result.alias_members.size()) {
                        for (size_t a_nid : result.alias_members[nid]) {
                            result.comb_target_net_ids.insert(a_nid);
                        }
                    }
                }
                uint32_t w = result.netlist[nid].width > 0 ? result.netlist[nid].width : 1;
                uint32_t elem_w = 1;
                int64_t d0_left = 0;
                int64_t d0_right = 0;
                bool has_d0 = false;
                int64_t d1_low = 0;
                auto it_vdm = result.var_dimensions.find(result.netlist[nid].name);
                if (it_vdm == result.var_dimensions.end()) it_vdm = result.var_dimensions.find(tw.name);
                if (it_vdm != result.var_dimensions.end() && !it_vdm->second.dimensions.empty()) {
                    has_d0 = true;
                    d0_left = it_vdm->second.dimensions[0].left;
                    d0_right = it_vdm->second.dimensions[0].right;
                    if (it_vdm->second.dimensions.size() > 1) {
                        elem_w = (uint32_t)it_vdm->second.dimensions[1].size();
                        d1_low = it_vdm->second.dimensions[1].low();
                    }
                }
                uint32_t m_off = 0;
                uint32_t m_len = w;
                int64_t m_lsb = 0;
                bool is_member_write = false;
                auto dot_pos = tw.name.rfind('.');
                if (dot_pos != std::string::npos) {
                    std::string memb = tw.name.substr(dot_pos + 1);
                    if (resolve_struct_member_slice(nid, memb, bp.scope, m_off, m_len, m_lsb)) {
                        is_member_write = true;
                    }
                }
                if (is_member_write) {
                    if (tw.lsb >= 0 && tw.msb >= 0) {
                        int64_t eff_lsb = tw.lsb >= m_lsb ? (tw.lsb - m_lsb) : tw.lsb;
                        int64_t eff_msb = tw.msb >= m_lsb ? (tw.msb - m_lsb) : tw.msb;
                        int64_t start_b = (int64_t)m_off + eff_lsb;
                        int64_t end_b = (int64_t)m_off + eff_msb;
                        int64_t low = std::max((int64_t)0, std::min(start_b, end_b));
                        int64_t high = std::min((int64_t)w - 1, std::max(start_b, end_b));
                        for (int64_t b = low; b <= high; ++b) {
                            if (!bp.proc->is_decl_init) net_bit_drivers[nid][b].writing_procs.insert(i);
                            if (is_strict_proc) net_bit_drivers[nid][b].driven_by_strict_proc = true;
                        }
                    } else {
                        for (uint32_t b = m_off; b < m_off + m_len && b < w; ++b) {
                            if (!bp.proc->is_decl_init) net_bit_drivers[nid][b].writing_procs.insert(i);
                            if (is_strict_proc) net_bit_drivers[nid][b].driven_by_strict_proc = true;
                        }
                    }
                } else if (tw.lsb >= 0 && tw.msb >= 0) {
                    int64_t eff_lsb = tw.lsb;
                    int64_t eff_msb = tw.msb;
                    if (has_d0) {
                        if (d0_left >= d0_right) {
                            eff_lsb = tw.lsb - d0_right;
                            eff_msb = tw.msb - d0_right;
                        } else {
                            eff_lsb = d0_right - tw.msb;
                            eff_msb = d0_right - tw.lsb;
                        }
                    }
                    int64_t act_lsb = eff_lsb * (int64_t)elem_w;
                    int64_t act_msb = eff_msb * (int64_t)elem_w + (int64_t)elem_w - 1;
                    if (tw.has_dim2 && tw.lsb2 >= 0 && tw.msb2 >= 0) {
                        int64_t eff_lsb2 = tw.lsb2 >= d1_low ? (tw.lsb2 - d1_low) : tw.lsb2;
                        int64_t eff_msb2 = tw.msb2 >= d1_low ? (tw.msb2 - d1_low) : tw.msb2;
                        act_lsb = eff_lsb * (int64_t)elem_w + eff_lsb2;
                        act_msb = eff_msb * (int64_t)elem_w + eff_msb2;
                    }
                    if (act_lsb < (int64_t)net_bit_drivers[nid].size() && act_msb >= 0) {
                        int64_t low = std::max<int64_t>(0, act_lsb);
                        int64_t high = std::min(act_msb, (int64_t)net_bit_drivers[nid].size() - 1);
                        for (int64_t b = low; b <= high; ++b) {
                            if (!bp.proc->is_decl_init) net_bit_drivers[nid][b].writing_procs.insert(i);
                            if (is_strict_proc) net_bit_drivers[nid][b].driven_by_strict_proc = true;
                        }
                    }
                } else {
                    for (uint32_t b = 0; b < w; ++b) {
                        if (!bp.proc->is_decl_init) net_bit_drivers[nid][b].writing_procs.insert(i);
                        if (is_strict_proc) net_bit_drivers[nid][b].driven_by_strict_proc = true;
                    }
                }
            }
        }

        for (const auto& tw : pca_targets) {
            size_t raw_nid = resolve_target_net_id(tw.name, bp.scope);
            if (raw_nid != (size_t)-1) {
                size_t nid = result.canonical_net_map.empty() ? raw_nid : result.canonical_net_map[raw_nid];
                if (bp.proc->type == ProcessType::COMBINATIONAL) {
                    result.comb_target_net_ids.insert(nid);
                    result.comb_target_net_ids.insert(raw_nid);
                    if (nid < result.alias_members.size()) {
                        for (size_t a_nid : result.alias_members[nid]) {
                            result.comb_target_net_ids.insert(a_nid);
                        }
                    }
                }
                uint32_t w = result.netlist[nid].width > 0 ? result.netlist[nid].width : 1;
                for (uint32_t b = 0; b < w; ++b) {
                    net_bit_drivers[nid][b].targeted_by_pca = true;
                }
            }
        }
    }

    for (const auto& ca : result.continuous_assigns) {
        size_t raw_nid = ca.target.net_id;
        size_t nid = result.canonical_net_map.empty() ? raw_nid : result.canonical_net_map[raw_nid];
        uint32_t w = result.netlist[nid].width > 0 ? result.netlist[nid].width : 1;
        uint32_t off = ca.target.offset;
        uint32_t len = ca.target.width > 0 ? ca.target.width : 1;
        for (uint32_t b = off; b < off + len && b < w; ++b) {
            net_bit_drivers[nid][b].continuous_assign_count++;
            net_bit_drivers[nid][b].has_continuous_assign = true;
        }
    }

    for (const auto& bind : result.slice_bindings) {
        size_t raw_nid = bind.dst.net_id;
        size_t nid = result.canonical_net_map.empty() ? raw_nid : result.canonical_net_map[raw_nid];
        uint32_t w = result.netlist[nid].width > 0 ? result.netlist[nid].width : 1;
        uint32_t off = bind.dst.offset;
        uint32_t len = bind.dst.width > 0 ? bind.dst.width : 1;
        for (uint32_t b = off; b < off + len && b < w; ++b) {
            net_bit_drivers[nid][b].has_continuous_assign = true;
        }
    }

    for (size_t nid = 0; nid < result.netlist.size(); ++nid) {
        const auto& net = result.netlist[nid];
        uint32_t w = net.width > 0 ? net.width : 1;
        for (uint32_t b = 0; b < w; ++b) {
            const auto& bd = net_bit_drivers[nid][b];
            // Check procedural write to net (wire)
            if (net.kind == NetKind::WIRE && !bd.writing_procs.empty()) {
                if (!net.type_name.empty()) {
                    const_cast<Net&>(net).kind = NetKind::VAR;
                } else {
                    throw std::runtime_error("Procedural assignment to net '" + net.name + "' is illegal per IEEE 1800-2023 10.3");
                }
            }

            // Check variable driven by both continuous assign and procedural block
            if (net.kind == NetKind::VAR && bd.has_continuous_assign && !bd.writing_procs.empty()) {
                std::cerr << "[CAS-MVPD-DEBUG] Net: " << net.name << " bit: " << b << "\n";
                std::cerr << "  writing_procs size=" << bd.writing_procs.size() << "\n";
                for (auto proc_idx : bd.writing_procs) {
                    if (proc_idx < result.processes.size()) {
                        std::cerr << "    proc=" << result.processes[proc_idx].scope << "\n";
                    }
                }
                for (const auto& ca : result.continuous_assigns) {
                    size_t raw_n = ca.target.net_id;
                    size_t cn = result.canonical_net_map.empty() ? raw_n : result.canonical_net_map[raw_n];
                    if (cn == nid) {
                        std::cerr << "    CA: scope=" << ca.scope << " off=" << ca.target.offset 
                                  << " w=" << ca.target.width << "\n";
                    }
                }
                for (const auto& bind : result.slice_bindings) {
                    size_t raw_n = bind.dst.net_id;
                    size_t cn = result.canonical_net_map.empty() ? raw_n : result.canonical_net_map[raw_n];
                    if (cn == nid) {
                        std::cerr << "    BIND dst: net=" << result.netlist[bind.dst.net_id].name << " off=" << bind.dst.offset << "\n";
                        std::cerr << "         src: net=" << result.netlist[bind.src.net_id].name << " off=" << bind.src.offset << "\n";
                    }
                }
                throw std::runtime_error("[CAS-MVPD] Variable '" + net.name + "' driven by continuous assignment and procedural statement per IEEE 1800-2023 6.5");
            }

            if (bd.driven_by_strict_proc) {
                if (bd.writing_procs.size() > 1 || bd.has_continuous_assign) {
                    std::string var_name = net.name;
                    auto dot_pos = var_name.rfind('.');
                    if (dot_pos != std::string::npos) var_name = var_name.substr(dot_pos + 1);
                    throw std::runtime_error("[CAS-ICPD] Illegal combination of procedural drivers: variable '" + 
                                             var_name + "' driven in 'always_ff'/'always_comb' cannot be driven by multiple processes");
                }
            }

            // IEEE 1800-2023 §6.5 & §10.3.2: Variables cannot have multiple continuous drivers
            if (net.kind == NetKind::VAR) {
                if (bd.continuous_assign_count > 1) {
                    std::string var_name = net.name;
                    std::cerr << "[CAS-MCD-DEBUG] Variable: " << var_name << " bit: " << b 
                              << " driver count: " << bd.continuous_assign_count << "\n";
                    for (const auto& ca : result.continuous_assigns) {
                        size_t raw_n = ca.target.net_id;
                        size_t cn = result.canonical_net_map.empty() ? raw_n : result.canonical_net_map[raw_n];
                        if (cn == nid) {
                            std::cerr << "   CA: scope=" << ca.scope << " off=" << ca.target.offset 
                                      << " w=" << ca.target.width << "\n";
                        }
                    }
                    auto dot_pos = var_name.rfind('.');
                    if (dot_pos != std::string::npos) var_name = var_name.substr(dot_pos + 1);
                    throw std::runtime_error("[CAS-MCD] Illegal combination of continuous drivers: variable '" + 
                                             var_name + "' cannot be driven by multiple continuous assignments.");
                }
            }
        }
    }

    return std::move(result);
}
