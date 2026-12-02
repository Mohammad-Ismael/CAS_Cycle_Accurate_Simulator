#include "expr_eval_internal.hpp"

LogicVal ExprEvaluator::eval_sys_or_query(ExpressionNode* expr, const std::string& scope, bool& handled) {
    handled = true;
    if (auto aqn = dynamic_cast<ArrayQueryNode*>(expr)) {
        std::string var_name = "";
        bool is_index_select = false;
        if (auto id = dynamic_cast<IdentifierNode*>(aqn->array_expr.get())) {
            var_name = id->name;
        } else if (auto ma = dynamic_cast<MemberAccessNode*>(aqn->array_expr.get())) {
            var_name = ma->var_name + "." + ma->member_name;
        } else if (auto idx = dynamic_cast<IndexSelectNode*>(aqn->array_expr.get())) {
            var_name = idx->name;
            is_index_select = true;
        }

        VariableDimMetadata meta;
        bool found = false;

        // Check local variables in execution context
        if (!var_name.empty() && context.has_active_frame()) {
            LocalVar* loc = context.lookup_local(var_name);
            if (loc) {
                if (loc->is_dynamic_array) {
                    meta.is_dynamic = true;
                    meta.is_vector_or_array = true;
                    meta.unpacked_dims = 1;
                    int64_t n = (int64_t)loc->dyn_array_data.size();
                    int64_t r = (n > 0) ? (n - 1) : -1;
                    meta.dimensions.push_back({0, r, true, true, false});
                    if (loc->dyn_array_data.elem_width > 1) {
                        meta.dimensions.push_back({(int64_t)loc->dyn_array_data.elem_width - 1, 0, false, false, false});
                    }
                    found = true;
                } else if (loc->is_queue) {
                    meta.is_queue = true;
                    meta.is_vector_or_array = true;
                    meta.unpacked_dims = 1;
                    int64_t n = (int64_t)loc->queue_data.size();
                    int64_t r = (n > 0) ? (n - 1) : -1;
                    meta.dimensions.push_back({0, r, true, false, true});
                    if (loc->queue_data.elem_width > 1) {
                        meta.dimensions.push_back({(int64_t)loc->queue_data.elem_width - 1, 0, false, false, false});
                    }
                    found = true;
                } else if (!loc->dimensions.empty()) {
                    meta.dimensions = loc->dimensions;
                    meta.unpacked_dims = loc->unpacked_dims;
                    meta.is_vector_or_array = true;
                    found = true;
                } else if (loc->value.is_string || loc->type_name == "string") {
                    meta.is_vector_or_array = true;
                    meta.unpacked_dims = 0;
                    int64_t n = (int64_t)loc->value.str_val.size();
                    int64_t r = (n > 0) ? (n - 1) : 0;
                    meta.dimensions.push_back({0, r, false, false, false});
                    found = true;
                } else if (loc->width > 1) {
                    meta.dimensions.push_back({(int64_t)loc->width - 1, 0, false, false, false});
                    meta.unpacked_dims = 0;
                    meta.is_vector_or_array = true;
                    found = true;
                }
            }
        }

        // Check call stack
        if (!found && !var_name.empty() && current_bp && !current_bp->call_stack.empty()) {
            for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                LocalVar* loc = it->local_frame.get_var(var_name);
                if (loc) {
                    if (loc->is_dynamic_array) {
                        meta.is_dynamic = true;
                        meta.is_vector_or_array = true;
                        meta.unpacked_dims = 1;
                        int64_t n = (int64_t)loc->dyn_array_data.size();
                        int64_t r = (n > 0) ? (n - 1) : -1;
                        meta.dimensions.push_back({0, r, true, true, false});
                        if (loc->dyn_array_data.elem_width > 1) {
                            meta.dimensions.push_back({(int64_t)loc->dyn_array_data.elem_width - 1, 0, false, false, false});
                        }
                        found = true;
                        break;
                    } else if (loc->is_queue) {
                        meta.is_queue = true;
                        meta.is_vector_or_array = true;
                        meta.unpacked_dims = 1;
                        int64_t n = (int64_t)loc->queue_data.size();
                        int64_t r = (n > 0) ? (n - 1) : -1;
                        meta.dimensions.push_back({0, r, true, false, true});
                        if (loc->queue_data.elem_width > 1) {
                            meta.dimensions.push_back({(int64_t)loc->queue_data.elem_width - 1, 0, false, false, false});
                        }
                        found = true;
                        break;
                    } else if (!loc->dimensions.empty()) {
                        meta.dimensions = loc->dimensions;
                        meta.unpacked_dims = loc->unpacked_dims;
                        meta.is_vector_or_array = true;
                        found = true;
                        break;
                    } else if (loc->value.is_string || loc->type_name == "string") {
                        meta.is_vector_or_array = true;
                        meta.unpacked_dims = 0;
                        int64_t n = (int64_t)loc->value.str_val.size();
                        int64_t r = (n > 0) ? (n - 1) : 0;
                        meta.dimensions.push_back({0, r, false, false, false});
                        found = true;
                        break;
                    } else if (loc->width > 1) {
                        meta.dimensions.push_back({(int64_t)loc->width - 1, 0, false, false, false});
                        meta.unpacked_dims = 0;
                        meta.is_vector_or_array = true;
                        found = true;
                        break;
                    }
                }
            }
        }

        // Check engine dynamic array
        if (!found && !var_name.empty()) {
            DynamicArrayObject* da = engine.get_dynamic_array(var_name, scope);
            if (da) {
                meta.is_dynamic = true;
                meta.is_vector_or_array = true;
                meta.unpacked_dims = 1;
                int64_t n = (int64_t)da->size();
                int64_t r = (n > 0) ? (n - 1) : -1;
                meta.dimensions.push_back({0, r, true, true, false});
                if (da->elem_width > 1) {
                    meta.dimensions.push_back({(int64_t)da->elem_width - 1, 0, false, false, false});
                }
                found = true;
            }
        }

        // Check engine queue
        if (!found && !var_name.empty()) {
            QueueObject* q = engine.get_queue(var_name, scope);
            if (q) {
                meta.is_queue = true;
                meta.is_vector_or_array = true;
                meta.unpacked_dims = 1;
                int64_t n = (int64_t)q->size();
                int64_t r = (n > 0) ? (n - 1) : -1;
                meta.dimensions.push_back({0, r, true, false, true});
                if (q->elem_width > 1) {
                    meta.dimensions.push_back({(int64_t)q->elem_width - 1, 0, false, false, false});
                }
                found = true;
            }
        }

        // Check engine memory_map (unpacked array)
        if (!found && !var_name.empty()) {
            std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
            std::string mem_key = "";
            if (engine.memory_map.find(scoped_var) != engine.memory_map.end()) mem_key = scoped_var;
            else if (engine.memory_map.find(var_name) != engine.memory_map.end()) mem_key = var_name;
            if (!mem_key.empty()) {
                const auto& mem = engine.memory_map.at(mem_key);
                meta.dimensions = mem.dimensions;
                meta.unpacked_dims = mem.unpacked_dims_count;
                meta.is_vector_or_array = true;
                found = true;
            }
        }

        // Check engine.var_dimensions
        if (!found && !var_name.empty()) {
            std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
            if (engine.var_dimensions.find(scoped_var) != engine.var_dimensions.end()) {
                meta = engine.var_dimensions.at(scoped_var);
                found = true;
            } else if (engine.var_dimensions.find(var_name) != engine.var_dimensions.end()) {
                meta = engine.var_dimensions.at(var_name);
                found = true;
            }
        }

        // Check engine.net_map
        if (!found && !var_name.empty()) {
            std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
            size_t nid = (size_t)-1;
            if (engine.net_map.find(scoped_var) != engine.net_map.end()) nid = engine.net_map.at(scoped_var);
            else if (engine.net_map.find(var_name) != engine.net_map.end()) nid = engine.net_map.at(var_name);
            if (nid != (size_t)-1) {
                const auto& net = engine.netlist[nid];
                if (net.width > 1) {
                    meta.dimensions.push_back({(int64_t)net.width - 1, 0, false, false, false});
                    meta.unpacked_dims = 0;
                    meta.is_vector_or_array = true;
                    found = true;
                }
            }
        }

        // Check Parser::find_type_dim_metadata
        if (!found && !var_name.empty()) {
            const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(var_name);
            if (tmeta && !tmeta->dimensions.empty()) {
                meta = *tmeta;
                found = true;
            }
        }

        if (!found && !var_name.empty()) {
            std::string scoped_var = scope.empty() ? var_name : (scope + "." + var_name);
            LogicVal pval;
            bool has_pval = false;
            if (engine.param_val_map.count(scoped_var)) {
                pval = engine.param_val_map.at(scoped_var);
                has_pval = true;
            } else if (engine.param_val_map.count(var_name)) {
                pval = engine.param_val_map.at(var_name);
                has_pval = true;
            } else if (engine.param_map.count(scoped_var)) {
                pval = LogicVal::make_known(32, engine.param_map.at(scoped_var));
                has_pval = true;
            } else if (engine.param_map.count(var_name)) {
                pval = LogicVal::make_known(32, engine.param_map.at(var_name));
                has_pval = true;
            }
            if (has_pval) {
                uint32_t w = pval.width > 0 ? pval.width : 32;
                meta.dimensions.push_back({(int64_t)w - 1, 0, false, false, false});
                meta.unpacked_dims = 0;
                meta.is_vector_or_array = true;
                found = true;
            }
        }

        if (found && is_index_select && !meta.dimensions.empty()) {
            meta.dimensions.erase(meta.dimensions.begin());
            if (meta.unpacked_dims > 0) meta.unpacked_dims--;
        }

        // Diagnostic enforcement: non-array / non-vector variables
        if (!found || !meta.is_vector_or_array || meta.dimensions.empty()) {
            throw std::runtime_error("[CAS-DTINPCIL] Illegal first argument to array query system function; please pass an array identifier or array data type");
        }

        if (aqn->query_type == ArrayQueryType::DIMENSIONS) {
            return LogicVal::make_known(32, meta.dimensions.size(), true);
        }
        if (aqn->query_type == ArrayQueryType::UNPACKED_DIMENSIONS) {
            return LogicVal::make_known(32, meta.unpacked_dims, true);
        }

        int64_t dim = 1;
        if (aqn->dim_expr) {
            LogicVal dval = eval(aqn->dim_expr.get(), scope);
            dim = (int64_t)dval.aval;
        }

        // Diagnostic enforcement: invalid dimension index
        if (dim < 1 || (size_t)dim > meta.dimensions.size()) {
            throw std::runtime_error("[CAS-DTINPCIL] Invalid dimension index " + std::to_string(dim) + " for array querying function per IEEE 1800-2023 section 7.11");
        }

        const auto& d = meta.dimensions[dim - 1];
        switch (aqn->query_type) {
            case ArrayQueryType::SIZE:
                return LogicVal::make_known(32, (uint64_t)d.size(), true);
            case ArrayQueryType::LEFT:
                return LogicVal::make_known(32, (uint64_t)(int64_t)d.left, true);
            case ArrayQueryType::RIGHT:
                return LogicVal::make_known(32, (uint64_t)(int64_t)d.right, true);
            case ArrayQueryType::LOW:
                return LogicVal::make_known(32, (uint64_t)(int64_t)d.low(), true);
            case ArrayQueryType::HIGH:
                return LogicVal::make_known(32, (uint64_t)(int64_t)d.high(), true);
            case ArrayQueryType::INCREMENT: {
                int64_t inc = d.increment();
                uint64_t val = (inc < 0) ? (uint64_t)(uint32_t)-1 : (uint64_t)inc;
                LogicVal res = LogicVal::make_known(32, val, true);
                return res;
            }
            default:
                break;
        }
        return LogicVal::make_x(32);
    }

    if (auto cast_call = dynamic_cast<SysCastCallNode*>(expr)) {
        if (!cast_call->dest_expr) {
            throw std::runtime_error("[CAS-DTINPCIL] Destination argument of $cast must be a singular variable lvalue per IEEE 1800-2023 section 6.24.2");
        }

        std::string dest_name;
        std::string obj_name;
        bool is_member = false;
        bool is_index = false;

        if (auto id = dynamic_cast<IdentifierNode*>(cast_call->dest_expr.get())) {
            dest_name = id->name;
        } else if (auto mem = dynamic_cast<MemberAccessNode*>(cast_call->dest_expr.get())) {
            dest_name = mem->member_name;
            obj_name = mem->var_name;
            is_member = true;
        } else if (auto idx = dynamic_cast<IndexSelectNode*>(cast_call->dest_expr.get())) {
            dest_name = idx->name;
            is_index = true;
        } else {
            throw std::runtime_error("[CAS-DTINPCIL] Destination argument of $cast must be a singular variable lvalue per IEEE 1800-2023 section 6.24.2");
        }

        // Check if destination is a parameter or constant
        std::string param_key = scope.empty() ? dest_name : (scope + "." + dest_name);
        if (engine.param_map.count(param_key) || engine.param_map.count(dest_name)) {
            throw std::runtime_error("[CAS-DTINPCIL] Destination argument of $cast must be a variable, not a constant/parameter per IEEE 1800-2023 section 6.24.2: '" + dest_name + "'");
        }

        // Check if destination is a Net (wire, wand, wor, tri) rather than a variable
        size_t dest_nid = engine.get_net_id(scope, dest_name);
        if (dest_nid != (size_t)-1 && !is_member && !is_index) {
            if (engine.netlist[dest_nid].kind != NetKind::VAR) {
                throw std::runtime_error("[CAS-DTINPCIL] Destination argument of $cast must be a variable, not a net per IEEE 1800-2023 section 6.24.2: '" + dest_name + "'");
            }
        }

        LocalVar* dest_local = nullptr;
        if (!is_member) {
            if (context.has_active_frame()) {
                dest_local = context.lookup_local(dest_name);
            }
            if (!dest_local && current_bp && !current_bp->call_stack.empty()) {
                for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                    dest_local = it->local_frame.get_var(dest_name);
                    if (dest_local) break;
                }
            }
        }

        // 1. Check if destination is a Class Handle
        bool is_class_dest = false;
        std::string dest_class_type;
        if (dest_local) {
            if (dest_local->is_class_handle || engine.is_class(dest_local->class_type_name) || engine.is_class(dest_local->type_name)) {
                is_class_dest = true;
                dest_class_type = !dest_local->class_type_name.empty() ? dest_local->class_type_name : dest_local->type_name;
            }
        } else if (dest_nid != (size_t)-1) {
            if (engine.netlist[dest_nid].is_class_handle || engine.is_class(engine.netlist[dest_nid].type_name)) {
                is_class_dest = true;
                dest_class_type = !engine.netlist[dest_nid].type_name.empty() ? engine.netlist[dest_nid].type_name : engine.get_class_type(dest_name, scope);
            }
        } else if (current_this && current_this->has_property(dest_name)) {
            if (current_this->class_def) {
                auto mv = current_this->class_def->find_member_var(dest_name);
                if (mv && (mv->is_class_handle || engine.is_class(mv->class_type_name))) {
                    is_class_dest = true;
                    dest_class_type = mv->class_type_name;
                }
            }
        }

        if (is_class_dest) {
            if (dynamic_cast<NullNode*>(cast_call->src_expr.get())) {
                if (dest_local) dest_local->value = LogicVal(64, 0, 0);
                else if (dest_nid != (size_t)-1) engine.netlist[dest_nid].set(LogicVal(64, 0, 0));
                else if (current_this && current_this->has_property(dest_name)) current_this->set_property(dest_name, LogicVal(64, 0, 0));
                return LogicVal::make_known(32, 1);
            }

            // Incompatible type validation
            if (auto src_id = dynamic_cast<IdentifierNode*>(cast_call->src_expr.get())) {
                LocalVar* sloc = nullptr;
                if (context.has_active_frame()) sloc = context.lookup_local(src_id->name);
                if (!sloc && current_bp && !current_bp->call_stack.empty()) {
                    for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                        sloc = it->local_frame.get_var(src_id->name);
                        if (sloc) break;
                    }
                }
                size_t snid = engine.get_net_id(scope, src_id->name);
                if (sloc && !sloc->is_class_handle && !engine.is_class(sloc->type_name) && sloc->type_name != "chandle") {
                    throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast to class handle per IEEE 1800-2023 section 6.24.2: '" + src_id->name + "'");
                }
                if (!sloc && snid != (size_t)-1 && !engine.netlist[snid].is_class_handle && !engine.is_class(engine.netlist[snid].type_name)) {
                    throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast to class handle per IEEE 1800-2023 section 6.24.2: '" + src_id->name + "'");
                }
            }

            LogicVal src_val = eval(cast_call->src_expr.get(), scope);
            if (src_val.is_string || src_val.is_real) {
                throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast to class handle per IEEE 1800-2023 section 6.24.2");
            }

            uint64_t src_handle = src_val.aval;
            if (src_handle == 0) {
                if (dest_local) dest_local->value = LogicVal(64, 0, 0);
                else if (dest_nid != (size_t)-1) engine.netlist[dest_nid].set(LogicVal(64, 0, 0));
                else if (current_this && current_this->has_property(dest_name)) current_this->set_property(dest_name, LogicVal(64, 0, 0));
                return LogicVal::make_known(32, 1);
            }

            auto src_obj = engine.get_class_object(src_handle);
            if (!src_obj) {
                return LogicVal::make_known(32, 0);
            }

            if (src_obj->is_instance_of(dest_class_type)) {
                if (dest_local) dest_local->value = LogicVal(64, src_handle, 0);
                else if (dest_nid != (size_t)-1) engine.netlist[dest_nid].set(LogicVal(64, src_handle, 0));
                else if (current_this && current_this->has_property(dest_name)) current_this->set_property(dest_name, LogicVal(64, src_handle, 0));
                return LogicVal::make_known(32, 1);
            } else {
                return LogicVal::make_known(32, 0);
            }
        }

        // 2. Check if destination is an Enum variable
        const EnumType* dest_enum_type = nullptr;
        std::string dest_tname = dest_local ? dest_local->type_name : (dest_nid != (size_t)-1 ? engine.netlist[dest_nid].type_name : "");
        if (!dest_tname.empty()) {
            std::string scoped_et = scope.empty() ? dest_tname : (scope + "." + dest_tname);
            if (engine.enum_types.find(scoped_et) != engine.enum_types.end()) {
                dest_enum_type = &engine.enum_types.at(scoped_et);
            } else if (engine.enum_types.find(dest_tname) != engine.enum_types.end()) {
                dest_enum_type = &engine.enum_types.at(dest_tname);
            } else {
                for (const auto& pkg_pair : engine.package_defs) {
                    std::string qname = pkg_pair.first + "::" + dest_tname;
                    if (engine.enum_types.find(qname) != engine.enum_types.end()) {
                        dest_enum_type = &engine.enum_types.at(qname);
                        break;
                    }
                }
            }
        }
        if (!dest_enum_type) {
            std::string scoped_var = scope.empty() ? dest_name : (scope + "." + dest_name);
            if (engine.var_to_enum_type.find(scoped_var) != engine.var_to_enum_type.end()) {
                std::string et_name = engine.var_to_enum_type.at(scoped_var);
                if (engine.enum_types.find(et_name) != engine.enum_types.end()) {
                    dest_enum_type = &engine.enum_types.at(et_name);
                }
            } else if (engine.var_to_enum_type.find(dest_name) != engine.var_to_enum_type.end()) {
                std::string et_name = engine.var_to_enum_type.at(dest_name);
                if (engine.enum_types.find(et_name) != engine.enum_types.end()) {
                    dest_enum_type = &engine.enum_types.at(et_name);
                }
            }
        }

        if (dest_enum_type) {
            if (dynamic_cast<NullNode*>(cast_call->src_expr.get())) {
                throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast to enum per IEEE 1800-2023 section 6.24.2");
            }
            if (auto src_id = dynamic_cast<IdentifierNode*>(cast_call->src_expr.get())) {
                LocalVar* sloc = nullptr;
                if (context.has_active_frame()) sloc = context.lookup_local(src_id->name);
                if (!sloc && current_bp && !current_bp->call_stack.empty()) {
                    for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                        sloc = it->local_frame.get_var(src_id->name);
                        if (sloc) break;
                    }
                }
                size_t snid = engine.get_net_id(scope, src_id->name);
                if (sloc && (sloc->is_class_handle || sloc->is_chandle || sloc->is_virtual_interface)) {
                    throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast to enum per IEEE 1800-2023 section 6.24.2: '" + src_id->name + "'");
                }
                if (!sloc && snid != (size_t)-1 && (engine.netlist[snid].is_class_handle || engine.netlist[snid].is_chandle || engine.netlist[snid].is_virtual_interface)) {
                    throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast to enum per IEEE 1800-2023 section 6.24.2: '" + src_id->name + "'");
                }
            }

            LogicVal src_val = eval(cast_call->src_expr.get(), scope);
            if (src_val.is_string || src_val.is_real) {
                throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast to enum per IEEE 1800-2023 section 6.24.2");
            }

            bool match_found = false;
            LogicVal matched_val;
            uint32_t ew = dest_enum_type->width;
            uint64_t mask = (ew >= 64) ? ~0ULL : ((1ULL << ew) - 1);

            bool out_of_width = false;
            if (!dest_enum_type->is_signed && src_val.width > ew) {
                if ((src_val.aval & ~mask) != 0 || (src_val.bval & ~mask) != 0) {
                    out_of_width = true;
                }
            }

            if (!out_of_width) {
                uint64_t masked_a = src_val.aval & mask;
                uint64_t masked_b = src_val.bval & mask;
                for (const auto& m : dest_enum_type->members) {
                    uint64_t m_mask = (m.val.width >= 64) ? ~0ULL : ((1ULL << m.val.width) - 1);
                    if ((m.val.aval & m_mask) == masked_a && (m.val.bval & m_mask) == masked_b) {
                        match_found = true;
                        matched_val = LogicVal(ew, masked_a, masked_b, dest_enum_type->is_signed);
                        break;
                    }
                }
            }

            if (match_found) {
                if (dest_local) dest_local->value = matched_val;
                else if (dest_nid != (size_t)-1) engine.netlist[dest_nid].set(matched_val);
                else if (current_this && current_this->has_property(dest_name)) current_this->set_property(dest_name, matched_val);
                return LogicVal::make_known(32, 1);
            } else {
                return LogicVal::make_known(32, 0);
            }
        }

        // 3. Singular Integral Destination
        if (dest_local || dest_nid != (size_t)-1 || (current_this && current_this->has_property(dest_name))) {
            if (dynamic_cast<NullNode*>(cast_call->src_expr.get())) {
                throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast per IEEE 1800-2023 section 6.24.2");
            }
            if (auto src_id = dynamic_cast<IdentifierNode*>(cast_call->src_expr.get())) {
                LocalVar* sloc = nullptr;
                if (context.has_active_frame()) sloc = context.lookup_local(src_id->name);
                if (!sloc && current_bp && !current_bp->call_stack.empty()) {
                    for (auto it = current_bp->call_stack.rbegin(); it != current_bp->call_stack.rend(); ++it) {
                        sloc = it->local_frame.get_var(src_id->name);
                        if (sloc) break;
                    }
                }
                size_t snid = engine.get_net_id(scope, src_id->name);
                if (sloc && (sloc->is_class_handle || sloc->is_chandle || sloc->is_virtual_interface)) {
                    throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast per IEEE 1800-2023 section 6.24.2: '" + src_id->name + "'");
                }
                if (!sloc && snid != (size_t)-1 && (engine.netlist[snid].is_class_handle || engine.netlist[snid].is_chandle || engine.netlist[snid].is_virtual_interface)) {
                    throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast per IEEE 1800-2023 section 6.24.2: '" + src_id->name + "'");
                }
            }

            LogicVal src_val = eval(cast_call->src_expr.get(), scope);
            if (src_val.is_string || src_val.is_real) {
                throw std::runtime_error("[CAS-DTINPCIL] Incompatible source type in $cast per IEEE 1800-2023 section 6.24.2");
            }

            uint32_t dest_w = dest_local ? dest_local->width : (dest_nid != (size_t)-1 ? engine.netlist[dest_nid].width : 32);
            bool dest_s = dest_local ? dest_local->is_signed : (dest_nid != (size_t)-1 ? engine.netlist[dest_nid].is_signed : false);
            LogicVal casted = LogicOps::cast_width(src_val, dest_w, dest_s);
            if (dest_local) dest_local->value = casted;
            else if (dest_nid != (size_t)-1) engine.netlist[dest_nid].set(casted);
            else if (current_this && current_this->has_property(dest_name)) current_this->set_property(dest_name, casted);
            return LogicVal::make_known(32, 1);
        }

        throw std::runtime_error("[CAS-DTINPCIL] Undefined destination variable in $cast per IEEE 1800-2023 section 6.24.2: '" + dest_name + "'");
    }

    if (auto fn_call = dynamic_cast<FunctionCallNode*>(expr)) {
        if (!fn_call->func_name.empty() && fn_call->func_name[0] == '$') {
            VpiSystfImpl* systf = VpiRuntime::find_systf(fn_call->func_name);
            if (systf && systf->data.calltf) {
                int res = systf->data.calltf(systf->data.user_data);
                return LogicVal::make_known(32, static_cast<uint64_t>(res));
            }
        }
        if (fn_call->func_name == "$time" || fn_call->func_name == "$realtime") {
            uint64_t unit_fs = 0;
            if (!current_class_def && current_bp && !current_bp->call_stack.empty() && current_bp->call_stack.back().task_node) {
                TaskNode* tn = current_bp->call_stack.back().task_node;
                if (!tn->scope.empty()) unit_fs = engine.get_scope_timeunit_fs(tn->scope);
                else if (!tn->name.empty()) unit_fs = engine.get_scope_timeunit_fs(tn->name);
            }
            if (unit_fs == 0) {
                unit_fs = (!current_class_def && current_bp && current_bp->cached_time_unit_fs > 0)
                    ? current_bp->cached_time_unit_fs
                    : engine.get_scope_timeunit_fs(scope);
            }
            if (unit_fs == 0) unit_fs = 1;
            uint64_t prec_fs = engine.global_prec_fs > 0 ? engine.global_prec_fs : 1000000ULL;
            uint64_t sim_fs = engine.get_sim_time() * prec_fs;
            if (fn_call->func_name == "$realtime") {
                return LogicVal::make_real((double)sim_fs / (double)unit_fs);
            }
            return LogicVal::make_known(64, sim_fs / unit_fs);
        }
        if (fn_call->func_name == "$stime") {
            return LogicVal::make_known(32, (uint32_t)engine.get_sim_time());
        }
        if (fn_call->func_name == "$random") {
            static uint32_t rng_state = 0x12345678;
            if (!fn_call->args.empty()) {
                LogicVal sval = eval(fn_call->args[0].get(), scope);
                if (!sval.is_unknown()) rng_state = (uint32_t)sval.aval;
            }
            rng_state = rng_state * 1103515245 + 12345;
            return LogicVal::make_known(32, (uint64_t)rng_state, true);
        }
        if (fn_call->func_name == "$urandom") {
            static uint32_t rng_state = 0x87654321;
            if (!fn_call->args.empty()) {
                LogicVal sval = eval(fn_call->args[0].get(), scope);
                if (!sval.is_unknown()) rng_state = (uint32_t)sval.aval;
            }
            rng_state = rng_state * 1103515245 + 12345;
            return LogicVal::make_known(32, (uint64_t)rng_state, false);
        }
        if (fn_call->func_name == "$urandom_range") {
            static uint32_t rng_state = 0xfeedbeef;
            uint32_t max_val = 0;
            uint32_t min_val = 0;
            if (!fn_call->args.empty()) {
                max_val = (uint32_t)eval(fn_call->args[0].get(), scope).aval;
                if (fn_call->args.size() > 1) {
                    min_val = (uint32_t)eval(fn_call->args[1].get(), scope).aval;
                }
            }
            if (min_val > max_val) std::swap(min_val, max_val);
            rng_state = rng_state * 1103515245 + 12345;
            uint32_t range = (max_val - min_val + 1);
            uint32_t res = range ? (min_val + (rng_state % range)) : min_val;
            return LogicVal::make_known(32, (uint64_t)res, false);
        }
        if (fn_call->func_name == "$unsigned") {
            if (fn_call->args.empty()) return LogicVal::make_x(32);
            LogicVal v = eval(fn_call->args[0].get(), scope);
            v.is_signed = false;
            return v;
        }
        if (fn_call->func_name == "$signed") {
            if (fn_call->args.empty()) return LogicVal::make_x(32);
            LogicVal v = eval(fn_call->args[0].get(), scope);
            v.is_signed = true;
            return v;
        }
        if (fn_call->func_name == "$sformatf") {
            if (fn_call->args.empty()) {
                return LogicVal::make_string("");
            }
            LogicVal fmt_val = eval(fn_call->args[0].get(), scope);
            std::string fmt_str = fmt_val.is_string ? fmt_val.str_val : "";
            std::stringstream ss;
            size_t arg_idx = 1;
            size_t fmt_len = fmt_str.size();
            for (size_t i = 0; i < fmt_len; ++i) {
                if (fmt_str[i] == '%' && i + 1 < fmt_len) {
                    ++i;
                    if (fmt_str[i] == '%') {
                        ss << '%';
                        continue;
                    }
                    bool pad_zero = false;
                    int width = 0;
                    if (fmt_str[i] == '0') {
                        pad_zero = true;
                        ++i;
                    }
                    while (i < fmt_len && std::isdigit((unsigned char)fmt_str[i])) {
                        width = width * 10 + (fmt_str[i] - '0');
                        ++i;
                    }
                    char spec = (i < fmt_len) ? fmt_str[i] : ' ';
                    if (spec == 'm') {
                        ss << scope;
                        continue;
                    }

                    if (arg_idx < fn_call->args.size()) {
                        LogicVal val = eval(fn_call->args[arg_idx++].get(), scope);
                        if (spec == 'c') {
                            char ch = static_cast<char>(val.aval & 0xFF);
                            ss << ch;
                        } else if (spec == 's') {
                            ss << val.to_ascii_string();
                        } else if (val.is_unknown() && (spec == 'd' || spec == 't')) {
                            ss << "x";
                        } else if (spec == 'd' || spec == 't') {
                            if (val.is_real) {
                                ss << (int64_t)std::llround(val.real_val);
                            } else if (val.is_signed) {
                                ss << val.to_signed();
                            } else {
                                if (val.width <= 64) ss << val.aval;
                                else ss << val.to_dec_string();
                            }
                        } else if (spec == 'f' || spec == 'F' || spec == 'g' || spec == 'G' || spec == 'e' || spec == 'E') {
                            ss << val.to_real();
                        } else if (spec == 'b') {
                            ss << val.to_bin_string();
                        } else if (spec == 'h' || spec == 'x') {
                            std::string hx = val.to_hex_string(true);
                            if (pad_zero && width > 0) {
                                while (hx.size() < (size_t)width) hx = "0" + hx;
                            }
                            ss << hx;
                        } else {
                            ss << val.aval;
                        }
                    }
                } else {
                    ss << fmt_str[i];
                }
            }
            return LogicVal::make_string(ss.str());
        }
        if (fn_call->func_name == "$rtoi") {
            if (!fn_call->args.empty()) {
                LogicVal arg_val = eval(fn_call->args[0].get(), scope);
                int64_t ival = 0;
                if (arg_val.is_real) {
                    ival = static_cast<int64_t>(arg_val.real_val);
                } else {
                    ival = static_cast<int64_t>(arg_val.aval);
                }
                return LogicVal::make_known(32, static_cast<uint64_t>(ival));
            }
            return LogicVal::make_known(32, 0);
        }
        if (fn_call->func_name == "$isunbounded") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $isunbounded requires exactly one argument per IEEE 1800-2023 section 20.6");
            }
            auto* arg = fn_call->args[0].get();
            bool is_unb = false;
            if (auto id = dynamic_cast<IdentifierNode*>(arg)) {
                if (id->name == "$" || id->name == "__CAS_QUEUE_DOLLAR__") {
                    is_unb = true;
                } else if (engine.unbounded_params.count(id->name) || engine.unbounded_params.count(scope + "." + id->name)) {
                    is_unb = true;
                }
            }
            return LogicVal::make_known(32, is_unb ? 1ULL : 0ULL);
        }
        if (fn_call->func_name == "$shortrealtobits") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $shortrealtobits requires exactly one argument per IEEE 1800-2023 section 20.5");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            float f = arg_val.is_real ? static_cast<float>(arg_val.real_val) : static_cast<float>(arg_val.aval);
            uint32_t bits = 0;
            std::memcpy(&bits, &f, sizeof(float));
            return LogicVal::make_known(32, static_cast<uint64_t>(bits));
        }
        if (fn_call->func_name == "$bitstoshortreal") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $bitstoshortreal requires exactly one argument per IEEE 1800-2023 section 20.5");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            uint32_t bits = static_cast<uint32_t>(arg_val.aval & 0xFFFFFFFFULL);
            float f = 0.0f;
            std::memcpy(&f, &bits, sizeof(float));
            return LogicVal::make_real(static_cast<double>(f));
        }
        if (fn_call->func_name == "$realtobits") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $realtobits requires exactly one argument per IEEE 1800-2023 section 20.5");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : static_cast<double>(arg_val.aval);
            uint64_t bits = 0;
            std::memcpy(&bits, &d, sizeof(double));
            return LogicVal::make_known(64, bits);
        }
        if (fn_call->func_name == "$bitstoreal") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $bitstoreal requires exactly one argument per IEEE 1800-2023 section 20.5");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            uint64_t bits = arg_val.aval;
            double d = 0.0;
            std::memcpy(&d, &bits, sizeof(double));
            return LogicVal::make_real(d);
        }
        if (fn_call->func_name == "$itor") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $itor requires exactly one argument per IEEE 1800-2023 section 20.5");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(d);
        }
        if (fn_call->func_name == "$ceil") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $ceil requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::ceil(d));
        }
        if (fn_call->func_name == "$floor") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $floor requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::floor(d));
        }
        if (fn_call->func_name == "$exp") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $exp requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::exp(d));
        }
        if (fn_call->func_name == "$ln") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $ln requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::log(d));
        }
        if (fn_call->func_name == "$log10") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $log10 requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::log10(d));
        }
        if (fn_call->func_name == "$pow") {
            if (fn_call->args.size() != 2) {
                throw std::runtime_error("[CAS-DTINPCIL] $pow requires exactly two arguments per IEEE 1800-2023 section 20.8");
            }
            LogicVal a0 = eval(fn_call->args[0].get(), scope);
            LogicVal a1 = eval(fn_call->args[1].get(), scope);
            double x = a0.is_real ? a0.real_val : (a0.is_signed ? static_cast<double>(a0.to_signed()) : static_cast<double>(a0.aval));
            double y = a1.is_real ? a1.real_val : (a1.is_signed ? static_cast<double>(a1.to_signed()) : static_cast<double>(a1.aval));
            return LogicVal::make_real(std::pow(x, y));
        }
        if (fn_call->func_name == "$sqrt") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $sqrt requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::sqrt(d));
        }
        if (fn_call->func_name == "$sin") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $sin requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::sin(d));
        }
        if (fn_call->func_name == "$cos") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $cos requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::cos(d));
        }
        if (fn_call->func_name == "$tan") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $tan requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::tan(d));
        }
        if (fn_call->func_name == "$asin") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $asin requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::asin(d));
        }
        if (fn_call->func_name == "$acos") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $acos requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::acos(d));
        }
        if (fn_call->func_name == "$atan") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $atan requires exactly one argument per IEEE 1800-2023 section 20.8");
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            double d = arg_val.is_real ? arg_val.real_val : (arg_val.is_signed ? static_cast<double>(arg_val.to_signed()) : static_cast<double>(arg_val.aval));
            return LogicVal::make_real(std::atan(d));
        }
        if (fn_call->func_name == "$atan2") {
            if (fn_call->args.size() != 2) {
                throw std::runtime_error("[CAS-DTINPCIL] $atan2 requires exactly two arguments per IEEE 1800-2023 section 20.8");
            }
            LogicVal a0 = eval(fn_call->args[0].get(), scope);
            LogicVal a1 = eval(fn_call->args[1].get(), scope);
            double y = a0.is_real ? a0.real_val : (a0.is_signed ? static_cast<double>(a0.to_signed()) : static_cast<double>(a0.aval));
            double x = a1.is_real ? a1.real_val : (a1.is_signed ? static_cast<double>(a1.to_signed()) : static_cast<double>(a1.aval));
            return LogicVal::make_real(std::atan2(y, x));
        }
        if (fn_call->func_name == "$hypot") {
            if (fn_call->args.size() != 2) {
                throw std::runtime_error("[CAS-DTINPCIL] $hypot requires exactly two arguments per IEEE 1800-2023 section 20.8");
            }
            LogicVal a0 = eval(fn_call->args[0].get(), scope);
            LogicVal a1 = eval(fn_call->args[1].get(), scope);
            double x = a0.is_real ? a0.real_val : (a0.is_signed ? static_cast<double>(a0.to_signed()) : static_cast<double>(a0.aval));
            double y = a1.is_real ? a1.real_val : (a1.is_signed ? static_cast<double>(a1.to_signed()) : static_cast<double>(a1.aval));
            return LogicVal::make_real(std::hypot(x, y));
        }
        if (fn_call->func_name == "$bits") {
            if (fn_call->args.size() != 1) {
                throw std::runtime_error("[CAS-DTINPCIL] $bits requires exactly one argument per IEEE 1800-2023 section 20.6.1");
            }
            auto* arg = fn_call->args[0].get();
            if (auto id = dynamic_cast<IdentifierNode*>(arg)) {
                std::string name = id->name;
                if (name == "bit" || name == "logic" || name == "reg") return LogicVal::make_known(32, 1);
                if (name == "byte") return LogicVal::make_known(32, 8);
                if (name == "shortint") return LogicVal::make_known(32, 16);
                if (name == "int" || name == "integer") return LogicVal::make_known(32, 32);
                if (name == "longint" || name == "time") return LogicVal::make_known(32, 64);

                std::string cur_s = scope;
                while (!cur_s.empty()) {
                    std::string cand = cur_s + "." + name;
                    auto it_e = engine.enum_types.find(cand);
                    if (it_e != engine.enum_types.end()) return LogicVal::make_known(32, it_e->second.width);
                    auto it_s = engine.struct_types.find(cand);
                    if (it_s != engine.struct_types.end()) return LogicVal::make_known(32, it_s->second.total_width);
                    auto it_sim = engine.simple_types.find(cand);
                    if (it_sim != engine.simple_types.end()) return LogicVal::make_known(32, it_sim->second.width);
                    auto dot = cur_s.rfind('.');
                    if (dot == std::string::npos) cur_s = "";
                    else cur_s = cur_s.substr(0, dot);
                }
                auto it_e = engine.enum_types.find(name);
                if (it_e != engine.enum_types.end()) return LogicVal::make_known(32, it_e->second.width);
                auto it_s = engine.struct_types.find(name);
                if (it_s != engine.struct_types.end()) return LogicVal::make_known(32, it_s->second.total_width);
                auto it_sim = engine.simple_types.find(name);
                if (it_sim != engine.simple_types.end()) return LogicVal::make_known(32, it_sim->second.width);

                const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(name);
                if (tmeta && !tmeta->dimensions.empty()) {
                    uint64_t total = 1;
                    for (const auto& d : tmeta->dimensions) total *= (uint64_t)d.size();
                    if (total > 0) return LogicVal::make_known(32, total);
                }
                for (const auto& kv : Parser::global_packages) {
                    auto sit = kv.second->struct_typedefs.find(name);
                    if (sit != kv.second->struct_typedefs.end()) {
                        return LogicVal::make_known(32, sit->second->total_width);
                    }
                    std::string qname = kv.first + "::" + name;
                    const VariableDimMetadata* qmeta = Parser::find_type_dim_metadata(qname);
                    if (qmeta && !qmeta->dimensions.empty()) {
                        uint64_t total = 1;
                        for (const auto& d : qmeta->dimensions) total *= (uint64_t)d.size();
                        if (total > 0) return LogicVal::make_known(32, total);
                    }
                }
            } else if (auto sma = dynamic_cast<StaticMemberAccessNode*>(arg)) {
                std::string qname = sma->class_type_name + "::" + sma->member_name;
                const VariableDimMetadata* tmeta = Parser::find_type_dim_metadata(qname);
                if (tmeta && !tmeta->dimensions.empty()) {
                    uint64_t total = 1;
                    for (const auto& d : tmeta->dimensions) total *= (uint64_t)d.size();
                    if (total > 0) return LogicVal::make_known(32, total);
                }
                if (engine.net_map.count(qname)) {
                    return LogicVal::make_known(32, engine.netlist[engine.net_map.at(qname)].width);
                }
                if (engine.struct_types.count(qname)) {
                    return LogicVal::make_known(32, engine.struct_types.at(qname).total_width);
                }
                if (engine.simple_types.count(qname)) {
                    return LogicVal::make_known(32, engine.simple_types.at(qname).width);
                }
                if (engine.enum_types.count(qname)) {
                    return LogicVal::make_known(32, engine.enum_types.at(qname).width);
                }
                if (engine.param_val_map.count(qname)) {
                    return LogicVal::make_known(32, engine.param_val_map.at(qname).width);
                }
                auto pit = Parser::global_packages.find(sma->class_type_name);
                if (pit != Parser::global_packages.end()) {
                    auto sit = pit->second->struct_typedefs.find(sma->member_name);
                    if (sit != pit->second->struct_typedefs.end()) {
                        return LogicVal::make_known(32, sit->second->total_width);
                    }
                }
            } else if (auto cat = dynamic_cast<ConcatNode*>(arg)) {
                uint64_t total = 0;
                for (auto& elem : cat->elements) {
                    LogicVal el_val = eval(elem.get(), scope);
                    total += el_val.width;
                }
                return LogicVal::make_known(32, total);
            }
            LogicVal arg_val = eval(fn_call->args[0].get(), scope);
            return LogicVal::make_known(32, static_cast<uint64_t>(arg_val.width));
        }
        if (fn_call->func_name == "$fopen") {
            if (fn_call->args.empty()) return LogicVal::make_known(32, 0);
            LogicVal fn_val = eval(fn_call->args[0].get(), scope);
            std::string filename = fn_val.is_string ? fn_val.str_val : "";
            std::string mode = "w";
            if (fn_call->args.size() > 1) {
                LogicVal m_val = eval(fn_call->args[1].get(), scope);
                if (m_val.is_string) mode = m_val.str_val;
            }
            if (mode.find('w') != std::string::npos || mode.find('a') != std::string::npos) {
                std::filesystem::path p(filename);
                if (p.has_parent_path()) {
                    std::error_code ec;
                    std::filesystem::create_directories(p.parent_path(), ec);
                }
            }
            int fd = const_cast<Engine&>(engine).next_file_descriptor++;
            FILE* fp = std::fopen(filename.c_str(), mode.c_str());
            auto strm = std::make_shared<std::ofstream>();
            if (mode.find('w') != std::string::npos || mode.find('a') != std::string::npos) {
                std::ios_base::openmode om = std::ios::out;
                if (mode.find('w') != std::string::npos) om |= std::ios::trunc;
                if (mode.find('a') != std::string::npos) om |= std::ios::app;
                if (mode.find('b') != std::string::npos) om |= std::ios::binary;
                strm->open(filename, om);
            }
            const_cast<Engine&>(engine).open_files[fd] = {strm, filename, fp};
            if (strm->is_open()) {
                AsyncTraceBuffer::instance().register_fd(fd, strm);
            }
            return LogicVal::make_known(32, static_cast<uint64_t>(fd));
        }
        if (fn_call->func_name == "$fclose") {
            if (!fn_call->args.empty()) {
                LogicVal fd_val = eval(fn_call->args[0].get(), scope);
                int fd = (int)fd_val.aval;
                AsyncTraceBuffer::instance().unregister_fd(fd);
                auto it = const_cast<Engine&>(engine).open_files.find(fd);
                if (it != const_cast<Engine&>(engine).open_files.end()) {
                    if (it->second.fp) {
                        std::fclose(it->second.fp);
                        it->second.fp = nullptr;
                    }
                    if (it->second.stream) it->second.stream->close();
                    const_cast<Engine&>(engine).open_files.erase(it);
                }
            }
            return LogicVal::make_known(32, 0);
        }
        if (fn_call->func_name == "$feof") {
            if (fn_call->args.empty()) return LogicVal::make_known(32, 0);
            LogicVal fd_val = eval(fn_call->args[0].get(), scope);
            int fd = (int)fd_val.aval;
            auto it = engine.open_files.find(fd);
            if (it != engine.open_files.end() && it->second.fp) {
                int eof = std::feof(it->second.fp) ? 1 : 0;
                return LogicVal::make_known(32, (uint64_t)eof);
            }
            return LogicVal::make_known(32, 0);
        }
        if (fn_call->func_name == "$ferror") {
            if (fn_call->args.empty()) return LogicVal::make_known(32, 0);
            LogicVal fd_val = eval(fn_call->args[0].get(), scope);
            int fd = (int)fd_val.aval;
            int err = 0;
            std::string err_msg = "";
            auto it = engine.open_files.find(fd);
            if (it != engine.open_files.end() && it->second.fp) {
                err = std::ferror(it->second.fp);
                if (err != 0) {
                    char* msg = std::strerror(errno);
                    if (msg) err_msg = msg;
                }
            }
            if (fn_call->args.size() > 1) {
                if (auto id = dynamic_cast<IdentifierNode*>(fn_call->args[1].get())) {
                    LogicVal sval = LogicVal::make_string(err_msg);
                    if (context.has_active_frame()) {
                        if (LocalVar* lv = context.lookup_local(id->name)) {
                            lv->value = sval;
                        } else {
                            size_t nid = engine.get_net_id(scope, id->name);
                            if (nid != (size_t)-1) const_cast<Engine&>(engine).netlist[nid].set(sval);
                        }
                    } else {
                        size_t nid = engine.get_net_id(scope, id->name);
                        if (nid != (size_t)-1) const_cast<Engine&>(engine).netlist[nid].set(sval);
                    }
                }
            }
            return LogicVal::make_known(32, (uint64_t)err, true);
        }
        if (fn_call->func_name == "$ftell") {
            if (fn_call->args.empty()) return LogicVal::make_x(32);
            LogicVal fd_val = eval(fn_call->args[0].get(), scope);
            int fd = (int)fd_val.aval;
            auto it = engine.open_files.find(fd);
            if (it != engine.open_files.end() && it->second.fp) {
                long pos = std::ftell(it->second.fp);
                return LogicVal::make_known(32, (uint64_t)pos, true);
            }
            return LogicVal::make_known(32, (uint64_t)-1LL, true);
        }
        if (fn_call->func_name == "$fseek") {
            if (fn_call->args.size() < 3) return LogicVal::make_known(32, (uint64_t)-1LL, true);
            LogicVal fd_val = eval(fn_call->args[0].get(), scope);
            LogicVal off_val = eval(fn_call->args[1].get(), scope);
            LogicVal op_val = eval(fn_call->args[2].get(), scope);
            int fd = (int)fd_val.aval;
            long offset = (long)off_val.to_signed();
            int op_arg = (int)op_val.aval;
            int op = SEEK_SET;
            if (op_arg == 1) op = SEEK_CUR;
            else if (op_arg == 2) op = SEEK_END;
            auto it = engine.open_files.find(fd);
            if (it != engine.open_files.end() && it->second.fp) {
                int res = std::fseek(it->second.fp, offset, op);
                return LogicVal::make_known(32, (uint64_t)res, true);
            }
            return LogicVal::make_known(32, (uint64_t)-1LL, true);
        }
        if (fn_call->func_name == "$rewind") {
            if (fn_call->args.empty()) return LogicVal::make_known(32, (uint64_t)-1LL, true);
            LogicVal fd_val = eval(fn_call->args[0].get(), scope);
            int fd = (int)fd_val.aval;
            auto it = engine.open_files.find(fd);
            if (it != engine.open_files.end() && it->second.fp) {
                std::rewind(it->second.fp);
                return LogicVal::make_known(32, 0);
            }
            return LogicVal::make_known(32, (uint64_t)-1LL, true);
        }
        if (fn_call->func_name == "$ungetc") {
            if (fn_call->args.size() < 2) return LogicVal::make_known(32, (uint64_t)-1LL, true);
            LogicVal c_val = eval(fn_call->args[0].get(), scope);
            LogicVal fd_val = eval(fn_call->args[1].get(), scope);
            int ch = (int)c_val.aval;
            int fd = (int)fd_val.aval;
            auto it = engine.open_files.find(fd);
            if (it != engine.open_files.end() && it->second.fp) {
                int res = std::ungetc(ch, it->second.fp);
                int sv_res = (res == EOF) ? -1 : 0;
                return LogicVal::make_known(32, (uint64_t)sv_res, true);
            }
            return LogicVal::make_known(32, (uint64_t)-1LL, true);
        }
        if (fn_call->func_name == "$fgetc") {
            if (fn_call->args.empty()) return LogicVal::make_known(32, (uint64_t)-1LL, true);
            LogicVal fd_val = eval(fn_call->args[0].get(), scope);
            int fd = (int)fd_val.aval;
            auto it = engine.open_files.find(fd);
            if (it != engine.open_files.end() && it->second.fp) {
                int ch = std::fgetc(it->second.fp);
                if (ch == EOF) return LogicVal::make_known(32, (uint64_t)-1LL, true);
                return LogicVal::make_known(32, (uint64_t)(unsigned char)ch);
            }
            return LogicVal::make_known(32, (uint64_t)-1LL, true);
        }
        if (fn_call->func_name == "$sscanf") {
            int matched = eval_sscanf(fn_call->args, scope);
            return LogicVal::make_known(32, (uint64_t)matched, true);
        }
        if (fn_call->func_name == "$fscanf") {
            int matched = eval_fscanf(fn_call->args, scope);
            return LogicVal::make_known(32, (uint64_t)matched, true);
        }
        if (fn_call->func_name == "$value$plusargs") {
            if (fn_call->args.size() < 2) return LogicVal::make_known(32, 0);
            LogicVal user_fmt_val = eval(fn_call->args[0].get(), scope);
            std::string user_fmt = user_fmt_val.is_string ? user_fmt_val.str_val : "";
            size_t eq_pos = user_fmt.find('=');
            std::string prefix = (eq_pos != std::string::npos) ? user_fmt.substr(0, eq_pos + 1) : user_fmt;
            std::string fmt_spec = (eq_pos != std::string::npos) ? user_fmt.substr(eq_pos + 1) : "";
            for (const auto& pa : engine.plusargs) {
                std::string stripped_pa = (pa.front() == '+') ? pa.substr(1) : pa;
                if (stripped_pa.rfind(prefix, 0) == 0) {
                    std::string val_str = stripped_pa.substr(prefix.size());
                    if (fmt_spec.find('s') != std::string::npos) {
                        LogicVal sval = LogicVal::make_string(val_str);
                        writeback_lvalue(fn_call->args[1].get(), sval, scope);
                        return LogicVal::make_known(32, 1);
                    }
                    uint64_t num_val = 0;
                    if (fmt_spec.find('b') != std::string::npos) num_val = std::strtoull(val_str.c_str(), nullptr, 2);
                    else if (fmt_spec.find('h') != std::string::npos || fmt_spec.find('x') != std::string::npos) num_val = std::strtoull(val_str.c_str(), nullptr, 16);
                    else num_val = std::strtoull(val_str.c_str(), nullptr, 10);
                    LogicVal nval = LogicVal::make_known(64, num_val);
                    writeback_lvalue(fn_call->args[1].get(), nval, scope);
                    return LogicVal::make_known(32, 1);
                }
            }
            return LogicVal::make_known(32, 0);
        }
        std::string scoped_fn = scope.empty() ? fn_call->func_name : (scope + "." + fn_call->func_name);
        DpiImportNode* dpi_node = nullptr;
        if (engine.dpi_import_map.find(scoped_fn) != engine.dpi_import_map.end()) {
            dpi_node = engine.dpi_import_map.at(scoped_fn);
        } else if (engine.dpi_import_map.find(fn_call->func_name) != engine.dpi_import_map.end()) {
            dpi_node = engine.dpi_import_map.at(fn_call->func_name);
        }
        if (dpi_node) {
            return eval_dpi_call(dpi_node, fn_call->args, scope);
        }

        FunctionNode* target_fn = nullptr;
        std::string target_fn_name = "";
        if (current_bp) {
            for (const auto& kv : current_bp->active_explicit_imports) {
                if (kv.first == fn_call->func_name) {
                    std::string qname = kv.second.first + "::" + kv.second.second;
                    if (engine.function_map.count(qname)) {
                        target_fn = engine.function_map.at(qname);
                        target_fn_name = qname;
                        break;
                    }
                }
            }
            if (!target_fn) {
                for (const auto& pkg : current_bp->active_wildcard_imports) {
                    std::string qname = pkg + "::" + fn_call->func_name;
                    if (engine.function_map.count(qname)) {
                        target_fn = engine.function_map.at(qname);
                        target_fn_name = qname;
                        break;
                    }
                }
            }
        }
        if (!target_fn) {
            if (fn_call->func_name.rfind("$unit::", 0) == 0) {
                std::string uq = fn_call->func_name.substr(7);
                size_t cu_id = 0;
                if (current_this && current_this->class_def) {
                    cu_id = current_this->class_def->compilation_unit_id;
                } else if (engine.scope_cu_id.count(scope)) {
                    cu_id = engine.scope_cu_id.at(scope);
                }
                std::string cu_prefix = "$unit_" + std::to_string(cu_id);
                if (engine.function_map.count(cu_prefix + "::" + uq)) {
                    target_fn = engine.function_map.at(cu_prefix + "::" + uq);
                    target_fn_name = cu_prefix + "::" + uq;
                }
            } else if (engine.function_map.find(scoped_fn) != engine.function_map.end()) {
                target_fn = engine.function_map.at(scoped_fn);
                target_fn_name = scoped_fn;
            } else {
                size_t cu_id = 0;
                if (current_this && current_this->class_def) {
                    cu_id = current_this->class_def->compilation_unit_id;
                } else if (engine.scope_cu_id.count(scope)) {
                    cu_id = engine.scope_cu_id.at(scope);
                }
                std::string cu_prefix = "$unit_" + std::to_string(cu_id);
                if (engine.function_map.count(cu_prefix + "::" + fn_call->func_name)) {
                    target_fn = engine.function_map.at(cu_prefix + "::" + fn_call->func_name);
                    target_fn_name = cu_prefix + "::" + fn_call->func_name;
                } else if (fn_call->func_name.find('.') == std::string::npos) {
                    std::string up_s = scope;
                    while (up_s.find('.') != std::string::npos) {
                        up_s = up_s.substr(0, up_s.rfind('.'));
                        std::string up_fname = up_s + "." + fn_call->func_name;
                        if (engine.function_map.count(up_fname)) {
                            target_fn = engine.function_map.at(up_fname);
                            target_fn_name = up_fname;
                            break;
                        }
                    }
                }
                if (!target_fn && engine.function_map.find(fn_call->func_name) != engine.function_map.end()) {
                    target_fn = engine.function_map.at(fn_call->func_name);
                    target_fn_name = fn_call->func_name;
                }
            }
        }
        if (!target_fn && current_bp) {
            for (const auto& kv : current_bp->module_explicit_imports) {
                if (kv.first == fn_call->func_name) {
                    std::string qname = kv.second.first + "::" + kv.second.second;
                    if (engine.function_map.count(qname)) {
                        target_fn = engine.function_map.at(qname);
                        target_fn_name = qname;
                        break;
                    }
                }
            }
            if (!target_fn) {
                for (const auto& pkg : current_bp->module_wildcard_imports) {
                    std::string qname = pkg + "::" + fn_call->func_name;
                    if (engine.function_map.count(qname)) {
                        target_fn = engine.function_map.at(qname);
                        target_fn_name = qname;
                        break;
                    }
                }
            }
        }

        if (!target_fn && current_this && current_this->class_def) {
            FunctionNode* mfn = current_this->class_def->dispatch_function(fn_call->func_name);
            if (mfn) {
                std::vector<LogicVal> arg_vals;
                for (auto& a : fn_call->args) {
                    arg_vals.push_back(eval(a.get(), scope));
                }
                LogicVal res;
                if (eval_class_method(current_this, mfn, arg_vals, res)) {
                    return res;
                }
            }
        }

        if (target_fn) {
            const size_t num_formals = target_fn->inputs.size();
            struct ArgBinding {
                ExpressionNode* actual_expr = nullptr;
                bool is_passed = false;
            };
            std::vector<ArgBinding> bindings(num_formals);

            for (size_t i = 0; i < fn_call->args.size(); ++i) {
                bool is_named = (i < fn_call->arg_names.size() && !fn_call->arg_names[i].empty());
                if (!is_named) {
                    if (i >= num_formals) {
                        throw std::runtime_error("[CAS-DTINPCIL] Too many positional arguments in subroutine call '" + fn_call->func_name + "' per IEEE 1800-2023 section 13.5");
                    }
                    bindings[i].is_passed = true;
                    bindings[i].actual_expr = fn_call->args[i].get();
                } else {
                    const std::string& port_name = fn_call->arg_names[i];
                    int formal_idx = -1;
                    for (size_t k = 0; k < num_formals; ++k) {
                        if (target_fn->inputs[k].name == port_name) {
                            formal_idx = (int)k;
                            break;
                        }
                    }
                    if (formal_idx == -1) {
                        throw std::runtime_error("[CAS-DTINPCIL] Unrecognized formal argument name '" + port_name + "' in function call '" + fn_call->func_name + "' per IEEE 1800-2023 section 13.5.1");
                    }
                    if (bindings[formal_idx].is_passed) {
                        throw std::runtime_error("[CAS-DTINPCIL] Duplicate binding for formal argument '" + port_name + "' in function call '" + fn_call->func_name + "' per IEEE 1800-2023 section 13.5.1");
                    }
                    bindings[formal_idx].is_passed = true;
                    bindings[formal_idx].actual_expr = fn_call->args[i].get();
                }
            }

            std::vector<LogicVal> evaluated_args(num_formals);
            std::vector<ExpressionNode*> caller_nodes(num_formals, nullptr);
            for (size_t j = 0; j < num_formals; ++j) {
                const auto& in_p = target_fn->inputs[j];
                ExpressionNode* val_expr = nullptr;
                if (bindings[j].is_passed) {
                    if (bindings[j].actual_expr != nullptr) {
                        val_expr = bindings[j].actual_expr;
                    } else {
                        // Empty slot
                        if (in_p.default_value) {
                            val_expr = in_p.default_value.get();
                        } else {
                            throw std::runtime_error("[CAS-DTINPCIL] Missing mandatory subroutine argument '" + in_p.name + "' without default value in function call '" + fn_call->func_name + "' per IEEE 1800-2023 section 13.5.3");
                        }
                    }
                } else {
                    // Omitted in call
                    if (in_p.default_value) {
                        val_expr = in_p.default_value.get();
                    } else {
                        throw std::runtime_error("[CAS-DTINPCIL] Missing mandatory subroutine argument '" + in_p.name + "' without default value in function call '" + fn_call->func_name + "' per IEEE 1800-2023 section 13.5.3");
                    }
                }

                caller_nodes[j] = val_expr;
                if (val_expr) {
                    evaluated_args[j] = eval(val_expr, scope);
                } else {
                    evaluated_args[j] = LogicVal::make_x(32);
                }
            }

            LogicVal ret(32, 0, 0);
            if (!target_fn_name.empty()) {
                if (eval_function(target_fn_name, evaluated_args, ret, caller_nodes)) {
                    return ret;
                }
            }
            if (eval_function(scoped_fn, evaluated_args, ret, caller_nodes)) {
                return ret;
            }
            if (eval_function(fn_call->func_name, evaluated_args, ret, caller_nodes)) {
                return ret;
            }
            return LogicVal::make_x(32);
        }

        std::vector<LogicVal> evaluated_args;
        std::vector<ExpressionNode*> caller_nodes;
        for (const auto& a : fn_call->args) {
            evaluated_args.push_back(a ? eval(a.get(), scope) : LogicVal::make_x(32));
            caller_nodes.push_back(a.get());
        }

        LogicVal ret(32, 0, 0);

        if (eval_function(scoped_fn, evaluated_args, ret, caller_nodes)) {
            return ret;
        }
        if (eval_function(fn_call->func_name, evaluated_args, ret, caller_nodes)) {
            return ret;
        }
        if (current_bp) {
            for (const auto& kv : current_bp->active_explicit_imports) {
                if (kv.first == fn_call->func_name) {
                    if (eval_function(kv.second.first + "::" + kv.second.second, evaluated_args, ret, caller_nodes)) {
                        return ret;
                    }
                }
            }
            for (const auto& pkg : current_bp->active_wildcard_imports) {
                if (eval_function(pkg + "::" + fn_call->func_name, evaluated_args, ret, caller_nodes)) {
                    return ret;
                }
            }
        }
        return LogicVal::make_x(32);
    }

    handled = false;
    return LogicVal::make_x(1);
}
