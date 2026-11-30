#ifndef PSTSTREAM_WORKER_H
#define PSTSTREAM_WORKER_H

#include <string>

struct WorkerConfig {
    std::string input_pst;
    std::string skip_file;
    int level = 1;
    int save_rtf = 1;
    int prefer_utf8 = 0;
};

int run_worker_mode(const WorkerConfig &cfg);

#endif /* PSTSTREAM_WORKER_H */
