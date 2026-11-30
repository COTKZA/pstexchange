#include "coordinator.h"
#include "eml_writer.h"
#include "ipc_protocol.h"
#include "membuf.h"
#include "proc_win_posix.h"
#include "win_utf8.h"
#include "zip64_writer.h"

#include "libdeflate.h"
#include "libpst.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

extern "C" void pst_debug_setlevel(int level);

namespace {

volatile sig_atomic_t g_cancelled = 0;

void handle_signal(int) {
    g_cancelled = 1;
}

constexpr size_t   kInProcessThreshold = 150;
constexpr uint64_t kMaxQueueBytes      = 256ULL * 1024 * 1024;
constexpr size_t   kMaxQueueItems      = 2048;

std::string json_escape(const std::string &s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    return out;
}

std::mutex g_json_mutex;

void emit_json(const std::string &line) {
    std::lock_guard<std::mutex> lk(g_json_mutex);
    fwrite(line.data(), 1, line.size(), stderr);
    fputc('\n', stderr);
    fflush(stderr);
}

void emit_error(const std::string &msg) {
    emit_json("{\"type\":\"error\",\"message\":\"" + json_escape(msg) + "\"}");
}

std::string sanitize_folder_name(const char *raw) {
    if (!raw || !*raw) return "Folder";
    std::string out;
    out.reserve(strlen(raw));
    for (const unsigned char *p = reinterpret_cast<const unsigned char *>(raw); *p; ++p) {
        unsigned char c = *p;
        if (c < 0x20 || c == '/' || c == '\\' || c == ':' || c == '*' ||
            c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            out.push_back('_');
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) {
        out.pop_back();
    }
    if (out.empty() || out == "." || out == "..") return "Folder";
    return out;
}

std::string ascii_lower(const std::string &s) {
    std::string out = s;
    for (char &c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    return out;
}

std::string extract_filename_stem(const std::string &path) {
    size_t slash = path.find_last_of("/\\");
    std::string name = (slash == std::string::npos) ? path : path.substr(slash + 1);
    size_t dot = name.rfind('.');
    if (dot != std::string::npos && dot > 0) {
        return name.substr(0, dot);
    }
    return name.empty() ? "archive" : name;
}

std::unordered_set<std::string> load_skip_set(const std::string &path) {
    std::unordered_set<std::string> s;
    if (path.empty()) return s;
    FILE *fp = pst_utf8_fopen(path.c_str(), "rb");
    if (!fp) return s;
    char line[4096];
    while (fgets(line, sizeof(line), fp)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
            line[--len] = '\0';
        }
        if (len > 0) s.emplace(line, len);
    }
    fclose(fp);
    return s;
}

struct ManifestItem {
    uint32_t seq_id;
    uint64_t d_id;
    std::string base_path; /* e.g. "Root/Inbox/1" (worker appends .eml/.vcf/.ics) */
};

/*
 * Fast metadata-only traversal of the PST folder hierarchy.
 * Only calls pst_parse_item() on folder nodes (typically dozens to hundreds),
 * NEVER on leaf email messages — takes milliseconds even on 50 GB PSTs!
 */
void collect_manifest(pst_file *pf,
                      pst_desc_tree *first_child,
                      const std::string &folder_path,
                      int include_deleted,
                      const std::unordered_set<std::string> &skip_set,
                      std::unordered_set<std::string> &used_folder_paths,
                      std::vector<ManifestItem> &manifest,
                      uint64_t &pre_skipped) {
    uint32_t local_counter = 0;

    for (pst_desc_tree *d = first_child; d != nullptr; d = d->next) {
        if (g_cancelled) return;
        if (!d->desc) continue;

        /* MS-PST NID_TYPE: 0x02 = normal folder, 0x03 = search folder. Also check any node with children. */
        uint64_t nid_type = (d->d_id & 0x1Fu);
        bool maybe_folder = (d->child != nullptr) || (nid_type == 0x02u) || (nid_type == 0x03u);

        if (maybe_folder) {
            pst_item *item = pst_parse_item(pf, d, nullptr);
            if (item && item->folder && item->file_as.str) {
                pst_convert_utf8(item, &item->file_as);
                std::string raw_name = item->file_as.str ? item->file_as.str : "Folder";
                bool is_deleted = (ascii_lower(raw_name) == "deleted items");
                pst_freeItem(item);

                if (d->child && (include_deleted || !is_deleted)) {
                    std::string clean = sanitize_folder_name(raw_name.c_str());
                    std::string candidate = folder_path.empty() ? clean : (folder_path + "/" + clean);
                    int suffix = 1;
                    while (used_folder_paths.count(ascii_lower(candidate))) {
                        candidate = folder_path.empty()
                            ? (clean + std::to_string(suffix))
                            : (folder_path + "/" + clean + std::to_string(suffix));
                        suffix++;
                    }
                    used_folder_paths.insert(ascii_lower(candidate));
                    collect_manifest(pf, d->child, candidate, include_deleted,
                                     skip_set, used_folder_paths, manifest, pre_skipped);
                }
                continue;
            }
            if (item) pst_freeItem(item);
            /* If not actually a folder, fall through and treat as a normal leaf item. */
        }

        local_counter++;
        std::string base = folder_path.empty()
            ? std::to_string(local_counter)
            : (folder_path + "/" + std::to_string(local_counter));

        if (!skip_set.empty() &&
            (skip_set.count(base + ".eml") || skip_set.count(base + ".vcf") || skip_set.count(base + ".ics"))) {
            pre_skipped++;
            continue;
        }

        uint32_t seq = static_cast<uint32_t>(manifest.size());
        manifest.push_back(ManifestItem{seq, d->d_id, std::move(base)});
    }
}

struct CompletedFrame {
    PstFrameHeader hdr {};
    std::string arcname;
    std::vector<uint8_t> payload;
};

class BoundedFrameQueue {
public:
    void push(CompletedFrame &&f) {
        size_t sz = f.payload.size() + f.arcname.size();
        std::unique_lock<std::mutex> lk(mu_);
        cv_not_full_.wait(lk, [&] {
            return aborted_ || (items_.size() < kMaxQueueItems && queued_bytes_ + sz <= kMaxQueueBytes) || items_.empty();
        });
        if (aborted_) return;
        queued_bytes_ += sz;
        items_.push_back(std::move(f));
        cv_not_empty_.notify_one();
    }

    void mark_producer_done() {
        std::lock_guard<std::mutex> lk(mu_);
        producers_remaining_--;
        if (producers_remaining_ <= 0) {
            cv_not_empty_.notify_all();
        }
    }

    void set_producers(int n) {
        std::lock_guard<std::mutex> lk(mu_);
        producers_remaining_ = n;
    }

    bool pop(CompletedFrame &out) {
        std::unique_lock<std::mutex> lk(mu_);
        cv_not_empty_.wait(lk, [&] {
            return !items_.empty() || producers_remaining_ <= 0 || aborted_;
        });
        if (items_.empty()) return false;
        out = std::move(items_.front());
        items_.pop_front();
        size_t sz = out.payload.size() + out.arcname.size();
        queued_bytes_ = (queued_bytes_ >= sz) ? (queued_bytes_ - sz) : 0;
        cv_not_full_.notify_one();
        return true;
    }

    void abort() {
        std::lock_guard<std::mutex> lk(mu_);
        aborted_ = true;
        cv_not_full_.notify_all();
        cv_not_empty_.notify_all();
    }

private:
    std::mutex mu_;
    std::condition_variable cv_not_full_;
    std::condition_variable cv_not_empty_;
    std::deque<CompletedFrame> items_;
    uint64_t queued_bytes_ = 0;
    int producers_remaining_ = 0;
    bool aborted_ = false;
};

void emit_progress_json(uint64_t items_done,
                        uint64_t items_skipped,
                        uint64_t items_total,
                        uint64_t raw_bytes,
                        uint64_t zip_bytes,
                        int current_part,
                        const std::string &current_file,
                        double elapsed_sec) {
    double mb_s = (elapsed_sec > 0.05) ? (static_cast<double>(raw_bytes) / (1024.0 * 1024.0) / elapsed_sec) : 0.0;
    double eta = -1.0;
    uint64_t processed = items_done + items_skipped;
    if (processed > 0 && items_total > processed && elapsed_sec > 0.2) {
        double rate = static_cast<double>(processed) / elapsed_sec;
        eta = static_cast<double>(items_total - processed) / rate;
    }
    char buf[512];
    snprintf(buf, sizeof(buf),
             "{\"type\":\"progress\",\"items_done\":%" PRIu64 ",\"items_skipped\":%" PRIu64
             ",\"items_total\":%" PRIu64 ",\"raw_bytes\":%" PRIu64 ",\"zip_bytes\":%" PRIu64
             ",\"current_part\":%d,\"speed_mb_s\":%.2f,\"eta_sec\":%.1f,\"current_file\":\"",
             items_done, items_skipped, items_total, raw_bytes, zip_bytes,
             current_part, mb_s, eta);
    std::string line(buf);
    line += json_escape(current_file);
    line += "\"}";
    emit_json(line);
}

void build_dptr_map(pst_desc_tree *root, std::unordered_map<uint64_t, pst_desc_tree *> &map) {
    for (pst_desc_tree *d = root; d != nullptr; d = pst_getNextDptr(d)) {
        map[d->d_id] = d;
    }
}

} /* namespace */

int run_coordinator_mode(const CoordinatorConfig &cfg) {
    g_cancelled = 0;
    signal(SIGINT, handle_signal);
    signal(SIGTERM, handle_signal);
#ifdef SIGBREAK
    signal(SIGBREAK, handle_signal);
#endif

    pst_debug_setlevel(99);

    auto t_start = std::chrono::steady_clock::now();
    uint64_t pst_bytes = pst_utf8_file_size(cfg.input_pst.c_str());

    pst_file pf {};
    if (pst_open(&pf, cfg.input_pst.c_str(), nullptr) != 0) {
        emit_error("Cannot open PST file: " + cfg.input_pst);
        return 1;
    }
    if (pf.fp) {
        setvbuf(pf.fp, nullptr, _IOFBF, 256 * 1024);
    }
    if (pst_load_index(&pf) != 0) {
        pst_close(&pf);
        emit_error("Failed loading PST index: " + cfg.input_pst);
        return 1;
    }
    pst_load_extended_attributes(&pf);

    pst_item *root_item = pst_parse_item(&pf, pf.d_head, nullptr);
    if (!root_item || !root_item->message_store) {
        if (root_item) pst_freeItem(root_item);
        pst_close(&pf);
        emit_error("Invalid PST file: missing root message store");
        return 1;
    }

    std::string root_name;
    if (root_item->file_as.str && *root_item->file_as.str) {
        pst_convert_utf8(root_item, &root_item->file_as);
        root_name = sanitize_folder_name(root_item->file_as.str);
    } else {
        root_name = sanitize_folder_name(extract_filename_stem(cfg.input_pst).c_str());
    }

    pst_desc_tree *top_folders = pst_getTopOfFolders(&pf, root_item);
    if (!top_folders) {
        pst_freeItem(root_item);
        pst_close(&pf);
        emit_error("Top of folders record not found in PST");
        return 1;
    }

    std::unordered_set<std::string> skip_set = load_skip_set(cfg.skip_file);
    std::unordered_set<std::string> used_folders;
    used_folders.insert(ascii_lower(root_name));

    std::vector<ManifestItem> manifest;
    manifest.reserve(16384);
    uint64_t pre_skipped = 0;

    collect_manifest(&pf, top_folders->child, root_name, cfg.include_deleted,
                     skip_set, used_folders, manifest, pre_skipped);
    pst_freeItem(root_item);

    if (g_cancelled) {
        pst_close(&pf);
        emit_json("{\"type\":\"cancelled\"}");
        return 130;
    }

    int requested_workers = cfg.workers;
    if (requested_workers <= 0) {
        requested_workers = std::min(8, std::max(1, get_cpu_count()));
    }
    int actual_workers = requested_workers;
    bool use_in_process = (actual_workers <= 1 || manifest.size() < kInProcessThreshold);
    if (use_in_process) {
        actual_workers = 1;
    } else {
        actual_workers = std::min<int>(actual_workers, static_cast<int>(manifest.size()));
    }

    const uint64_t total_items = manifest.size();
    {
        char meta_buf[256];
        snprintf(meta_buf, sizeof(meta_buf),
                 "{\"type\":\"meta\",\"total_items\":%" PRIu64 ",\"pre_skipped\":%" PRIu64
                 ",\"pst_bytes\":%" PRIu64 ",\"workers\":%d}",
                 total_items, pre_skipped, pst_bytes, actual_workers);
        emit_json(meta_buf);
    }

    std::string base_name = cfg.base_name.empty() ? extract_filename_stem(cfg.input_pst) : cfg.base_name;
    Zip64SplitWriter writer(
        cfg.output_dir,
        base_name,
        cfg.max_part_bytes,
        cfg.start_part,
        [](const ZipPartSummary &s) {
            char pbuf[384];
            snprintf(pbuf, sizeof(pbuf),
                     "{\"type\":\"part_done\",\"part\":%d,\"entries\":%" PRIu64
                     ",\"raw_bytes\":%" PRIu64 ",\"zip_bytes\":%" PRIu64 ",\"file\":\"",
                     s.part_num, s.entries, s.raw_bytes, s.zip_bytes);
            std::string line(pbuf);
            line += json_escape(s.filename);
            line += "\"}";
            emit_json(line);
        });

    uint64_t items_written = 0;
    uint64_t items_skipped = 0;
    uint64_t total_raw_bytes = 0;
    std::string last_file;
    auto last_report = std::chrono::steady_clock::now();
    std::string io_err;
    bool failed = false;

    if (total_items == 0) {
        pst_close(&pf);
        auto t_end = std::chrono::steady_clock::now();
        double elapsed = std::chrono::duration<double>(t_end - t_start).count();
        char done_buf[256];
        snprintf(done_buf, sizeof(done_buf),
                 "{\"type\":\"done\",\"parts\":0,\"items_written\":0,\"items_skipped\":%" PRIu64
                 ",\"raw_bytes\":0,\"zip_bytes\":0,\"elapsed_sec\":%.2f}",
                 pre_skipped, elapsed);
        emit_json(done_buf);
        return 0;
    }

    if (use_in_process) {
        /* Fast single-process path: reuse already-opened pst_file with zero spawn overhead! */
        std::unordered_map<uint64_t, pst_desc_tree *> dptr_map;
        dptr_map.reserve(manifest.size() * 2 + 64);
        build_dptr_map(pf.d_head, dptr_map);

        int level = std::max(0, std::min(12, cfg.level));
        libdeflate_compressor *comp = (level > 0) ? libdeflate_alloc_compressor(level) : nullptr;

        MemBuf eml_buf {};
        mb_init(&eml_buf, 256 * 1024);
        std::vector<uint8_t> comp_buf(256 * 1024);

        EmlWriterOpts wopts { cfg.save_rtf, cfg.prefer_utf8 };

        for (const auto &m : manifest) {
            if (g_cancelled) break;
            auto it = dptr_map.find(m.d_id);
            pst_desc_tree *d_ptr = (it != dptr_map.end()) ? it->second : nullptr;
            bool wrote_entry = false;

            if (d_ptr && d_ptr->desc) {
                pst_item *item = pst_parse_item(&pf, d_ptr, nullptr);
                if (item) {
                    const char *ext = ".eml";
                    int64_t mtime = 0;
                    int rendered = eml_render_item(&eml_buf, item, &pf, &wopts, &ext, &mtime);
                    pst_freeItem(item);

                    if (rendered && eml_buf.len > 0) {
                        std::string arcname = m.base_path + ext;
                        if (skip_set.empty() || !skip_set.count(arcname)) {
                            uint32_t crc = libdeflate_crc32(0, eml_buf.data, eml_buf.len);
                            uint16_t method = 0;
                            uint64_t comp_size = eml_buf.len;
                            const uint8_t *payload = eml_buf.data;

                            if (comp && eml_buf.len > 1) {
                                if (comp_buf.size() < eml_buf.len) comp_buf.resize(eml_buf.len);
                                size_t csz = libdeflate_deflate_compress(
                                    comp, eml_buf.data, eml_buf.len, comp_buf.data(), eml_buf.len - 1);
                                if (csz > 0 && csz < eml_buf.len) {
                                    method = 8;
                                    payload = comp_buf.data();
                                    comp_size = csz;
                                }
                            }

                            if (!writer.add_entry(arcname, mtime, method, crc, eml_buf.len, payload, comp_size, io_err)) {
                                failed = true;
                                break;
                            }
                            items_written++;
                            total_raw_bytes += eml_buf.len;
                            last_file = arcname;
                            wrote_entry = true;
                        }
                    }
                }
            }
            if (!wrote_entry) {
                items_skipped++;
            }

            auto now = std::chrono::steady_clock::now();
            if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_report).count() >= 250) {
                double elapsed = std::chrono::duration<double>(now - t_start).count();
                emit_progress_json(items_written, items_skipped, total_items, total_raw_bytes,
                                   writer.total_zip_bytes(), writer.current_part(), last_file, elapsed);
                last_report = now;
            }
        }

        mb_free(&eml_buf);
        if (comp) libdeflate_free_compressor(comp);
        pst_close(&pf);
    } else {
        /* Multi-process Coordinator-Worker path: free Coordinator's PST index first! */
        pst_close(&pf);

        std::vector<WorkerProc> workers(static_cast<size_t>(actual_workers));
        std::vector<std::string> wargs = {
            "--worker",
            "--input", cfg.input_pst,
            "--level", std::to_string(cfg.level),
        };
        if (!cfg.save_rtf)    wargs.push_back("--no-rtf");
        if (cfg.prefer_utf8)  wargs.push_back("--prefer-utf8");
        if (!cfg.skip_file.empty()) {
            wargs.push_back("--skip-file");
            wargs.push_back(cfg.skip_file);
        }

        for (int i = 0; i < actual_workers; ++i) {
            if (!spawn_self_worker(wargs, workers[static_cast<size_t>(i)], io_err)) {
                for (int j = 0; j < i; ++j) kill_worker(workers[static_cast<size_t>(j)]);
                writer.abort_cleanup();
                emit_error("Failed spawning worker: " + io_err);
                return 1;
            }
        }

        BoundedFrameQueue queue;
        queue.set_producers(actual_workers);
        std::atomic<bool> pipe_error{false};

        /* Feeder threads: push round-robin shards into each worker's stdin without blocking readers */
        std::vector<std::thread> feeders;
        feeders.reserve(static_cast<size_t>(actual_workers));
        for (int w = 0; w < actual_workers; ++w) {
            feeders.emplace_back([&, w]() {
                IpcWriteHandle wh = workers[static_cast<size_t>(w)].stdin_write;
                for (size_t idx = static_cast<size_t>(w); idx < manifest.size(); idx += static_cast<size_t>(actual_workers)) {
                    if (g_cancelled || pipe_error.load()) break;
                    const auto &m = manifest[idx];
                    PstTaskHeader th {};
                    th.seq_id = m.seq_id;
                    th.d_id = m.d_id;
                    th.base_path_len = static_cast<uint16_t>(m.base_path.size());
                    if (!ipc_write_exact(wh, &th, sizeof(th)) ||
                        (th.base_path_len > 0 && !ipc_write_exact(wh, m.base_path.data(), th.base_path_len))) {
                        break;
                    }
                }
                PstTaskHeader end_th {};
                end_th.seq_id = PST_TASK_SENTINEL;
                (void)ipc_write_exact(wh, &end_th, sizeof(end_th));
                close_write_handle(workers[static_cast<size_t>(w)].stdin_write);
            });
        }

        /* Reader threads: pull compressed frames from each worker's stdout into bounded queue */
        std::vector<std::thread> readers;
        readers.reserve(static_cast<size_t>(actual_workers));
        for (int w = 0; w < actual_workers; ++w) {
            readers.emplace_back([&, w]() {
                IpcReadHandle rh = workers[static_cast<size_t>(w)].stdout_read;
                while (!g_cancelled && !pipe_error.load()) {
                    CompletedFrame f;
                    if (!ipc_read_exact(rh, &f.hdr, sizeof(f.hdr))) {
                        break; /* EOF or broken pipe */
                    }
                    if (f.hdr.magic != PST_FRAME_MAGIC) {
                        pipe_error.store(true);
                        break;
                    }
                    if (f.hdr.status == PST_FRAME_OK) {
                        f.arcname.resize(f.hdr.path_len);
                        if (f.hdr.path_len > 0 && !ipc_read_exact(rh, f.arcname.data(), f.hdr.path_len)) {
                            pipe_error.store(true);
                            break;
                        }
                        f.payload.resize(static_cast<size_t>(f.hdr.comp_size));
                        if (f.hdr.comp_size > 0 && !ipc_read_exact(rh, f.payload.data(), static_cast<size_t>(f.hdr.comp_size))) {
                            pipe_error.store(true);
                            break;
                        }
                    }
                    queue.push(std::move(f));
                }
                queue.mark_producer_done();
            });
        }

        /* Consumer loop on main thread: writes compressed entries directly to ZIP64 writer */
        std::map<uint32_t, CompletedFrame> reorder_map;
        uint32_t next_ordered_seq = 0;

        auto write_frame = [&](const CompletedFrame &cf) -> bool {
            if (cf.hdr.status == PST_FRAME_OK) {
                if (!writer.add_entry(cf.arcname, cf.hdr.mtime, cf.hdr.method, cf.hdr.crc32,
                                      cf.hdr.orig_size, cf.payload.data(), cf.hdr.comp_size, io_err)) {
                    return false;
                }
                items_written++;
                total_raw_bytes += cf.hdr.orig_size;
                last_file = cf.arcname;
            } else {
                items_skipped++;
            }
            return true;
        };

        CompletedFrame frame;
        while (queue.pop(frame)) {
            if (g_cancelled) {
                queue.abort();
                break;
            }
            if (cfg.ordered) {
                reorder_map.emplace(frame.hdr.seq_id, std::move(frame));
                while (!reorder_map.empty() && reorder_map.begin()->first == next_ordered_seq) {
                    if (!write_frame(reorder_map.begin()->second)) {
                        failed = true;
                        queue.abort();
                        break;
                    }
                    reorder_map.erase(reorder_map.begin());
                    next_ordered_seq++;
                }
                if (failed) break;
            } else {
                if (!write_frame(frame)) {
                    failed = true;
                    queue.abort();
                    break;
                }
            }

            auto now = std::chrono::steady_clock::now();
            if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_report).count() >= 250) {
                double elapsed = std::chrono::duration<double>(now - t_start).count();
                emit_progress_json(items_written, items_skipped, total_items, total_raw_bytes,
                                   writer.total_zip_bytes(), writer.current_part(), last_file, elapsed);
                last_report = now;
            }
        }

        /* Flush any remaining ordered frames if not failed/cancelled */
        if (!failed && !g_cancelled && cfg.ordered) {
            for (const auto &kv : reorder_map) {
                if (!write_frame(kv.second)) {
                    failed = true;
                    break;
                }
            }
        }

        if (g_cancelled || failed || pipe_error.load()) {
            queue.abort();
            for (auto &w : workers) kill_worker(w);
        }

        for (auto &t : feeders) if (t.joinable()) t.join();
        for (auto &t : readers) if (t.joinable()) t.join();

        int bad_worker_code = 0;
        if (!g_cancelled && !failed) {
            for (auto &w : workers) {
                int rc = wait_worker(w);
                if (rc != 0) bad_worker_code = rc;
            }
        }

        if (pipe_error.load() && !failed) {
            failed = true;
            io_err = "IPC framing error reading from worker process";
        }
        if (bad_worker_code != 0 && !failed && !g_cancelled) {
            failed = true;
            io_err = "Worker process exited abnormally with code " + std::to_string(bad_worker_code);
        }
        if (!failed && !g_cancelled && (items_written + items_skipped) != total_items) {
            failed = true;
            io_err = "Accounting mismatch: expected " + std::to_string(total_items) +
                     " items, processed " + std::to_string(items_written + items_skipped);
        }
    }

    if (g_cancelled) {
        writer.abort_cleanup();
        emit_json("{\"type\":\"cancelled\"}");
        return 130;
    }

    if (failed) {
        writer.abort_cleanup();
        emit_error(io_err.empty() ? "Conversion failed" : io_err);
        return 1;
    }

    if (!writer.finish(io_err)) {
        writer.abort_cleanup();
        emit_error(io_err);
        return 1;
    }

    auto t_end = std::chrono::steady_clock::now();
    double elapsed = std::chrono::duration<double>(t_end - t_start).count();
    emit_progress_json(items_written, items_skipped, total_items, total_raw_bytes,
                       writer.total_zip_bytes(), writer.current_part(), last_file, elapsed);

    char done_buf[384];
    snprintf(done_buf, sizeof(done_buf),
             "{\"type\":\"done\",\"parts\":%d,\"items_written\":%" PRIu64
             ",\"items_skipped\":%" PRIu64 ",\"raw_bytes\":%" PRIu64
             ",\"zip_bytes\":%" PRIu64 ",\"elapsed_sec\":%.2f}",
             writer.completed_parts(), items_written, items_skipped + pre_skipped,
             total_raw_bytes, writer.total_zip_bytes(), elapsed);
    emit_json(done_buf);
    return 0;
}
