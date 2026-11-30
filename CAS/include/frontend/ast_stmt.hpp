#pragma once
#include "ast_base.hpp"
#include "ast_expr.hpp"
#include "../common/types.hpp"
#include <string>
#include <vector>
#include <memory>
#include <cstdint>

struct EventControlStatementNode : public StatementNode {
    EdgeType edge = EdgeType::LEVEL;
    std::string signal_name;
    std::vector<std::unique_ptr<ExpressionNode>> index_exprs;
    std::vector<std::pair<EdgeType, std::string>> events;

    EventControlStatementNode(EdgeType e, std::string sig)
        : edge(e), signal_name(std::move(sig)) {}

    std::unique_ptr<StatementNode> clone() const override {
        auto node = std::make_unique<EventControlStatementNode>(edge, signal_name);
        for (const auto& idx : index_exprs) {
            if (idx) node->index_exprs.push_back(idx->clone());
        }
        node->events = events;
        return node;
    }
};

struct ForeverStatementNode : public StatementNode {
    std::vector<std::unique_ptr<StatementNode>> body;

    explicit ForeverStatementNode(std::vector<std::unique_ptr<StatementNode>> b)
        : body(std::move(b)) {}

    std::unique_ptr<StatementNode> clone() const override {
        std::vector<std::unique_ptr<StatementNode>> b;
        for (const auto& s : body) b.push_back(s ? s->clone() : nullptr);
        return std::make_unique<ForeverStatementNode>(std::move(b));
    }
};

struct BlockStatementNode : public StatementNode {
    std::string name;
    std::vector<std::unique_ptr<StatementNode>> statements;

    BlockStatementNode() = default;
    explicit BlockStatementNode(std::vector<std::unique_ptr<StatementNode>> stmts, std::string n = "")
        : name(std::move(n)), statements(std::move(stmts)) {}

    std::unique_ptr<StatementNode> clone() const override {
        std::vector<std::unique_ptr<StatementNode>> stmts;
        for (const auto& s : statements) stmts.push_back(s ? s->clone() : nullptr);
        return std::make_unique<BlockStatementNode>(std::move(stmts), name);
    }
};

struct ImportStatementNode : public StatementNode {
    std::vector<std::pair<std::string, std::string>> imports; // {pkg_name, item_name ("*" for wildcard)}

    ImportStatementNode() = default;
    explicit ImportStatementNode(std::vector<std::pair<std::string, std::string>> imps)
        : imports(std::move(imps)) {}

    std::unique_ptr<StatementNode> clone() const override {
        return std::make_unique<ImportStatementNode>(imports);
    }
};

struct AstDimension {
    std::unique_ptr<ExpressionNode> left_expr;
    std::unique_ptr<ExpressionNode> right_expr;
    bool is_single = false;

    AstDimension() = default;
    AstDimension(AstDimension&&) = default;
    AstDimension& operator=(AstDimension&&) = default;
    AstDimension(const AstDimension& other) {
        if (other.left_expr) left_expr = other.left_expr->clone();
        if (other.right_expr) right_expr = other.right_expr->clone();
        is_single = other.is_single;
    }
    AstDimension& operator=(const AstDimension& other) {
        if (this != &other) {
            left_expr = other.left_expr ? other.left_expr->clone() : nullptr;
            right_expr = other.right_expr ? other.right_expr->clone() : nullptr;
            is_single = other.is_single;
        }
        return *this;
    }

    AstDimension clone() const {
        return AstDimension(*this);
    }
};

struct VarDeclStatementNode : public StatementNode {
    std::string var_name;
    uint32_t width = 32;
    bool is_signed = false;
    std::string type_name = "";
    bool is_queue = false;
    bool is_dynamic_array = false;
    bool is_associative_array = false;
    std::string assoc_key_type = "";
    uint32_t assoc_key_width = 32;
    bool is_class_handle = false;
    std::string class_type_name = "";
    bool is_covergroup_handle = false;
    std::string covergroup_type_name = "";
    bool is_chandle = false;
    bool is_semaphore = false;
    bool is_mailbox = false;
    bool is_virtual_interface = false;
    std::string interface_name = "";
    std::string modport_name = "";
    bool is_unpacked_array = false;
    uint32_t elem_width = 8;
    uint32_t array_size = 1;
    int64_t arr_start_idx = 0;
    int64_t arr_end_idx = 0;
    std::unique_ptr<ExpressionNode> init_expr = nullptr;
    std::vector<AstDimension> packed_dimensions;
    std::vector<AstDimension> unpacked_dimensions;
    bool is_static = false;

    VarDeclStatementNode(std::string n, uint32_t w = 32, bool s = false, std::string t = "", bool q = false, bool dyn = false, bool assoc = false, std::string key_t = "", uint32_t key_w = 32)
        : var_name(std::move(n)), width(w), is_signed(s), type_name(std::move(t)), is_queue(q), is_dynamic_array(dyn), is_associative_array(assoc), assoc_key_type(std::move(key_t)), assoc_key_width(key_w) {}

    std::unique_ptr<StatementNode> clone() const override {
        auto node = std::make_unique<VarDeclStatementNode>(var_name, width, is_signed, type_name, is_queue, is_dynamic_array, is_associative_array, assoc_key_type, assoc_key_width);
        node->is_static = is_static;
        node->is_class_handle = is_class_handle;
        node->class_type_name = class_type_name;
        node->is_covergroup_handle = is_covergroup_handle;
        node->covergroup_type_name = covergroup_type_name;
        node->is_chandle = is_chandle;
        node->is_semaphore = is_semaphore;
        node->is_mailbox = is_mailbox;
        node->is_virtual_interface = is_virtual_interface;
        node->interface_name = interface_name;
        node->modport_name = modport_name;
        node->is_unpacked_array = is_unpacked_array;
        node->elem_width = elem_width;
        node->array_size = array_size;
        node->arr_start_idx = arr_start_idx;
        node->arr_end_idx = arr_end_idx;
        node->init_expr = init_expr ? init_expr->clone() : nullptr;
        node->packed_dimensions = packed_dimensions;
        node->unpacked_dimensions = unpacked_dimensions;
        return node;
    }
};

struct BlockingAssignNode : public StatementNode {
    std::string op = "=";
    std::vector<std::string> lhs_targets;
    std::vector<std::unique_ptr<ExpressionNode>> lhs_target_exprs;
    std::unique_ptr<ExpressionNode> rhs;
    std::unique_ptr<ExpressionNode> bit_idx = nullptr;
    std::unique_ptr<ExpressionNode> bit_lsb = nullptr;
    bool is_plus_colon = false;
    bool is_minus_colon = false;
    std::unique_ptr<ExpressionNode> bit_idx2 = nullptr;
    std::unique_ptr<ExpressionNode> bit_lsb2 = nullptr;
    bool is_plus_colon2 = false;
    bool is_minus_colon2 = false;
    std::vector<std::unique_ptr<ExpressionNode>> extra_indices;
    std::unique_ptr<StreamingConcatNode> stream_lhs = nullptr;
    uint64_t intra_delay = 0;
    bool has_intra_event = false;
    EdgeType intra_edge = EdgeType::LEVEL;
    std::string intra_signal = std::string();
    mutable uint32_t cached_net_id = UINT32_MAX;
    mutable bool is_bound = false;

    void set_intra_event(EdgeType edge, std::string sig) {
        has_intra_event = true;
        intra_edge = edge;
        intra_signal = std::move(sig);
    }

    explicit BlockingAssignNode(std::string t, std::unique_ptr<ExpressionNode> r, std::unique_ptr<ExpressionNode> idx = nullptr, uint64_t delay = 0)
        : rhs(std::move(r)), bit_idx(std::move(idx)), intra_delay(delay) { lhs_targets.push_back(std::move(t)); }

    explicit BlockingAssignNode(std::vector<std::string> targets, std::unique_ptr<ExpressionNode> r, uint64_t delay = 0)
        : lhs_targets(std::move(targets)), rhs(std::move(r)), intra_delay(delay) {}

    std::unique_ptr<StatementNode> clone() const override {
        auto node = std::make_unique<BlockingAssignNode>(lhs_targets, rhs ? rhs->clone() : nullptr, intra_delay);
        node->op = op;
        for (const auto& te : lhs_target_exprs) {
            node->lhs_target_exprs.push_back(te ? te->clone() : nullptr);
        }
        node->bit_idx = bit_idx ? bit_idx->clone() : nullptr;
        node->bit_lsb = bit_lsb ? bit_lsb->clone() : nullptr;
        node->is_plus_colon = is_plus_colon;
        node->is_minus_colon = is_minus_colon;
        node->bit_idx2 = bit_idx2 ? bit_idx2->clone() : nullptr;
        node->bit_lsb2 = bit_lsb2 ? bit_lsb2->clone() : nullptr;
        node->is_plus_colon2 = is_plus_colon2;
        node->is_minus_colon2 = is_minus_colon2;
        for (const auto& e : extra_indices) {
            node->extra_indices.push_back(e ? e->clone() : nullptr);
        }
        node->stream_lhs = stream_lhs ? std::unique_ptr<StreamingConcatNode>(static_cast<StreamingConcatNode*>(stream_lhs->clone().release())) : nullptr;
        node->has_intra_event = has_intra_event;
        node->intra_edge = intra_edge;
        node->intra_signal = intra_signal;
        node->cached_net_id = cached_net_id;
        node->is_bound = is_bound;
        return node;
    }
};

struct NonBlockingAssignNode : public StatementNode {
    std::string target;
    std::vector<std::string> lhs_targets;
    std::vector<std::unique_ptr<ExpressionNode>> lhs_target_exprs;
    std::unique_ptr<ExpressionNode> rhs;
    std::unique_ptr<ExpressionNode> bit_idx = nullptr;
    std::unique_ptr<ExpressionNode> bit_lsb = nullptr;
    bool is_plus_colon = false;
    bool is_minus_colon = false;
    std::unique_ptr<ExpressionNode> bit_idx2 = nullptr;
    std::unique_ptr<ExpressionNode> bit_lsb2 = nullptr;
    bool is_plus_colon2 = false;
    bool is_minus_colon2 = false;
    std::vector<std::unique_ptr<ExpressionNode>> extra_indices;
    std::unique_ptr<StreamingConcatNode> stream_lhs = nullptr;
    uint64_t intra_delay = 0;
    bool has_intra_event = false;
    EdgeType intra_edge = EdgeType::LEVEL;
    std::string intra_signal = std::string();
    mutable uint32_t cached_net_id = UINT32_MAX;
    mutable bool is_bound = false;

    void set_intra_event(EdgeType edge, std::string sig) {
        has_intra_event = true;
        intra_edge = edge;
        intra_signal = std::move(sig);
    }

    NonBlockingAssignNode(std::string t, std::unique_ptr<ExpressionNode> r, uint64_t delay = 0)
        : target(std::move(t)), rhs(std::move(r)), intra_delay(delay) {}

    NonBlockingAssignNode(std::vector<std::string> targets, std::unique_ptr<ExpressionNode> r, uint64_t delay = 0)
        : target(targets.empty() ? "" : targets[0]), lhs_targets(std::move(targets)), rhs(std::move(r)), intra_delay(delay) {}

    std::unique_ptr<StatementNode> clone() const override {
        auto node = std::make_unique<NonBlockingAssignNode>(target, rhs ? rhs->clone() : nullptr, intra_delay);
        node->lhs_targets = lhs_targets;
        for (const auto& te : lhs_target_exprs) {
            node->lhs_target_exprs.push_back(te ? te->clone() : nullptr);
        }
        node->bit_idx = bit_idx ? bit_idx->clone() : nullptr;
        node->bit_lsb = bit_lsb ? bit_lsb->clone() : nullptr;
        node->is_plus_colon = is_plus_colon;
        node->is_minus_colon = is_minus_colon;
        node->bit_idx2 = bit_idx2 ? bit_idx2->clone() : nullptr;
        node->bit_lsb2 = bit_lsb2 ? bit_lsb2->clone() : nullptr;
        node->is_plus_colon2 = is_plus_colon2;
        node->is_minus_colon2 = is_minus_colon2;
        for (const auto& e : extra_indices) {
            node->extra_indices.push_back(e ? e->clone() : nullptr);
        }
        node->stream_lhs = stream_lhs ? std::unique_ptr<StreamingConcatNode>(static_cast<StreamingConcatNode*>(stream_lhs->clone().release())) : nullptr;
        node->has_intra_event = has_intra_event;
        node->intra_edge = intra_edge;
        node->intra_signal = intra_signal;
        node->cached_net_id = cached_net_id;
        node->is_bound = is_bound;
        return node;
    }
};

struct MemAssignNode : public StatementNode {
    std::string mem_name;
    std::unique_ptr<ExpressionNode> addr_expr;
    std::unique_ptr<ExpressionNode> rhs;
    bool is_non_blocking = false;
    uint64_t intra_delay = 0;
    bool has_intra_event = false;
    EdgeType intra_edge = EdgeType::LEVEL;
    std::string intra_signal = std::string();
    std::string member_name;
    std::unique_ptr<ExpressionNode> member_msb_expr = nullptr;
    std::unique_ptr<ExpressionNode> member_lsb_expr = nullptr;
    bool has_member_select = false;
    bool is_part_select = false;
    bool is_indexed_part_select = false;
    bool is_plus_colon = true;

    void set_intra_event(EdgeType edge, std::string sig) {
        has_intra_event = true;
        intra_edge = edge;
        intra_signal = std::move(sig);
    }

    MemAssignNode(std::string name, std::unique_ptr<ExpressionNode> addr,
                  std::unique_ptr<ExpressionNode> r, bool nba = false, uint64_t delay = 0)
        : mem_name(std::move(name)), addr_expr(std::move(addr)),
          rhs(std::move(r)), is_non_blocking(nba), intra_delay(delay) {}

    std::unique_ptr<StatementNode> clone() const override {
        auto node = std::make_unique<MemAssignNode>(mem_name, addr_expr ? addr_expr->clone() : nullptr,
                                                    rhs ? rhs->clone() : nullptr, is_non_blocking, intra_delay);
        node->has_intra_event = has_intra_event;
        node->intra_edge = intra_edge;
        node->intra_signal = intra_signal;
        node->member_name = member_name;
        node->has_member_select = has_member_select;
        node->is_part_select = is_part_select;
        node->is_indexed_part_select = is_indexed_part_select;
        node->is_plus_colon = is_plus_colon;
        if (member_msb_expr) node->member_msb_expr = member_msb_expr->clone();
        if (member_lsb_expr) node->member_lsb_expr = member_lsb_expr->clone();
        return node;
    }
};

struct ProceduralAssignNode : public StatementNode {
    std::string target;
    std::unique_ptr<ExpressionNode> rhs;

    ProceduralAssignNode(std::string t, std::unique_ptr<ExpressionNode> r)
        : target(std::move(t)), rhs(std::move(r)) {}

    std::unique_ptr<StatementNode> clone() const override {
        return std::make_unique<ProceduralAssignNode>(target, rhs ? rhs->clone() : nullptr);
    }
};

struct ProceduralDeassignNode : public StatementNode {
    std::string target;

    explicit ProceduralDeassignNode(std::string t)
        : target(std::move(t)) {}

    std::unique_ptr<StatementNode> clone() const override {
        return std::make_unique<ProceduralDeassignNode>(target);
    }
};

enum class DecisionModifier {
    NONE,
    UNIQUE,
    UNIQUE0,
    PRIORITY
};

struct IfStatementNode : public StatementNode {
    std::unique_ptr<ExpressionNode> condition;
    std::vector<std::unique_ptr<StatementNode>> then_branch;
    std::vector<std::unique_ptr<StatementNode>> else_branch;
    DecisionModifier modifier = DecisionModifier::NONE;
    std::string src_file = "";
    size_t src_line = 0;

    explicit IfStatementNode(std::unique_ptr<ExpressionNode> cond)
        : condition(std::move(cond)) {}

    std::unique_ptr<StatementNode> clone() const override {
        auto node = std::make_unique<IfStatementNode>(condition ? condition->clone() : nullptr);
        for (const auto& s : then_branch) node->then_branch.push_back(s ? s->clone() : nullptr);
        for (const auto& s : else_branch) node->else_branch.push_back(s ? s->clone() : nullptr);
        node->modifier = modifier;
        node->src_file = src_file;
        node->src_line = src_line;
        return node;
    }
};

struct ForStatementNode : public StatementNode {
    std::unique_ptr<StatementNode> init_stmt;
    std::unique_ptr<ExpressionNode> condition;
    std::unique_ptr<StatementNode> step_stmt;
    std::vector<std::unique_ptr<StatementNode>> body;

    ForStatementNode(std::unique_ptr<StatementNode> init,
                     std::unique_ptr<ExpressionNode> cond,
                     std::unique_ptr<StatementNode> step,
                     std::vector<std::unique_ptr<StatementNode>> b)
        : init_stmt(std::move(init)), condition(std::move(cond)),
          step_stmt(std::move(step)), body(std::move(b)) {}

    std::unique_ptr<StatementNode> clone() const override {
        std::vector<std::unique_ptr<StatementNode>> b;
        for (const auto& s : body) b.push_back(s ? s->clone() : nullptr);
        return std::make_unique<ForStatementNode>(init_stmt ? init_stmt->clone() : nullptr,
                                                 condition ? condition->clone() : nullptr,
                                                 step_stmt ? step_stmt->clone() : nullptr,
                                                 std::move(b));
    }
};

struct ForeachStatementNode : public StatementNode {
    std::string array_name;
    std::string loop_var;
    std::vector<std::string> loop_vars;
    std::vector<std::unique_ptr<StatementNode>> body;

    ForeachStatementNode(std::string arr, std::string lvar, std::vector<std::unique_ptr<StatementNode>> b)
        : array_name(std::move(arr)), loop_var(lvar), loop_vars{std::move(lvar)}, body(std::move(b)) {}

    ForeachStatementNode(std::string arr, std::vector<std::string> lvars, std::vector<std::unique_ptr<StatementNode>> b)
        : array_name(std::move(arr)), loop_var(lvars.empty() ? "" : lvars[0]), loop_vars(std::move(lvars)), body(std::move(b)) {}

    std::unique_ptr<StatementNode> clone() const override {
        std::vector<std::unique_ptr<StatementNode>> b;
        for (const auto& s : body) b.push_back(s ? s->clone() : nullptr);
        return std::make_unique<ForeachStatementNode>(array_name, loop_vars, std::move(b));
    }
};

struct WhileStatementNode : public StatementNode {
    std::unique_ptr<ExpressionNode> condition;
    std::vector<std::unique_ptr<StatementNode>> body;

    WhileStatementNode(std::unique_ptr<ExpressionNode> cond,
                       std::vector<std::unique_ptr<StatementNode>> b)
        : condition(std::move(cond)), body(std::move(b)) {}

    std::unique_ptr<StatementNode> clone() const override {
        std::vector<std::unique_ptr<StatementNode>> b;
        for (const auto& s : body) b.push_back(s ? s->clone() : nullptr);
        return std::make_unique<WhileStatementNode>(condition ? condition->clone() : nullptr, std::move(b));
    }
};

struct DoWhileStatementNode : public StatementNode {
    std::unique_ptr<ExpressionNode> condition;
    std::vector<std::unique_ptr<StatementNode>> body;

    DoWhileStatementNode(std::unique_ptr<ExpressionNode> cond,
                         std::vector<std::unique_ptr<StatementNode>> b)
        : condition(std::move(cond)), body(std::move(b)) {}

    std::unique_ptr<StatementNode> clone() const override {
        std::vector<std::unique_ptr<StatementNode>> b;
        for (const auto& s : body) b.push_back(s ? s->clone() : nullptr);
        return std::make_unique<DoWhileStatementNode>(condition ? condition->clone() : nullptr, std::move(b));
    }
};

struct RepeatStatementNode : public StatementNode {
    std::unique_ptr<ExpressionNode> count_expr;
    std::vector<std::unique_ptr<StatementNode>> body;

    RepeatStatementNode(std::unique_ptr<ExpressionNode> count,
                        std::vector<std::unique_ptr<StatementNode>> b)
        : count_expr(std::move(count)), body(std::move(b)) {}

    std::unique_ptr<StatementNode> clone() const override {
        std::vector<std::unique_ptr<StatementNode>> b;
        for (const auto& s : body) b.push_back(s ? s->clone() : nullptr);
        return std::make_unique<RepeatStatementNode>(count_expr ? count_expr->clone() : nullptr, std::move(b));
    }
};

enum class CaseType {
    CASE,
    CASEZ,
    CASEX,
    CASE_INSIDE,
    CASE_MATCHES
};

struct CaseItem {
    std::unique_ptr<ExpressionNode> match_expr;
    std::vector<std::unique_ptr<ExpressionNode>> match_exprs;
    std::vector<std::pair<std::unique_ptr<ExpressionNode>, std::unique_ptr<ExpressionNode>>> range_exprs;
    std::vector<std::unique_ptr<StatementNode>> statements;
    bool is_default = false;
};

struct CaseStatementNode : public StatementNode {
    CaseType case_type = CaseType::CASE;
    std::unique_ptr<ExpressionNode> selector;
    std::vector<CaseItem> items;
    DecisionModifier modifier = DecisionModifier::NONE;
    std::string src_file = "";
    size_t src_line = 0;

    explicit CaseStatementNode(std::unique_ptr<ExpressionNode> sel, CaseType ct = CaseType::CASE)
        : case_type(ct), selector(std::move(sel)) {}

    std::unique_ptr<StatementNode> clone() const override {
        auto node = std::make_unique<CaseStatementNode>(selector ? selector->clone() : nullptr, case_type);
        for (const auto& item : items) {
            CaseItem ci;
            ci.is_default = item.is_default;
            ci.match_expr = item.match_expr ? item.match_expr->clone() : nullptr;
            for (const auto& me : item.match_exprs) ci.match_exprs.push_back(me ? me->clone() : nullptr);
            for (const auto& r : item.range_exprs) ci.range_exprs.push_back({r.first ? r.first->clone() : nullptr, r.second ? r.second->clone() : nullptr});
            for (const auto& st : item.statements) ci.statements.push_back(st ? st->clone() : nullptr);
            node->items.push_back(std::move(ci));
        }
        node->modifier = modifier;
        node->src_file = src_file;
        node->src_line = src_line;
        return node;
    }
};

struct RandCaseItem {
    std::unique_ptr<ExpressionNode> weight;
    std::unique_ptr<StatementNode> stmt;
};

struct RandCaseStatementNode : public StatementNode {
    std::vector<RandCaseItem> items;
    std::string src_file = "";
    size_t src_line = 0;

    RandCaseStatementNode() = default;
    explicit RandCaseStatementNode(std::vector<RandCaseItem> itms) : items(std::move(itms)) {}

    std::unique_ptr<StatementNode> clone() const override {
        auto node = std::make_unique<RandCaseStatementNode>();
        for (const auto& item : items) {
            RandCaseItem ci;
            ci.weight = item.weight ? item.weight->clone() : nullptr;
            ci.stmt = item.stmt ? item.stmt->clone() : nullptr;
            node->items.push_back(std::move(ci));
        }
        node->src_file = src_file;
        node->src_line = src_line;
        return node;
    }
};

struct RandSeqProdItem {
    bool is_action_block = false;
    std::string prod_name = "";
    std::vector<std::unique_ptr<ExpressionNode>> args;
    std::vector<std::unique_ptr<StatementNode>> action_stmts;

    RandSeqProdItem clone() const {
        RandSeqProdItem item;
        item.is_action_block = is_action_block;
        item.prod_name = prod_name;
        for (const auto& a : args) item.args.push_back(a ? a->clone() : nullptr);
        for (const auto& s : action_stmts) item.action_stmts.push_back(s ? s->clone() : nullptr);
        return item;
    }
};

struct RandSeqBranch {
    std::vector<RandSeqProdItem> items;
    std::unique_ptr<ExpressionNode> weight = nullptr;
    bool is_rand_join = false;
    std::unique_ptr<ExpressionNode> rand_join_prob = nullptr;

    RandSeqBranch clone() const {
        RandSeqBranch b;
        b.is_rand_join = is_rand_join;
        b.rand_join_prob = rand_join_prob ? rand_join_prob->clone() : nullptr;
        b.weight = weight ? weight->clone() : nullptr;
        for (const auto& it : items) b.items.push_back(it.clone());
        return b;
    }
};

struct RandSeqCaseItem {
    std::vector<std::unique_ptr<ExpressionNode>> exprs;
    bool is_default = false;
    std::vector<RandSeqProdItem> items;

    RandSeqCaseItem clone() const {
        RandSeqCaseItem c;
        c.is_default = is_default;
        for (const auto& e : exprs) c.exprs.push_back(e ? e->clone() : nullptr);
        for (const auto& it : items) c.items.push_back(it.clone());
        return c;
    }
};

enum class RandSeqRuleKind {
    NORMAL,
    IF_ELSE,
    CASE,
    REPEAT
};

struct RandSeqRule {
    std::string return_type = "";
    std::string name = "";
    std::vector<std::pair<std::string, std::string>> formals; // type, name
    RandSeqRuleKind kind = RandSeqRuleKind::NORMAL;

    std::vector<RandSeqBranch> branches;
    std::unique_ptr<ExpressionNode> if_cond = nullptr;
    std::vector<RandSeqProdItem> then_items;
    std::vector<RandSeqProdItem> else_items;
    std::unique_ptr<ExpressionNode> case_expr = nullptr;
    std::vector<RandSeqCaseItem> case_items;
    std::unique_ptr<ExpressionNode> repeat_count = nullptr;
    std::vector<RandSeqProdItem> repeat_items;

    RandSeqRule clone() const {
        RandSeqRule r;
        r.return_type = return_type;
        r.name = name;
        r.formals = formals;
        r.kind = kind;
        for (const auto& b : branches) r.branches.push_back(b.clone());
        r.if_cond = if_cond ? if_cond->clone() : nullptr;
        for (const auto& it : then_items) r.then_items.push_back(it.clone());
        for (const auto& it : else_items) r.else_items.push_back(it.clone());
        r.case_expr = case_expr ? case_expr->clone() : nullptr;
        for (const auto& ci : case_items) r.case_items.push_back(ci.clone());
        r.repeat_count = repeat_count ? repeat_count->clone() : nullptr;
        for (const auto& it : repeat_items) r.repeat_items.push_back(it.clone());
        return r;
    }
};

struct RandSequenceStatementNode : public StatementNode {
    std::string top_production = "";
    std::vector<RandSeqRule> rules;
    std::string src_file = "";
    size_t src_line = 0;

    RandSequenceStatementNode() = default;

    std::unique_ptr<StatementNode> clone() const override {
        auto node = std::make_unique<RandSequenceStatementNode>();
        node->top_production = top_production;
        for (const auto& r : rules) {
            node->rules.push_back(r.clone());
        }
        node->src_file = src_file;
        node->src_line = src_line;
        return node;
    }
};

enum class JoinType {
    JOIN,
    JOIN_ANY,
    JOIN_NONE
};

struct ForkStatementNode : public StatementNode {
    JoinType join_type = JoinType::JOIN;
    std::vector<std::unique_ptr<StatementNode>> branches;
    std::string block_name;

    explicit ForkStatementNode(JoinType jt, std::vector<std::unique_ptr<StatementNode>> b, std::string name = "")
        : join_type(jt), branches(std::move(b)), block_name(std::move(name)) {}

    std::unique_ptr<StatementNode> clone() const override {
        std::vector<std::unique_ptr<StatementNode>> br;
        for (const auto& s : branches) br.push_back(s ? s->clone() : nullptr);
        return std::make_unique<ForkStatementNode>(join_type, std::move(br), block_name);
    }
};

struct DisableForkStatementNode : public StatementNode {
    DisableForkStatementNode() = default;

    std::unique_ptr<StatementNode> clone() const override {
        return std::make_unique<DisableForkStatementNode>();
    }
};

struct DisableStatementNode : public StatementNode {
    std::string target;
    explicit DisableStatementNode(std::string t) : target(std::move(t)) {}

    std::unique_ptr<StatementNode> clone() const override {
        return std::make_unique<DisableStatementNode>(target);
    }
};

struct WaitForkStatementNode : public StatementNode {
    WaitForkStatementNode() = default;

    std::unique_ptr<StatementNode> clone() const override {
        return std::make_unique<WaitForkStatementNode>();
    }
};

struct EventTriggerStatementNode : public StatementNode {
    std::string event_name;
    std::vector<std::unique_ptr<ExpressionNode>> index_exprs;
    bool is_nonblocking = false;

    EventTriggerStatementNode(std::string name, bool nb = false)
        : event_name(std::move(name)), is_nonblocking(nb) {}

    std::unique_ptr<StatementNode> clone() const override {
        auto node = std::make_unique<EventTriggerStatementNode>(event_name, is_nonblocking);
        for (const auto& idx : index_exprs) {
            if (idx) node->index_exprs.push_back(idx->clone());
        }
        return node;
    }
};

struct WaitEventTriggeredStatementNode : public StatementNode {
    std::string event_name;
    explicit WaitEventTriggeredStatementNode(std::string name)
        : event_name(std::move(name)) {}

    std::unique_ptr<StatementNode> clone() const override {
        return std::make_unique<WaitEventTriggeredStatementNode>(event_name);
    }
};

struct WaitConditionStatementNode : public StatementNode {
    std::unique_ptr<ExpressionNode> condition;
    std::unique_ptr<StatementNode> body;

    explicit WaitConditionStatementNode(std::unique_ptr<ExpressionNode> cond, std::unique_ptr<StatementNode> b = nullptr)
        : condition(std::move(cond)), body(std::move(b)) {}

    std::unique_ptr<StatementNode> clone() const override {
        return std::make_unique<WaitConditionStatementNode>(
            condition ? condition->clone() : nullptr,
            body ? body->clone() : nullptr);
    }
};

struct TaskCallNode : public StatementNode {
    std::string task_name;
    std::vector<std::unique_ptr<ExpressionNode>> args;
    std::string class_type_name = "";
    std::vector<std::string> arg_names = {};
    std::unique_ptr<ExpressionNode> with_expr = nullptr;

    explicit TaskCallNode(std::string name, std::vector<std::unique_ptr<ExpressionNode>> a = {}, std::string cls_type = "", std::vector<std::string> anames = {}, std::unique_ptr<ExpressionNode> w = nullptr)
        : task_name(std::move(name)), args(std::move(a)), class_type_name(std::move(cls_type)), arg_names(std::move(anames)), with_expr(std::move(w)) {}

    std::unique_ptr<StatementNode> clone() const override {
        std::vector<std::unique_ptr<ExpressionNode>> a;
        for (const auto& arg : args) a.push_back(arg ? arg->clone() : nullptr);
        return std::make_unique<TaskCallNode>(task_name, std::move(a), class_type_name, arg_names, with_expr ? with_expr->clone() : nullptr);
    }
};

struct DelayStatementNode : public StatementNode {
    uint64_t delay;
    std::unique_ptr<ExpressionNode> delay_expr = nullptr;
    bool is_time_literal = false;
    double time_fs = 0.0;
    double raw_delay = -1.0;

    explicit DelayStatementNode(uint64_t d, std::unique_ptr<ExpressionNode> expr = nullptr)
        : delay(d), delay_expr(std::move(expr)) {}

    std::unique_ptr<StatementNode> clone() const override {
        auto c = std::make_unique<DelayStatementNode>(delay, delay_expr ? delay_expr->clone() : nullptr);
        c->is_time_literal = is_time_literal;
        c->time_fs = time_fs;
        c->raw_delay = raw_delay;
        return c;
    }
};

struct DisplayStatementNode : public StatementNode {
    std::string format_string;
    std::vector<std::unique_ptr<ExpressionNode>> arg_exprs;
    bool is_monitor = false;
    bool has_leading_time = false;
    std::string src_file = "";
    size_t src_line = 0;
    char default_radix = 'd';
    bool is_on_off_control = false;
    bool monitor_enable = true;
    bool is_write = false;

    explicit DisplayStatementNode(std::string fmt, std::vector<std::unique_ptr<ExpressionNode>> a,
                                  bool mon = false, bool lead_time = false,
                                  std::string file = "", size_t line = 0,
                                  char radix = 'd', bool on_off = false, bool mon_en = true, bool write_mode = false)
        : format_string(std::move(fmt)), arg_exprs(std::move(a)), is_monitor(mon),
          has_leading_time(lead_time), src_file(std::move(file)), src_line(line),
          default_radix(radix), is_on_off_control(on_off), monitor_enable(mon_en), is_write(write_mode) {}

    std::unique_ptr<StatementNode> clone() const override {
        std::vector<std::unique_ptr<ExpressionNode>> a;
        for (const auto& arg : arg_exprs) a.push_back(arg ? arg->clone() : nullptr);
        return std::make_unique<DisplayStatementNode>(format_string, std::move(a), is_monitor, has_leading_time, src_file, src_line, default_radix, is_on_off_control, monitor_enable, is_write);
    }
};

enum class SeverityLevel { FATAL, ERROR, WARNING, INFO };

struct SeverityTaskStatementNode : public StatementNode {
    SeverityLevel level;
    std::unique_ptr<ExpressionNode> finish_number;
    std::string format_string;
    std::vector<std::unique_ptr<ExpressionNode>> arg_exprs;
    std::string src_file = "";
    size_t src_line = 0;

    explicit SeverityTaskStatementNode(SeverityLevel lvl,
                                       std::unique_ptr<ExpressionNode> finish_num,
                                       std::string fmt,
                                       std::vector<std::unique_ptr<ExpressionNode>> args,
                                       std::string file = "",
                                       size_t line = 0)
        : level(lvl), finish_number(std::move(finish_num)), format_string(std::move(fmt)),
          arg_exprs(std::move(args)), src_file(std::move(file)), src_line(line) {}

    std::unique_ptr<StatementNode> clone() const override {
        std::vector<std::unique_ptr<ExpressionNode>> a;
        for (const auto& arg : arg_exprs) a.push_back(arg ? arg->clone() : nullptr);
        return std::make_unique<SeverityTaskStatementNode>(
            level,
            finish_number ? finish_number->clone() : nullptr,
            format_string,
            std::move(a),
            src_file,
            src_line
        );
    }
};

struct FinishStatementNode : public StatementNode {
    std::string src_file = "";
    size_t src_line = 0;

    explicit FinishStatementNode(std::string file = "", size_t line = 0)
        : src_file(std::move(file)), src_line(line) {}

    std::unique_ptr<StatementNode> clone() const override {
        return std::make_unique<FinishStatementNode>(src_file, src_line);
    }
};

struct SFormatStatementNode : public StatementNode {
    std::unique_ptr<ExpressionNode> target_expr;
    std::unique_ptr<ExpressionNode> format_expr;
    std::vector<std::unique_ptr<ExpressionNode>> arg_exprs;
    std::string src_file = "";
    size_t src_line = 0;

    explicit SFormatStatementNode(std::unique_ptr<ExpressionNode> target,
                                  std::unique_ptr<ExpressionNode> fmt,
                                  std::vector<std::unique_ptr<ExpressionNode>> a,
                                  std::string file = "", size_t line = 0)
        : target_expr(std::move(target)), format_expr(std::move(fmt)),
          arg_exprs(std::move(a)), src_file(std::move(file)), src_line(line) {}

    std::unique_ptr<StatementNode> clone() const override {
        std::vector<std::unique_ptr<ExpressionNode>> a;
        for (const auto& arg : arg_exprs) a.push_back(arg ? arg->clone() : nullptr);
        return std::make_unique<SFormatStatementNode>(
            target_expr ? target_expr->clone() : nullptr,
            format_expr ? format_expr->clone() : nullptr,
            std::move(a),
            src_file,
            src_line
        );
    }
};

struct ExitStatementNode : public StatementNode {
    std::string src_file = "";
    size_t src_line = 0;

    explicit ExitStatementNode(std::string file = "", size_t line = 0)
        : src_file(std::move(file)), src_line(line) {}

    std::unique_ptr<StatementNode> clone() const override {
        return std::make_unique<ExitStatementNode>(src_file, src_line);
    }
};

struct DumpFileStatementNode : public StatementNode {
    std::string filename;
    explicit DumpFileStatementNode(std::string f) : filename(std::move(f)) {}

    std::unique_ptr<StatementNode> clone() const override {
        return std::make_unique<DumpFileStatementNode>(filename);
    }
};

struct DumpVarsStatementNode : public StatementNode {
    uint32_t levels = 0;
    explicit DumpVarsStatementNode(uint32_t lvl = 0) : levels(lvl) {}

    std::unique_ptr<StatementNode> clone() const override {
        return std::make_unique<DumpVarsStatementNode>(levels);
    }
};

struct CycleDelayStatementNode : public StatementNode {
    std::unique_ptr<ExpressionNode> cycle_expr;
    std::string clocking_name;

    explicit CycleDelayStatementNode(std::unique_ptr<ExpressionNode> expr = nullptr, std::string cb = "")
        : cycle_expr(std::move(expr)), clocking_name(std::move(cb)) {}

    std::unique_ptr<StatementNode> clone() const override {
        return std::make_unique<CycleDelayStatementNode>(cycle_expr ? cycle_expr->clone() : nullptr, clocking_name);
    }
};

struct ReturnStatementNode : public StatementNode {
    std::unique_ptr<ExpressionNode> expr;
    explicit ReturnStatementNode(std::unique_ptr<ExpressionNode> e = nullptr) : expr(std::move(e)) {}

    std::unique_ptr<StatementNode> clone() const override {
        return std::make_unique<ReturnStatementNode>(expr ? expr->clone() : nullptr);
    }
};

struct BreakStatementNode : public StatementNode {
    std::string src_file = "";
    size_t src_line = 0;

    explicit BreakStatementNode(std::string file = "", size_t line = 0)
        : src_file(std::move(file)), src_line(line) {}

    std::unique_ptr<StatementNode> clone() const override {
        return std::make_unique<BreakStatementNode>(src_file, src_line);
    }
};

struct ContinueStatementNode : public StatementNode {
    std::string src_file = "";
    size_t src_line = 0;

    explicit ContinueStatementNode(std::string file = "", size_t line = 0)
        : src_file(std::move(file)), src_line(line) {}

    std::unique_ptr<StatementNode> clone() const override {
        return std::make_unique<ContinueStatementNode>(src_file, src_line);
    }
};

struct SysCastStatementNode : public StatementNode {
    std::unique_ptr<ExpressionNode> dest_expr;
    std::unique_ptr<ExpressionNode> src_expr;

    SysCastStatementNode(std::unique_ptr<ExpressionNode> d, std::unique_ptr<ExpressionNode> s)
        : dest_expr(std::move(d)), src_expr(std::move(s)) {}

    std::unique_ptr<StatementNode> clone() const override {
        return std::make_unique<SysCastStatementNode>(dest_expr ? dest_expr->clone() : nullptr, src_expr ? src_expr->clone() : nullptr);
    }
};

struct VoidCastStatementNode : public StatementNode {
    std::unique_ptr<ExpressionNode> expr;
    explicit VoidCastStatementNode(std::unique_ptr<ExpressionNode> e) : expr(std::move(e)) {}
    std::unique_ptr<StatementNode> clone() const override {
        return std::make_unique<VoidCastStatementNode>(expr ? expr->clone() : nullptr);
    }
};

struct RandomizeStatementNode : public StatementNode {
    std::unique_ptr<ExpressionNode> call;

    explicit RandomizeStatementNode(std::unique_ptr<ExpressionNode> c)
        : call(std::move(c)) {}

    std::unique_ptr<StatementNode> clone() const override {
        return std::make_unique<RandomizeStatementNode>(call ? call->clone() : nullptr);
    }
};

struct LetDeclNode;

struct LetStatementNode : public StatementNode {
    std::shared_ptr<LetDeclNode> let_decl;

    explicit LetStatementNode(std::shared_ptr<LetDeclNode> decl = nullptr)
        : let_decl(std::move(decl)) {}

    std::unique_ptr<StatementNode> clone() const override {
        return std::make_unique<LetStatementNode>(let_decl);
    }
};

struct ForLoopJumpStatementNode : public StatementNode {
    std::shared_ptr<ExpressionNode> condition;
    size_t loop_start_pc = 0;

    ForLoopJumpStatementNode(std::shared_ptr<ExpressionNode> cond, size_t pc)
        : condition(std::move(cond)), loop_start_pc(pc) {}

    std::unique_ptr<StatementNode> clone() const override {
        return std::make_unique<ForLoopJumpStatementNode>(condition ? condition->clone() : nullptr, loop_start_pc);
    }
};
