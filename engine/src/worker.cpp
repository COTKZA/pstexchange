#include "worker.h"
#include "eml_writer.h"
#include "ipc_protocol.h"
#include "membuf.h"
#include "proc_win_posix.h"
#include "win_utf8.h"

#include "libdeflate.h"
#include "libpst.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

extern "C" void pst_debug_setlevel(int level);

namespace {

constexpr size_t kCompShrinkThreshold = 16 * 1024 * 1024;
constexpr size_t kCompDefaultCap      = 256 * 1024;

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

void build_dptr_map(pst_desc_tree *root, std::unordered_map<uint64_t, pst_desc_tree *> &map) {
    for (pst_desc_tree *d = root; d != nullptr; d = pst_getNextDptr(d)) {
        map[d->d_id] = d;
    }
}

} /* namespace */

int run_worker_mode(const WorkerConfig &cfg) {
    IpcReadHandle  in_h  = kInvalidReadHandle;
    IpcWriteHandle out_h = kInvalidWriteHandle;
    if (!detach_worker_ipc_handles(in_h, out_h)) {
        return 2;
    }

    /* Disable libpst's per-call DEBUG_ENT/DEBUG_RET malloc/strdup overhead! */
    pst_debug_setlevel(99);

    pst_file pf {};
    if (pst_open(&pf, cfg.input_pst.c_str(), nullptr) != 0) {
        close_read_handle(in_h);
        close_write_handle(out_h);
        return 3;
    }
    if (pf.fp) {
        setvbuf(pf.fp, nullptr, _IOFBF, 256 * 1024);
    }
    if (pst_load_index(&pf) != 0) {
        pst_close(&pf);
        close_read_handle(in_h);
        close_write_handle(out_h);
        return 4;
    }
    pst_load_extended_attributes(&pf);

    std::unordered_map<uint64_t, pst_desc_tree *> dptr_map;
    dptr_map.reserve(65536);
    build_dptr_map(pf.d_head, dptr_map);

    std::unordered_set<std::string> skip_set = load_skip_set(cfg.skip_file);

    int level = cfg.level;
    if (level < 0) level = 0;
    if (level > 12) level = 12;

    libdeflate_compressor *comp = (level > 0) ? libdeflate_alloc_compressor(level) : nullptr;
    if (level > 0 && !comp) {
        pst_close(&pf);
        close_read_handle(in_h);
        close_write_handle(out_h);
        return 5;
    }

    MemBuf eml_buf {};
    mb_init(&eml_buf, kCompDefaultCap);
    std::vector<uint8_t> comp_buf(kCompDefaultCap);

    EmlWriterOpts wopts {};
    wopts.save_rtf_body = cfg.save_rtf;
    wopts.prefer_utf8   = cfg.prefer_utf8;

    int exit_code = 0;
    PstTaskHeader task {};
    std::string base_path;

    while (ipc_read_exact(in_h, &task, sizeof(task))) {
        if (task.seq_id == PST_TASK_SENTINEL) {
            break;
        }
        base_path.resize(task.base_path_len);
        if (task.base_path_len > 0 && !ipc_read_exact(in_h, base_path.data(), task.base_path_len)) {
            exit_code = 6;
            break;
        }

        PstFrameHeader frame {};
        frame.magic  = PST_FRAME_MAGIC;
        frame.status = PST_FRAME_SKIPPED;
        frame.seq_id = task.seq_id;

        auto it = dptr_map.find(task.d_id);
        pst_desc_tree *d_ptr = (it != dptr_map.end()) ? it->second : nullptr;

        std::string arcname;
        const uint8_t *payload_ptr = nullptr;

        if (d_ptr && d_ptr->desc) {
            pst_item *item = pst_parse_item(&pf, d_ptr, nullptr);
            if (item) {
                const char *ext = ".eml";
                int64_t mtime = 0;
                int rendered = eml_render_item(&eml_buf, item, &pf, &wopts, &ext, &mtime);
                pst_freeItem(item);

                if (rendered && eml_buf.len > 0) {
                    arcname = base_path + ext;
                    if (!skip_set.empty() && skip_set.count(arcname)) {
                        frame.status = PST_FRAME_SKIPPED;
                    } else {
                        uint32_t crc = libdeflate_crc32(0, eml_buf.data, eml_buf.len);
                        uint16_t method = 0; /* ZIP_STORED */
                        uint64_t comp_size = eml_buf.len;
                        payload_ptr = eml_buf.data;

                        if (comp && eml_buf.len > 1) {
                            if (comp_buf.size() < eml_buf.len) {
                                comp_buf.resize(eml_buf.len);
                            }
                            /* Passing out_avail = orig_len - 1 guarantees compressed < orig or returns 0 (STORE). */
                            size_t csz = libdeflate_deflate_compress(
                                comp, eml_buf.data, eml_buf.len, comp_buf.data(), eml_buf.len - 1);
                            if (csz > 0 && csz < eml_buf.len) {
                                method = 8; /* ZIP_DEFLATED */
                                payload_ptr = comp_buf.data();
                                comp_size = csz;
                            }
                        }

                        frame.status    = PST_FRAME_OK;
                        frame.method    = method;
                        frame.mtime     = mtime;
                        frame.crc32     = crc;
                        frame.orig_size = eml_buf.len;
                        frame.comp_size = comp_size;
                        frame.path_len  = static_cast<uint16_t>(arcname.size());
                    }
                }
            }
        }

        if (!ipc_write_exact(out_h, &frame, sizeof(frame))) {
            exit_code = 7;
            break;
        }
        if (frame.status == PST_FRAME_OK) {
            if (frame.path_len > 0 && !ipc_write_exact(out_h, arcname.data(), frame.path_len)) {
                exit_code = 7;
                break;
            }
            if (frame.comp_size > 0 && !ipc_write_exact(out_h, payload_ptr, static_cast<size_t>(frame.comp_size))) {
                exit_code = 7;
                break;
            }
        }

        if (comp_buf.capacity() > kCompShrinkThreshold) {
            std::vector<uint8_t>(kCompDefaultCap).swap(comp_buf);
        }
    }

    mb_free(&eml_buf);
    if (comp) libdeflate_free_compressor(comp);
    pst_close(&pf);
    close_read_handle(in_h);
    close_write_handle(out_h);
    return exit_code;
}
