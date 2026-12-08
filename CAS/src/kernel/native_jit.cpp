#include "kernel/native_jit.hpp"
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <thread>
#include <vector>

#if defined(__unix__) || defined(__linux__) || defined(__APPLE__)
#include <dlfcn.h>
#include <unistd.h>
#include <sys/stat.h>
#define HAS_DLOPEN 1
#else
#define HAS_DLOPEN 0
#endif

NativeDispatchTable::~NativeDispatchTable() {
#if HAS_DLOPEN
    if (dl_handle) {
        dlclose(dl_handle);
        dl_handle = nullptr;
    }
#endif
    rca_table = nullptr;
    rca_count = 0;
    proc_table = nullptr;
    proc_count = 0;
    rca_4s_table = nullptr;
    rca_4s_count = 0;
    proc_4s_table = nullptr;
    proc_4s_count = 0;
    rca_wide_table = nullptr;
    rca_wide_count = 0;
    proc_wide_table = nullptr;
    proc_wide_count = 0;
    seq_clock_fn = nullptr;
    seq_safe_clock_fn = nullptr;
    seq_ext_clock_fn = nullptr;
    seq_ast_clock_fn = nullptr;
    seq_ast_pids.clear();
    seq_ast_groups.clear();
    bp_ptrs.clear();
    topological_comb_fn = nullptr;
    comb_fixpoint_fn = nullptr;
    fixpoint_proc_ids.clear();
    fixpoint_targets.clear();
    fixpoint_srcs.clear();
    whole_cycle_fn = nullptr;
    is_active = false;
}

NativeDispatchTable::NativeDispatchTable(NativeDispatchTable&& other) noexcept
    : dl_handle(other.dl_handle),
      rca_table(other.rca_table),
      rca_count(other.rca_count),
      proc_table(other.proc_table),
      proc_count(other.proc_count),
      rca_4s_table(other.rca_4s_table),
      rca_4s_count(other.rca_4s_count),
      proc_4s_table(other.proc_4s_table),
      proc_4s_count(other.proc_4s_count),
      rca_wide_table(other.rca_wide_table),
      rca_wide_count(other.rca_wide_count),
      proc_wide_table(other.proc_wide_table),
      proc_wide_count(other.proc_wide_count),
      ast_rca_table(other.ast_rca_table),
      ast_rca_count(other.ast_rca_count),
      ast_proc_table(other.ast_proc_table),
      ast_proc_count(other.ast_proc_count),
      set_ast_runtime_fn(other.set_ast_runtime_fn),
      topo_rca_order(std::move(other.topo_rca_order)),
      topo_ast_rca_srcs(std::move(other.topo_ast_rca_srcs)),
      seq_clock_fn(other.seq_clock_fn),
      seq_safe_clock_fn(other.seq_safe_clock_fn),
      seq_ext_clock_fn(other.seq_ext_clock_fn),
      seq_ast_clock_fn(other.seq_ast_clock_fn),
      seq_ast_pids(std::move(other.seq_ast_pids)),
      seq_ast_groups(std::move(other.seq_ast_groups)),
      bp_ptrs(std::move(other.bp_ptrs)),
      topological_comb_fn(other.topological_comb_fn),
      comb_fixpoint_fn(other.comb_fixpoint_fn),
      fixpoint_proc_ids(std::move(other.fixpoint_proc_ids)),
      fixpoint_targets(std::move(other.fixpoint_targets)),
      fixpoint_srcs(std::move(other.fixpoint_srcs)),
      whole_cycle_fn(other.whole_cycle_fn),
      is_active(other.is_active) {
    other.dl_handle = nullptr;
    other.rca_table = nullptr;
    other.rca_count = 0;
    other.proc_table = nullptr;
    other.proc_count = 0;
    other.rca_4s_table = nullptr;
    other.rca_4s_count = 0;
    other.proc_4s_table = nullptr;
    other.proc_4s_count = 0;
    other.rca_wide_table = nullptr;
    other.rca_wide_count = 0;
    other.proc_wide_table = nullptr;
    other.proc_wide_count = 0;
    other.ast_rca_table = nullptr;
    other.ast_rca_count = 0;
    other.ast_proc_table = nullptr;
    other.ast_proc_count = 0;
    other.set_ast_runtime_fn = nullptr;
    other.seq_clock_fn = nullptr;
    other.seq_safe_clock_fn = nullptr;
    other.seq_ext_clock_fn = nullptr;
    other.seq_ast_clock_fn = nullptr;
    other.topological_comb_fn = nullptr;
    other.comb_fixpoint_fn = nullptr;
    other.whole_cycle_fn = nullptr;
    other.is_active = false;
}

NativeDispatchTable& NativeDispatchTable::operator=(NativeDispatchTable&& other) noexcept {
    if (this != &other) {
#if HAS_DLOPEN
        if (dl_handle) dlclose(dl_handle);
#endif
        dl_handle = other.dl_handle;
        rca_table = other.rca_table;
        rca_count = other.rca_count;
        proc_table = other.proc_table;
        proc_count = other.proc_count;
        rca_4s_table = other.rca_4s_table;
        rca_4s_count = other.rca_4s_count;
        proc_4s_table = other.proc_4s_table;
        proc_4s_count = other.proc_4s_count;
        rca_wide_table = other.rca_wide_table;
        rca_wide_count = other.rca_wide_count;
        proc_wide_table = other.proc_wide_table;
        proc_wide_count = other.proc_wide_count;
        ast_rca_table = other.ast_rca_table;
        ast_rca_count = other.ast_rca_count;
        ast_proc_table = other.ast_proc_table;
        ast_proc_count = other.ast_proc_count;
        set_ast_runtime_fn = other.set_ast_runtime_fn;
        topo_rca_order = std::move(other.topo_rca_order);
        topo_ast_rca_srcs = std::move(other.topo_ast_rca_srcs);
        seq_clock_fn = other.seq_clock_fn;
        seq_safe_clock_fn = other.seq_safe_clock_fn;
        seq_ext_clock_fn = other.seq_ext_clock_fn;
        seq_ast_clock_fn = other.seq_ast_clock_fn;
        seq_ast_pids = std::move(other.seq_ast_pids);
        seq_ast_groups = std::move(other.seq_ast_groups);
        bp_ptrs = std::move(other.bp_ptrs);
        topological_comb_fn = other.topological_comb_fn;
        comb_fixpoint_fn = other.comb_fixpoint_fn;
        fixpoint_proc_ids = std::move(other.fixpoint_proc_ids);
        fixpoint_targets = std::move(other.fixpoint_targets);
        fixpoint_srcs = std::move(other.fixpoint_srcs);
        whole_cycle_fn = other.whole_cycle_fn;
        is_active = other.is_active;

        other.dl_handle = nullptr;
        other.rca_table = nullptr;
        other.rca_count = 0;
        other.proc_table = nullptr;
        other.proc_count = 0;
        other.rca_4s_table = nullptr;
        other.rca_4s_count = 0;
        other.proc_4s_table = nullptr;
        other.proc_4s_count = 0;
        other.rca_wide_table = nullptr;
        other.rca_wide_count = 0;
        other.proc_wide_table = nullptr;
        other.proc_wide_count = 0;
        other.ast_rca_table = nullptr;
        other.ast_rca_count = 0;
        other.ast_proc_table = nullptr;
        other.ast_proc_count = 0;
        other.set_ast_runtime_fn = nullptr;
        other.seq_clock_fn = nullptr;
        other.seq_safe_clock_fn = nullptr;
        other.seq_ext_clock_fn = nullptr;
        other.seq_ast_clock_fn = nullptr;
        other.topological_comb_fn = nullptr;
        other.comb_fixpoint_fn = nullptr;
        other.whole_cycle_fn = nullptr;
        other.is_active = false;
    }
    return *this;
}

bool NativeJIT::compile_and_load(
    const std::string& cpp_path,
    const std::string& so_path,
    NativeDispatchTable& out_table
) {
#if !HAS_DLOPEN
    std::cerr << "[NativeJIT] dlopen not supported on this platform.\n";
    return false;
#else
#if defined(__AVX2__)
    std::string avx_flags = "-mavx2 -mfma ";
#else
    std::string avx_flags = "";
#endif

    // 1. Read generated C++ source and compute FNV-1a 64-bit content hash
    std::ifstream ifs(cpp_path, std::ios::binary);
    if (!ifs) {
        std::cerr << "[NativeJIT] Failed to read generated C++ source: " << cpp_path << "\n";
        return false;
    }
    std::string src((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    ifs.close();

    uint64_t hash = 14695981039346656037ULL;
    auto fnv_mix = [&](const char* data, size_t len) {
        for (size_t i = 0; i < len; ++i) {
            hash ^= static_cast<uint8_t>(data[i]);
            hash *= 1099511628211ULL;
        }
    };
    fnv_mix(src.data(), src.size());
    fnv_mix(avx_flags.data(), avx_flags.size());

    const char* jit_opt_env = std::getenv("CAS_JIT_OPT");
    std::string opt_flag = (jit_opt_env && std::string(jit_opt_env) == "O0") ? "-O0 " : "-O2 ";
    fnv_mix(opt_flag.data(), opt_flag.size());

#if HAS_DLOPEN
    struct stat exe_st{};
    if (stat("/proc/self/exe", &exe_st) == 0) {
        fnv_mix(reinterpret_cast<const char*>(&exe_st.st_size), sizeof(exe_st.st_size));
        fnv_mix(reinterpret_cast<const char*>(&exe_st.st_mtime), sizeof(exe_st.st_mtime));
    }
#endif

    std::ostringstream hex_ss;
    hex_ss << std::hex << std::setw(16) << std::setfill('0') << hash;
    std::string hash_hex = hex_ss.str();

    const char* cache_env = std::getenv("CAS_NATIVE_CACHE_DIR");
    std::string cache_dir = (cache_env && cache_env[0]) ? cache_env : "/tmp/cas_native_cache";
    std::error_code ec;
    std::filesystem::create_directories(cache_dir, ec);
    std::string cached_so = cache_dir + "/" + hash_hex + ".so";
    std::string load_so = cached_so;

    if (!std::filesystem::exists(cached_so, ec)) {
        std::string tmp_so = cache_dir + "/" + hash_hex + ".tmp." + std::to_string(getpid()) + ".so";

        // Split into parallel shards when there are many eval_native_* functions
        const std::string marker = "\nextern \"C\" void eval_native_";
        size_t first_fn = src.find(marker);
        std::vector<std::string> fn_blocks;
        std::vector<std::string> fn_decls;
        std::string preamble;
        std::string tail;

        if (first_fn != std::string::npos) {
            preamble = src.substr(0, first_fn + 1);
            size_t pos = first_fn + 1;
            while (true) {
                size_t next_eval = src.find(marker, pos);
                size_t next_tail = src.find("\nextern \"C\" void eval_clock_posedge_native", pos);
                size_t next_tbl = src.find("\nstatic NativeEvalFn ", pos);
                size_t end_pos = std::string::npos;
                bool is_last = false;
                if (next_eval != std::string::npos &&
                    (next_tail == std::string::npos || next_eval < next_tail) &&
                    (next_tbl == std::string::npos || next_eval < next_tbl)) {
                    end_pos = next_eval + 1;
                } else {
                    end_pos = std::min(
                        next_tail == std::string::npos ? src.size() : next_tail + 1,
                        next_tbl == std::string::npos ? src.size() : next_tbl + 1
                    );
                    is_last = true;
                }
                std::string block = src.substr(pos, end_pos - pos);
                size_t brace_pos = block.find('{');
                if (brace_pos != std::string::npos) {
                    std::string sig = block.substr(0, brace_pos);
                    while (!sig.empty() && (sig.back() == ' ' || sig.back() == '\n' || sig.back() == '\r')) {
                        sig.pop_back();
                    }
                    fn_decls.push_back(sig + ";\n");
                    fn_blocks.push_back(std::move(block));
                }
                pos = end_pos;
                if (is_last) {
                    tail = src.substr(pos);
                    break;
                }
            }
        }

        if (fn_blocks.size() >= 64) {
            const size_t num_shards = 8;
            std::string shard_dir = cache_dir + "/shards_" + hash_hex + "_" + std::to_string(getpid());
            std::filesystem::create_directories(shard_dir, ec);

            std::vector<std::string> shard_cpps;
            std::vector<std::string> shard_objs;
            shard_cpps.reserve(num_shards + 1);
            shard_objs.reserve(num_shards + 1);

            for (size_t s = 0; s < num_shards; ++s) {
                std::string scpp = shard_dir + "/shard_" + std::to_string(s) + ".cpp";
                std::string sobj = shard_dir + "/shard_" + std::to_string(s) + ".o";
                std::ofstream ofs(scpp, std::ios::binary);
                ofs << preamble;
                for (size_t i = s; i < fn_blocks.size(); i += num_shards) {
                    ofs << fn_blocks[i];
                }
                shard_cpps.push_back(std::move(scpp));
                shard_objs.push_back(std::move(sobj));
            }

            {
                std::string tcpp = shard_dir + "/shard_tail.cpp";
                std::string tobj = shard_dir + "/shard_tail.o";
                std::ofstream ofs(tcpp, std::ios::binary);
                ofs << preamble;
                for (const auto& d : fn_decls) {
                    ofs << d;
                }
                ofs << "\n" << tail;
                shard_cpps.push_back(std::move(tcpp));
                shard_objs.push_back(std::move(tobj));
            }

            std::atomic<size_t> next_idx{0};
            std::atomic<bool> compile_failed{false};
            unsigned int hw_threads = std::thread::hardware_concurrency();
            size_t worker_count = std::min<size_t>(shard_cpps.size(), hw_threads ? hw_threads : 8);
            std::vector<std::thread> workers;
            for (size_t w = 0; w < worker_count; ++w) {
                workers.emplace_back([&]() {
                    while (!compile_failed.load(std::memory_order_relaxed)) {
                        size_t idx = next_idx.fetch_add(1, std::memory_order_relaxed);
                        if (idx >= shard_cpps.size()) break;
                        std::string cmd = "g++ " + opt_flag + avx_flags + "-fPIC -c \"" + shard_cpps[idx] + "\" -o \"" + shard_objs[idx] + "\" 2>&1";
                        if (std::system(cmd.c_str()) != 0) {
                            compile_failed.store(true, std::memory_order_relaxed);
                            break;
                        }
                    }
                });
            }
            for (auto& t : workers) t.join();

            if (compile_failed.load()) {
                std::filesystem::remove_all(shard_dir, ec);
                std::cerr << "[NativeJIT] Parallel shard compilation failed.\n";
                return false;
            }

            std::ostringstream link_cmd;
            link_cmd << "g++ " + opt_flag << avx_flags << "-shared ";
            for (const auto& obj : shard_objs) {
                link_cmd << "\"" << obj << "\" ";
            }
            link_cmd << "-o \"" << tmp_so << "\" 2>&1";
            int lret = std::system(link_cmd.str().c_str());
            std::filesystem::remove_all(shard_dir, ec);
            if (lret != 0) {
                std::cerr << "[NativeJIT] Shared object link failed with exit code " << lret << "\n";
                return false;
            }
        } else {
            std::string cmd = "g++ " + opt_flag + avx_flags + "-shared -fPIC \"" + cpp_path + "\" -o \"" + tmp_so + "\" 2>&1";
            int ret = std::system(cmd.c_str());
            if (ret != 0) {
                std::cerr << "[NativeJIT] Shared object compilation failed with exit code " << ret << "\n";
                return false;
            }
        }

        std::filesystem::rename(tmp_so, cached_so, ec);
        if (ec) {
            // Fallback to so_path if rename across filesystems or race occurred
            if (!std::filesystem::exists(cached_so)) {
                load_so = tmp_so;
            } else {
                std::filesystem::remove(tmp_so, ec);
            }
        }
    } else {
        std::cout << "[Native JIT] Loaded cached kernel: " << cached_so << "\n";
    }

    // 2. Open shared library
    void* handle = dlopen(load_so.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        const char* err = dlerror();
        std::cerr << "[NativeJIT] dlopen failed: " << (err ? err : "unknown error") << "\n";
        return false;
    }

    // 3. Look up table discovery function
    typedef void (*GetTableFn)(NativeEvalFn**, size_t*, NativeEvalFn**, size_t*, NativeSeqEvalFn*);
    dlerror(); // Clear error
    GetTableFn get_tbl = (GetTableFn)dlsym(handle, "get_native_eval_table");
    const char* dlsym_err = dlerror();
    if (dlsym_err || !get_tbl) {
        std::cerr << "[NativeJIT] dlsym failed to find get_native_eval_table: "
                  << (dlsym_err ? dlsym_err : "symbol is null") << "\n";
        dlclose(handle);
        return false;
    }

    // 4. Retrieve tables
    NativeEvalFn* rca_tbl = nullptr;
    size_t rca_cnt = 0;
    NativeEvalFn* proc_tbl = nullptr;
    size_t proc_cnt = 0;
    NativeSeqEvalFn seq_fn = nullptr;
    get_tbl(&rca_tbl, &rca_cnt, &proc_tbl, &proc_cnt, &seq_fn);

    out_table.dl_handle = handle;
    out_table.rca_table = rca_tbl;
    out_table.rca_count = rca_cnt;
    out_table.proc_table = proc_tbl;
    out_table.proc_count = proc_cnt;
    out_table.seq_clock_fn = seq_fn;

    typedef void (*GetExtTablesFn)(Native4StateEvalFn**, size_t*, Native4StateEvalFn**, size_t*,
                                   NativeWideEvalFn**, size_t*, NativeWideEvalFn**, size_t*);
    dlerror();
    GetExtTablesFn get_ext = (GetExtTablesFn)dlsym(handle, "get_native_ext_tables");
    if (get_ext) {
        get_ext(&out_table.rca_4s_table, &out_table.rca_4s_count,
                &out_table.proc_4s_table, &out_table.proc_4s_count,
                &out_table.rca_wide_table, &out_table.rca_wide_count,
                &out_table.proc_wide_table, &out_table.proc_wide_count);
    }

    typedef void (*GetAstTablesFn)(NativeAstEvalFn**, size_t*, NativeAstEvalFn**, size_t*);
    dlerror();
    GetAstTablesFn get_ast = (GetAstTablesFn)dlsym(handle, "get_native_ast_tables");
    if (get_ast) {
        get_ast(&out_table.ast_rca_table, &out_table.ast_rca_count,
                &out_table.ast_proc_table, &out_table.ast_proc_count);
    }
    dlerror();
    out_table.set_ast_runtime_fn = (void(*)(const CasAstRuntime*))dlsym(handle, "cas_set_ast_runtime");

    // Look up extended (4-state & wide) posedge seq function if emitted
    dlerror();
    NativeSeqExtEvalFn seq_ext_fn = (NativeSeqExtEvalFn)dlsym(handle, "eval_clock_posedge_ext_native");
    out_table.seq_ext_clock_fn = seq_ext_fn;

    dlerror();
    out_table.seq_safe_clock_fn = (NativeSeqSafeEvalFn)dlsym(handle, "eval_clock_posedge_safe_native");

    dlerror();
    out_table.seq_ast_clock_fn = (NativeSeqAstEvalFn)dlsym(handle, "eval_seq_ast_clock_native");
    out_table.seq_ast_pids.clear();

    // Look up topological comb evaluation function if emitted
    dlerror();
    NativeTopologicalEvalFn topo_fn = (NativeTopologicalEvalFn)dlsym(handle, "eval_topological_comb_native");
    out_table.topological_comb_fn = topo_fn;

    dlerror();
    out_table.comb_fixpoint_fn = (NativeCombFixpointFn)dlsym(handle, "eval_comb_fixpoint_native");
    out_table.fixpoint_proc_ids.clear();
    out_table.fixpoint_targets.clear();
    out_table.fixpoint_srcs.clear();
    auto load_u32_vec = [&](const char* sym, std::vector<uint32_t>& dst) {
        dlerror();
        const uint32_t* arr = (const uint32_t*)dlsym(handle, sym);
        if (arr) {
            uint32_t n = arr[0];
            dst.assign(arr + 1, arr + 1 + n);
        }
    };
    load_u32_vec("cas_fixpoint_proc_ids", out_table.fixpoint_proc_ids);
    load_u32_vec("cas_fixpoint_targets", out_table.fixpoint_targets);
    load_u32_vec("cas_fixpoint_srcs", out_table.fixpoint_srcs);
    load_u32_vec("cas_seq_ast_proc_ids", out_table.seq_ast_pids);
    out_table.seq_ast_groups.clear();
    {
        typedef void (*GetSeqAstGroupsFn)(NativeSeqAstEvalFn**, size_t*);
        dlerror();
        GetSeqAstGroupsFn get_grp = (GetSeqAstGroupsFn)dlsym(handle, "get_native_seq_ast_groups");
        dlerror();
        const uint32_t* meta = (const uint32_t*)dlsym(handle, "cas_seq_ast_group_meta");
        NativeSeqAstEvalFn* fns = nullptr;
        size_t fn_cnt = 0;
        if (get_grp && meta) {
            get_grp(&fns, &fn_cnt);
            uint32_t ng = meta[0];
            size_t pos = 1;
            if (fns && fn_cnt == ng) {
                out_table.seq_ast_groups.reserve(ng);
                for (uint32_t g = 0; g < ng; ++g) {
                    NativeDispatchTable::SeqAstClockGroup grp;
                    grp.clk_canon = meta[pos++];
                    uint32_t cnt = meta[pos++];
                    grp.fn = fns[g];
                    grp.pids.assign(meta + pos, meta + pos + cnt);
                    pos += cnt;
                    out_table.seq_ast_groups.push_back(std::move(grp));
                }
            }
        }
    }

    out_table.topo_rca_order.clear();
    out_table.topo_ast_rca_srcs.clear();
    dlerror();
    const uint32_t* topo_order_arr = (const uint32_t*)dlsym(handle, "cas_topo_rca_order");
    if (topo_order_arr) {
        uint32_t n = topo_order_arr[0];
        out_table.topo_rca_order.assign(topo_order_arr + 1, topo_order_arr + 1 + n);
    }
    dlerror();
    const uint32_t* topo_ast_meta = (const uint32_t*)dlsym(handle, "cas_topo_ast_rca_meta");
    if (topo_ast_meta) {
        size_t pos = 0;
        uint32_t count = topo_ast_meta[pos++];
        for (uint32_t k = 0; k < count; ++k) {
            uint32_t rca_idx = topo_ast_meta[pos++];
            uint32_t ns = topo_ast_meta[pos++];
            auto& vec = out_table.topo_ast_rca_srcs[rca_idx];
            vec.assign(topo_ast_meta + pos, topo_ast_meta + pos + ns);
            pos += ns;
        }
    }

    // Look up monolithic whole-cycle evaluation function if emitted
    dlerror();
    NativeWholeCycleFn whole_fn = (NativeWholeCycleFn)dlsym(handle, "eval_cycle_monolithic");
    out_table.whole_cycle_fn = whole_fn;

    out_table.is_active = true;

    return true;
#endif
}
