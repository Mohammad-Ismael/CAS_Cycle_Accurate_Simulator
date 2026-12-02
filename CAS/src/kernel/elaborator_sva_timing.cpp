#include "elaborator_internal.hpp"

void elaborate_module_timing_checks(
    ElaborationResult& result,
    ModuleNode* mod,
    const std::string& scope,
    const std::function<uint64_t(ExpressionNode*)>& eval_const
) {
    for (auto& tc : mod->timing_checks) {
        RuntimeTimingCheck rtc;
        rtc.type = tc->type;
        rtc.scope = scope;
        rtc.file = tc->file;
        rtc.line = tc->line;

        // Resolve reference signal
        std::string scoped_ref = scope + "." + tc->ref_event.signal_name;
        auto it_ref = result.net_map.find(scoped_ref);
        if (it_ref != result.net_map.end()) {
            rtc.ref_net_id = it_ref->second;
            rtc.ref_name = tc->ref_event.signal_name;
        } else {
            rtc.ref_name = tc->ref_event.signal_name;
        }
        rtc.ref_edge = tc->ref_event.edge;

        // Resolve data signal (if applicable)
        if (!tc->data_event.signal_name.empty()) {
            std::string scoped_data = scope + "." + tc->data_event.signal_name;
            auto it_data = result.net_map.find(scoped_data);
            if (it_data != result.net_map.end()) {
                rtc.data_net_id = it_data->second;
                rtc.data_name = tc->data_event.signal_name;
            } else {
                rtc.data_name = tc->data_event.signal_name;
            }
            rtc.data_edge = tc->data_event.edge;
        }

        if (tc->limit_expr) {
            rtc.limit_ticks = eval_const(tc->limit_expr.get());
        }
        if (tc->threshold_expr) {
            rtc.threshold_ticks = eval_const(tc->threshold_expr.get());
        }

        if (!tc->notifier_name.empty()) {
            std::string scoped_notif = scope + "." + tc->notifier_name;
            auto it_notif = result.net_map.find(scoped_notif);
            if (it_notif != result.net_map.end()) {
                rtc.notifier_net_id = it_notif->second;
                rtc.notifier_name = tc->notifier_name;
            } else {
                rtc.notifier_name = tc->notifier_name;
            }
        }

        result.timing_checks.push_back(rtc);
    }
}

void elaborate_module_sva(
    ElaborationResult& result,
    ModuleNode* mod,
    const std::string& scope
) {
    for (auto& prop : mod->properties) {
        std::string full_prop_name = scope.empty() ? prop->name : (scope + "." + prop->name);
        result.property_defs[full_prop_name] = prop;
        result.property_defs[prop->name] = prop;
        result.property_names.insert(full_prop_name);
        result.property_names.insert(prop->name);
    }

    for (auto& seq : mod->sequences) {
        std::string full_seq_name = scope.empty() ? seq->name : (scope + "." + seq->name);
        result.sequence_defs[full_seq_name] = seq;
        result.sequence_defs[seq->name] = seq;
        result.sequence_names.insert(full_seq_name);
        result.sequence_names.insert(seq->name);
    }

    for (auto& asrt : mod->assertions) {
        SvaAssertionInstance inst;
        inst.label = asrt->label;
        inst.property_name = asrt->property_name;
        inst.scope = scope;

        if (!asrt->label.empty()) {
            std::string full_label = scope.empty() ? asrt->label : (scope + "." + asrt->label);
            result.assertion_names.insert(full_label);
            result.assertion_names.insert(asrt->label);
        }

        std::string prop_scope = scope;
        if (!asrt->property_name.empty() && asrt->property_name.find('.') != std::string::npos) {
            std::string prefix = asrt->property_name.substr(0, asrt->property_name.rfind('.'));
            prop_scope = scope.empty() ? prefix : (scope + "." + prefix);
            inst.scope = prop_scope;
        }

        PropertyNode* target_prop = nullptr;
        std::shared_ptr<PropertyNode> seq_as_prop = nullptr;
        if (!asrt->property_name.empty()) {
            std::string full_pname = scope.empty() ? asrt->property_name : (scope + "." + asrt->property_name);
            if (result.property_defs.count(full_pname)) target_prop = result.property_defs[full_pname].get();
            else if (result.property_defs.count(asrt->property_name)) target_prop = result.property_defs[asrt->property_name].get();
            else if (mod->property_map.count(asrt->property_name)) target_prop = mod->property_map[asrt->property_name];

            if (!target_prop) {
                std::shared_ptr<SequenceNode> target_seq = nullptr;
                if (result.sequence_defs.count(full_pname)) target_seq = result.sequence_defs[full_pname];
                else if (result.sequence_defs.count(asrt->property_name)) target_seq = result.sequence_defs[asrt->property_name];
                else if (mod->sequence_map.count(asrt->property_name)) target_seq = std::shared_ptr<SequenceNode>(mod->sequence_map[asrt->property_name], [](SequenceNode*){});
                if (target_seq) {
                    seq_as_prop = std::make_shared<PropertyNode>();
                    seq_as_prop->name = target_seq->name;
                    seq_as_prop->clock_edge = target_seq->clock_edge;
                    seq_as_prop->clock_signal = target_seq->clock_signal;
                    seq_as_prop->local_vars = target_seq->local_vars;
                    std::vector<SequenceConcatItem> items;
                    for (const auto& it : target_seq->items) {
                        items.push_back({it.cycle_delay, it.max_cycle_delay, it.is_range, it.clock_signal, it.clock_edge, it.expr ? it.expr->clone() : nullptr});
                    }
                    if (items.size() > 1) {
                        std::vector<SequenceConcatItem> ant_items;
                        ant_items.push_back(std::move(items[0]));
                        seq_as_prop->antecedent = std::make_unique<SequenceConcatNode>(std::move(ant_items));
                        std::vector<SequenceConcatItem> cons_items;
                        for (size_t k = 1; k < items.size(); ++k) {
                            cons_items.push_back(std::move(items[k]));
                        }
                        seq_as_prop->consequent = std::make_unique<SequenceConcatNode>(std::move(cons_items));
                        seq_as_prop->imp_type = ImplicationType::OVERLAPPING;
                    } else {
                        seq_as_prop->antecedent = std::make_unique<SequenceConcatNode>(std::move(items));
                    }
                    asrt->inlined_property = seq_as_prop;
                    target_prop = seq_as_prop.get();
                }
            }
        } else if (asrt->inlined_property) {
            target_prop = asrt->inlined_property.get();
        }

        if (target_prop) {
            inst.clock_edge = target_prop->clock_edge;
            inst.clock_signal = target_prop->clock_signal;

            std::string clk_scoped = prop_scope.empty() ? target_prop->clock_signal : (prop_scope + "." + target_prop->clock_signal);
            if (result.net_map.find(clk_scoped) != result.net_map.end()) {
                inst.clock_net_id = result.net_map.at(clk_scoped);
            } else if (result.net_map.find(target_prop->clock_signal) != result.net_map.end()) {
                inst.clock_net_id = result.net_map.at(target_prop->clock_signal);
            } else {
                std::string clk_sc = scope.empty() ? target_prop->clock_signal : (scope + "." + target_prop->clock_signal);
                if (result.net_map.find(clk_sc) != result.net_map.end()) {
                    inst.clock_net_id = result.net_map.at(clk_sc);
                }
            }

            inst.disable_expr = target_prop->disable_expr.get();
            inst.imp_type = target_prop->imp_type;
            inst.antecedent = target_prop->antecedent.get();
            inst.consequent = target_prop->consequent.get();
            inst.local_vars = target_prop->local_vars;
            for (const auto& lv : target_prop->local_vars) {
                result.sva_local_var_names.insert(lv.name);
                if (!scope.empty()) result.sva_local_var_names.insert(scope + "." + lv.name);
            }
            extract_sequence_steps(inst.consequent ? inst.consequent : inst.antecedent, inst.consequent_steps);

            if (inst.clock_net_id == (size_t)-1 && !inst.consequent_steps.empty()) {
                for (const auto& st : inst.consequent_steps) {
                    if (!st.clock_signal.empty()) {
                        std::string sc = prop_scope.empty() ? st.clock_signal : (prop_scope + "." + st.clock_signal);
                        if (result.net_map.find(sc) != result.net_map.end()) {
                            inst.clock_net_id = result.net_map.at(sc);
                            inst.clock_edge = st.clock_edge;
                            inst.clock_signal = st.clock_signal;
                            break;
                        } else if (result.net_map.find(st.clock_signal) != result.net_map.end()) {
                            inst.clock_net_id = result.net_map.at(st.clock_signal);
                            inst.clock_edge = st.clock_edge;
                            inst.clock_signal = st.clock_signal;
                            break;
                        }
                    }
                }
            }
        }

        for (auto& s : asrt->pass_statements) {
            inst.pass_statements.push_back(s.get());
        }
        for (auto& s : asrt->fail_statements) {
            inst.fail_statements.push_back(s.get());
        }

        result.sva_assertions.push_back(std::move(inst));
    }
}

void elaborate_generate_sva(
    ElaborationResult& result,
    GenerateBlock* blk,
    ModuleNode* current_module,
    const std::string& current_scope
) {
    for (const auto& asrt : blk->assertions) {
        SvaAssertionInstance inst;
        inst.label = asrt->label;
        inst.property_name = asrt->property_name;
        inst.scope = current_scope;

        if (!asrt->label.empty()) {
            std::string full_label = current_scope.empty() ? asrt->label : (current_scope + "." + asrt->label);
            result.assertion_names.insert(full_label);
            result.assertion_names.insert(asrt->label);
        }

        std::string prop_scope = current_scope;
        if (!asrt->property_name.empty() && asrt->property_name.find('.') != std::string::npos) {
            std::string prefix = asrt->property_name.substr(0, asrt->property_name.rfind('.'));
            prop_scope = current_scope.empty() ? prefix : (current_scope + "." + prefix);
            inst.scope = prop_scope;
        }

        PropertyNode* target_prop = nullptr;
        if (!asrt->property_name.empty()) {
            std::string full_pname = current_scope.empty() ? asrt->property_name : (current_scope + "." + asrt->property_name);
            if (result.property_defs.count(full_pname)) target_prop = result.property_defs[full_pname].get();
            else if (result.property_defs.count(asrt->property_name)) target_prop = result.property_defs[asrt->property_name].get();
            else if (current_module && current_module->property_map.count(asrt->property_name)) target_prop = current_module->property_map[asrt->property_name];
        } else if (asrt->inlined_property) {
            target_prop = asrt->inlined_property.get();
        }

        if (target_prop) {
            inst.clock_edge = target_prop->clock_edge;
            inst.clock_signal = target_prop->clock_signal;

            std::string clk_scoped = prop_scope.empty() ? target_prop->clock_signal : (prop_scope + "." + target_prop->clock_signal);
            if (result.net_map.find(clk_scoped) != result.net_map.end()) {
                inst.clock_net_id = result.net_map.at(clk_scoped);
            } else if (result.net_map.find(target_prop->clock_signal) != result.net_map.end()) {
                inst.clock_net_id = result.net_map.at(target_prop->clock_signal);
            } else {
                std::string clk_sc = current_scope.empty() ? target_prop->clock_signal : (current_scope + "." + target_prop->clock_signal);
                if (result.net_map.find(clk_sc) != result.net_map.end()) {
                    inst.clock_net_id = result.net_map.at(clk_sc);
                }
            }

            inst.disable_expr = target_prop->disable_expr.get();
            inst.imp_type = target_prop->imp_type;
            inst.antecedent = target_prop->antecedent.get();
            inst.consequent = target_prop->consequent.get();
            inst.local_vars = target_prop->local_vars;
            for (const auto& lv : target_prop->local_vars) {
                result.sva_local_var_names.insert(lv.name);
                if (!current_scope.empty()) result.sva_local_var_names.insert(current_scope + "." + lv.name);
            }
            extract_sequence_steps(inst.consequent ? inst.consequent : inst.antecedent, inst.consequent_steps);
        }

        for (auto& s : asrt->pass_statements) {
            inst.pass_statements.push_back(s.get());
        }
        for (auto& s : asrt->fail_statements) {
            inst.fail_statements.push_back(s.get());
        }

        result.sva_assertions.push_back(std::move(inst));
    }
}
