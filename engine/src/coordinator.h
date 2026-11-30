#ifndef PSTSTREAM_COORDINATOR_H
#define PSTSTREAM_COORDINATOR_H

#include <cstdint>
#include <string>

struct CoordinatorConfig {
    std::string input_pst;
    std::string output_dir;
    std::string base_name;
    std::string skip_file;
    uint64_t max_part_bytes = 10ULL * 1024 * 1024 * 1024;
    int level = 1;
    int workers = 0;          /* 0 = auto (clamp(cpu_count, 1, 8)) */
    int start_part = 1;
    int save_rtf = 1;
    int prefer_utf8 = 0;
    int include_deleted = 0;
    int ordered = 0;
};

int run_coordinator_mode(const CoordinatorConfig &cfg);

#endif /* PSTSTREAM_COORDINATOR_H */
