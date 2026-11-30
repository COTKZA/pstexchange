#ifndef PSTSTREAM_ZIP64_WRITER_H
#define PSTSTREAM_ZIP64_WRITER_H

#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

struct ZipPartSummary {
    int part_num = 0;
    std::string filename;
    uint64_t entries = 0;
    uint64_t raw_bytes = 0;
    uint64_t zip_bytes = 0;
};

/*
 * High-speed sequential Split ZIP64 Writer.
 * - Uses an 8 MB write buffer (no per-entry fseek/ftell flushes).
 * - Accepts pre-compressed DEFLATE (method 8) or STORE (method 0) payloads with CRC-32.
 * - Atomically renames *.zip.partial -> *.zip when each part finishes.
 * - Full ZIP64 support (> 4 GiB parts, > 65,535 entries per part, UTF-8 names).
 */
class Zip64SplitWriter {
public:
    using PartDoneCallback = std::function<void(const ZipPartSummary &)>;

    Zip64SplitWriter(std::string output_dir,
                     std::string base_name,
                     uint64_t max_part_bytes,
                     int start_part = 1,
                     PartDoneCallback on_part_done = nullptr);
    ~Zip64SplitWriter();

    Zip64SplitWriter(const Zip64SplitWriter &) = delete;
    Zip64SplitWriter &operator=(const Zip64SplitWriter &) = delete;

    bool add_entry(const std::string &arcname,
                   int64_t mtime_unix,
                   uint16_t method,
                   uint32_t crc32,
                   uint64_t orig_size,
                   const uint8_t *payload,
                   uint64_t comp_size,
                   std::string &err_out);

    bool finish(std::string &err_out);
    void abort_cleanup();

    int current_part() const { return current_part_num_; }
    uint64_t total_zip_bytes() const { return completed_zip_bytes_ + write_offset_; }
    int completed_parts() const { return static_cast<int>(summaries_.size()); }
    const std::vector<ZipPartSummary> &summaries() const { return summaries_; }

private:
    struct CdRecord {
        std::string name;
        uint16_t method;
        uint16_t dos_time;
        uint16_t dos_date;
        uint32_t crc32;
        uint64_t comp_size;
        uint64_t orig_size;
        uint64_t local_header_offset;
    };

    bool open_next_part(std::string &err_out);
    bool close_current_part(std::string &err_out);
    bool write_raw(const void *data, size_t n, std::string &err_out);

    static void unix_to_dos(int64_t unix_ts, uint16_t &dos_time, uint16_t &dos_date);
    static uint64_t projected_cd_entry_size(size_t name_len);

    std::string output_dir_;
    std::string base_name_;
    uint64_t max_part_bytes_;
    int next_part_num_;
    int current_part_num_ = 0;
    PartDoneCallback on_part_done_;

    FILE *fp_ = nullptr;
    std::vector<char> io_buf_;
    std::string partial_path_;
    std::string final_name_;
    std::string final_path_;

    uint64_t write_offset_ = 0;
    uint64_t cd_projected_bytes_ = 0;
    uint64_t part_raw_bytes_ = 0;
    uint64_t completed_zip_bytes_ = 0;
    std::vector<CdRecord> records_;
    std::vector<ZipPartSummary> summaries_;
};

#endif /* PSTSTREAM_ZIP64_WRITER_H */
