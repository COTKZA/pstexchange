#include "coordinator.h"
#include "membuf.h"
#include "proc_win_posix.h"
#include "win_utf8.h"
#include "worker.h"
#include "zip64_writer.h"

#include "libdeflate.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
#include <shellapi.h>
#endif

#define PSTSTREAM_VERSION "1.0.0"

namespace {

void print_usage() {
    fprintf(stderr,
            "pststream v%s - High-speed streaming PST to Split ZIP64 converter\n"
            "Usage:\n"
            "  pststream --input <file.pst> --output-dir <dir> [options]\n\n"
            "Options:\n"
            "  --input <path>           Input Outlook PST file\n"
            "  --output-dir <dir>       Output directory for split ZIP64 parts\n"
            "  --base-name <name>       Base filename for ZIP parts (default: PST stem)\n"
            "  --max-part-bytes <n>     Max bytes per ZIP part (default: 10737418240 = 10 GiB)\n"
            "  --level <0..12>          Compression level (0=Store, 1=Fast [default], 6=Balanced)\n"
            "  --workers <N>            Worker process count (0=auto, default: 0)\n"
            "  --skip-file <path>       File listing UTF-8 arcnames to skip (for Resume)\n"
            "  --start-part <N>         Starting part number (default: 1)\n"
            "  --include-deleted        Include Deleted Items folder\n"
            "  --no-rtf                 Do not attach rtf-body.rtf\n"
            "  --prefer-utf8            Prefer UTF-8 body encoding\n"
            "  --ordered                Write ZIP entries strictly in manifest order\n"
            "  --self-test <temp_dir>   Run internal unit tests (Base64, libdeflate, ZIP64)\n"
            "  --version                Print version info\n",
            PSTSTREAM_VERSION);
}

int run_self_test(const std::string &test_dir) {
    /* 1. Test MemBuf + Base64 */
    MemBuf mb {};
    mb_init(&mb, 64);
    const char *sample = "Hello PSTStream! ภาษาไทย UTF-8 Base64 Check 012345678901234567890123456789";
    mb_append_base64(&mb, reinterpret_cast<const uint8_t *>(sample), strlen(sample));
    if (mb.oom || mb.len == 0) {
        fprintf(stderr, "SELF-TEST FAIL: MemBuf/Base64\n");
        mb_free(&mb);
        return 1;
    }

    /* 2. Test libdeflate compress + decompress + CRC-32 */
    std::string payload;
    for (int i = 0; i < 200; ++i) {
        payload += "From: sender@example.com\nSubject: ทดสอบภาษาไทย\n\nBody line repeating for compression.\n";
    }
    uint32_t crc = libdeflate_crc32(0, payload.data(), payload.size());
    libdeflate_compressor *comp = libdeflate_alloc_compressor(1);
    libdeflate_decompressor *decomp = libdeflate_alloc_decompressor();
    std::vector<uint8_t> cbuf(payload.size());
    size_t csz = libdeflate_deflate_compress(comp, payload.data(), payload.size(), cbuf.data(), payload.size() - 1);
    if (csz == 0 || csz >= payload.size()) {
        fprintf(stderr, "SELF-TEST FAIL: libdeflate compress\n");
        return 2;
    }
    std::vector<uint8_t> dbuf(payload.size());
    if (libdeflate_deflate_decompress(decomp, cbuf.data(), csz, dbuf.data(), dbuf.size(), nullptr) != LIBDEFLATE_SUCCESS ||
        memcmp(dbuf.data(), payload.data(), payload.size()) != 0) {
        fprintf(stderr, "SELF-TEST FAIL: libdeflate decompress mismatch\n");
        return 3;
    }

    /* 3. Test Split ZIP64 Writer (force split into multiple parts with UTF-8/Thai paths) */
    std::string err;
    Zip64SplitWriter zw(test_dir, "selftest", 1200, 1);
    for (int i = 1; i <= 5; ++i) {
        std::string name = "กล่องขาเข้า/อีเมล_" + std::to_string(i) + ".eml";
        uint16_t method = (i % 2 == 0) ? 0 : 8;
        const uint8_t *data = (method == 8) ? cbuf.data() : reinterpret_cast<const uint8_t *>(payload.data());
        uint64_t dsz = (method == 8) ? csz : payload.size();
        if (!zw.add_entry(name, 1735689600, method, crc, payload.size(), data, dsz, err)) {
            fprintf(stderr, "SELF-TEST FAIL: zip64 add_entry: %s\n", err.c_str());
            return 4;
        }
    }
    if (!zw.finish(err)) {
        fprintf(stderr, "SELF-TEST FAIL: zip64 finish: %s\n", err.c_str());
        return 5;
    }
    if (zw.completed_parts() < 2) {
        fprintf(stderr, "SELF-TEST FAIL: expected >= 2 parts, got %d\n", zw.completed_parts());
        return 6;
    }

    libdeflate_free_compressor(comp);
    libdeflate_free_decompressor(decomp);
    mb_free(&mb);
    fprintf(stdout, "SELF-TEST OK: parts=%d cpu=%d\n", zw.completed_parts(), get_cpu_count());
    return 0;
}

std::vector<std::string> get_utf8_args(int argc, char **argv) {
    std::vector<std::string> out;
#ifdef _WIN32
    int wargc = 0;
    LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv && wargc > 0) {
        out.reserve(static_cast<size_t>(wargc));
        for (int i = 0; i < wargc; ++i) {
            char *u = pst_wide_to_utf8(wargv[i]);
            out.emplace_back(u ? u : "");
            free(u);
        }
        LocalFree(wargv);
        return out;
    }
#endif
    out.reserve(static_cast<size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        out.emplace_back(argv[i]);
    }
    return out;
}

} /* namespace */

int main(int argc, char **argv) {
    std::vector<std::string> args = get_utf8_args(argc, argv);

    bool is_worker = false;
    CoordinatorConfig coord {};
    WorkerConfig worker {};

    for (size_t i = 1; i < args.size(); ++i) {
        const std::string &a = args[i];
        auto need_val = [&](const char *flag) -> std::string {
            if (i + 1 >= args.size()) {
                fprintf(stderr, "Missing value for %s\n", flag);
                exit(2);
            }
            return args[++i];
        };

        if (a == "--version" || a == "-V") {
            printf("pststream %s (libpst 0.6.76 + libdeflate %s, cpus=%d)\n",
                   PSTSTREAM_VERSION, LIBDEFLATE_VERSION_STRING, get_cpu_count());
            return 0;
        } else if (a == "--help" || a == "-h") {
            print_usage();
            return 0;
        } else if (a == "--self-test") {
            return run_self_test(need_val("--self-test"));
        } else if (a == "--worker") {
            is_worker = true;
        } else if (a == "--input") {
            std::string v = need_val("--input");
            coord.input_pst = v;
            worker.input_pst = v;
        } else if (a == "--output-dir") {
            coord.output_dir = need_val("--output-dir");
        } else if (a == "--base-name") {
            coord.base_name = need_val("--base-name");
        } else if (a == "--max-part-bytes") {
            coord.max_part_bytes = strtoull(need_val("--max-part-bytes").c_str(), nullptr, 10);
        } else if (a == "--level") {
            int lv = atoi(need_val("--level").c_str());
            coord.level = lv;
            worker.level = lv;
        } else if (a == "--workers") {
            coord.workers = atoi(need_val("--workers").c_str());
        } else if (a == "--skip-file") {
            std::string v = need_val("--skip-file");
            coord.skip_file = v;
            worker.skip_file = v;
        } else if (a == "--start-part") {
            coord.start_part = atoi(need_val("--start-part").c_str());
        } else if (a == "--include-deleted") {
            coord.include_deleted = 1;
        } else if (a == "--no-rtf") {
            coord.save_rtf = 0;
            worker.save_rtf = 0;
        } else if (a == "--prefer-utf8") {
            coord.prefer_utf8 = 1;
            worker.prefer_utf8 = 1;
        } else if (a == "--ordered") {
            coord.ordered = 1;
        } else {
            fprintf(stderr, "Unknown argument: %s\n", a.c_str());
            print_usage();
            return 2;
        }
    }

    if (is_worker) {
        if (worker.input_pst.empty()) return 2;
        return run_worker_mode(worker);
    }

    if (coord.input_pst.empty() || coord.output_dir.empty()) {
        print_usage();
        return 2;
    }
    return run_coordinator_mode(coord);
}
