#include "zip64_writer.h"
#include "win_utf8.h"

#include <cstring>
#include <ctime>

namespace {

constexpr size_t kWriteBufferBytes = 8 * 1024 * 1024;
constexpr uint32_t kZip32Max = 0xFFFFFFFFu;
constexpr uint16_t kZip16Max = 0xFFFFu;
constexpr uint16_t kFlagUtf8 = 0x0800u;

/* Worst-case EOCD block: ZIP64 EOCD (56) + ZIP64 Locator (20) + Standard EOCD (22) = 98 bytes */
constexpr uint64_t kEocdTotalBytes = 56 + 20 + 22;

inline void put_u16(uint8_t *p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

inline void put_u32(uint8_t *p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

inline void put_u64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFu);
    }
}

inline std::string join_path(const std::string &dir, const std::string &name) {
    if (dir.empty()) return name;
    char back = dir.back();
    if (back == '/' || back == '\\') return dir + name;
#ifdef _WIN32
    return dir + "\\" + name;
#else
    return dir + "/" + name;
#endif
}

} /* namespace */

Zip64SplitWriter::Zip64SplitWriter(std::string output_dir,
                                   std::string base_name,
                                   uint64_t max_part_bytes,
                                   int start_part,
                                   PartDoneCallback on_part_done)
    : output_dir_(std::move(output_dir)),
      base_name_(std::move(base_name)),
      max_part_bytes_(max_part_bytes),
      next_part_num_(start_part < 1 ? 1 : start_part),
      on_part_done_(std::move(on_part_done)),
      io_buf_(kWriteBufferBytes) {}

Zip64SplitWriter::~Zip64SplitWriter() {
    if (fp_) {
        fclose(fp_);
        fp_ = nullptr;
    }
}

void Zip64SplitWriter::unix_to_dos(int64_t unix_ts, uint16_t &dos_time, uint16_t &dos_date) {
    time_t t = static_cast<time_t>(unix_ts);
    struct tm tm_val {};
#ifdef _WIN32
    struct tm *p = gmtime(&t);
    if (p) tm_val = *p;
#else
    gmtime_r(&t, &tm_val);
#endif
    int year = tm_val.tm_year + 1900;
    int mon = tm_val.tm_mon + 1;
    int day = tm_val.tm_mday;
    int hour = tm_val.tm_hour;
    int min = tm_val.tm_min;
    int sec = tm_val.tm_sec;

    if (year < 1980) {
        year = 1980; mon = 1; day = 1; hour = 0; min = 0; sec = 0;
    } else if (year > 2107) {
        year = 2107; mon = 12; day = 31; hour = 23; min = 59; sec = 58;
    }

    dos_time = static_cast<uint16_t>(((hour & 0x1F) << 11) | ((min & 0x3F) << 5) | ((sec / 2) & 0x1F));
    dos_date = static_cast<uint16_t>((((year - 1980) & 0x7F) << 9) | ((mon & 0x0F) << 5) | (day & 0x1F));
}

uint64_t Zip64SplitWriter::projected_cd_entry_size(size_t name_len) {
    /* Central Dir header (46) + filename + worst-case ZIP64 extra field (4 + 24 = 28) */
    return 46 + name_len + 28;
}

bool Zip64SplitWriter::write_raw(const void *data, size_t n, std::string &err_out) {
    if (n == 0) return true;
    if (fwrite(data, 1, n, fp_) != n) {
        err_out = "Failed writing to ZIP part: " + partial_path_;
        return false;
    }
    write_offset_ += n;
    return true;
}

bool Zip64SplitWriter::open_next_part(std::string &err_out) {
    if (pst_utf8_mkdir_p(output_dir_.c_str()) != 0) {
        err_out = "Failed creating output directory: " + output_dir_;
        return false;
    }
    current_part_num_ = next_part_num_++;
    final_name_ = base_name_ + "_part" + std::to_string(current_part_num_) + ".zip";
    final_path_ = join_path(output_dir_, final_name_);
    partial_path_ = final_path_ + ".partial";

    fp_ = pst_utf8_fopen(partial_path_.c_str(), "wb");
    if (!fp_) {
        err_out = "Cannot open ZIP part for writing: " + partial_path_;
        return false;
    }
    setvbuf(fp_, io_buf_.data(), _IOFBF, io_buf_.size());

    write_offset_ = 0;
    cd_projected_bytes_ = 0;
    part_raw_bytes_ = 0;
    records_.clear();
    return true;
}

bool Zip64SplitWriter::add_entry(const std::string &arcname,
                                 int64_t mtime_unix,
                                 uint16_t method,
                                 uint32_t crc32,
                                 uint64_t orig_size,
                                 const uint8_t *payload,
                                 uint64_t comp_size,
                                 std::string &err_out) {
    if (!fp_) {
        if (!open_next_part(err_out)) return false;
    }

    const size_t name_len = arcname.size();
    const bool local_zip64 = (orig_size >= kZip32Max || comp_size >= kZip32Max);
    const size_t local_extra_len = local_zip64 ? 20 : 0; /* header(4) + orig(8) + comp(8) */
    const uint64_t local_total = 30 + name_len + local_extra_len + comp_size;
    const uint64_t entry_cd = projected_cd_entry_size(name_len);

    if (max_part_bytes_ > 0 && !records_.empty()) {
        uint64_t projected = write_offset_ + local_total + cd_projected_bytes_ + entry_cd + kEocdTotalBytes;
        if (projected > max_part_bytes_) {
            if (!close_current_part(err_out)) return false;
            if (!open_next_part(err_out)) return false;
        }
    }

    uint16_t dos_time = 0, dos_date = 0;
    unix_to_dos(mtime_unix, dos_time, dos_date);

    const uint64_t header_offset = write_offset_;

    uint8_t lfh[30];
    put_u32(lfh + 0, 0x04034b50u);                    /* Local file header signature */
    put_u16(lfh + 4, local_zip64 ? 45 : 20);          /* Version needed to extract */
    put_u16(lfh + 6, kFlagUtf8);                      /* UTF-8 filename flag */
    put_u16(lfh + 8, method);                         /* 0 = store, 8 = deflate */
    put_u16(lfh + 10, dos_time);
    put_u16(lfh + 12, dos_date);
    put_u32(lfh + 14, crc32);
    put_u32(lfh + 18, local_zip64 ? kZip32Max : static_cast<uint32_t>(comp_size));
    put_u32(lfh + 22, local_zip64 ? kZip32Max : static_cast<uint32_t>(orig_size));
    put_u16(lfh + 26, static_cast<uint16_t>(name_len));
    put_u16(lfh + 28, static_cast<uint16_t>(local_extra_len));

    if (!write_raw(lfh, sizeof(lfh), err_out)) return false;
    if (!write_raw(arcname.data(), name_len, err_out)) return false;

    if (local_zip64) {
        uint8_t z64[20];
        put_u16(z64 + 0, 0x0001u); /* ZIP64 extended info tag */
        put_u16(z64 + 2, 16);      /* Data size */
        put_u64(z64 + 4, orig_size);
        put_u64(z64 + 12, comp_size);
        if (!write_raw(z64, sizeof(z64), err_out)) return false;
    }

    if (comp_size > 0) {
        if (!write_raw(payload, static_cast<size_t>(comp_size), err_out)) return false;
    }

    records_.push_back(CdRecord{
        arcname,
        method,
        dos_time,
        dos_date,
        crc32,
        comp_size,
        orig_size,
        header_offset,
    });
    cd_projected_bytes_ += entry_cd;
    part_raw_bytes_ += orig_size;
    return true;
}

bool Zip64SplitWriter::close_current_part(std::string &err_out) {
    if (!fp_) return true;

    const uint64_t cd_offset = write_offset_;
    const uint64_t total_entries = records_.size();

    for (const CdRecord &r : records_) {
        bool need_orig64 = (r.orig_size >= kZip32Max);
        bool need_comp64 = (r.comp_size >= kZip32Max);
        bool need_off64  = (r.local_header_offset >= kZip32Max);
        bool need_z64    = (need_orig64 || need_comp64 || need_off64);

        uint8_t extra[28];
        size_t extra_len = 0;
        if (need_z64) {
            size_t payload_pos = 4;
            if (need_orig64) { put_u64(extra + payload_pos, r.orig_size); payload_pos += 8; }
            if (need_comp64) { put_u64(extra + payload_pos, r.comp_size); payload_pos += 8; }
            if (need_off64)  { put_u64(extra + payload_pos, r.local_header_offset); payload_pos += 8; }
            put_u16(extra + 0, 0x0001u);
            put_u16(extra + 2, static_cast<uint16_t>(payload_pos - 4));
            extra_len = payload_pos;
        }

        uint8_t cdh[46];
        put_u32(cdh + 0, 0x02014b50u);                 /* Central file header signature */
        put_u16(cdh + 4, (3u << 8) | (need_z64 ? 45 : 20)); /* Version made by: Unix + spec */
        put_u16(cdh + 6, need_z64 ? 45 : 20);          /* Version needed */
        put_u16(cdh + 8, kFlagUtf8);
        put_u16(cdh + 10, r.method);
        put_u16(cdh + 12, r.dos_time);
        put_u16(cdh + 14, r.dos_date);
        put_u32(cdh + 16, r.crc32);
        put_u32(cdh + 20, need_comp64 ? kZip32Max : static_cast<uint32_t>(r.comp_size));
        put_u32(cdh + 24, need_orig64 ? kZip32Max : static_cast<uint32_t>(r.orig_size));
        put_u16(cdh + 28, static_cast<uint16_t>(r.name.size()));
        put_u16(cdh + 30, static_cast<uint16_t>(extra_len));
        put_u16(cdh + 32, 0);                          /* Comment length */
        put_u16(cdh + 34, 0);                          /* Disk number start */
        put_u16(cdh + 36, 0);                          /* Internal file attrs */
        put_u32(cdh + 38, (0100644u << 16));           /* External file attrs: regular file 0644 */
        put_u32(cdh + 42, need_off64 ? kZip32Max : static_cast<uint32_t>(r.local_header_offset));

        if (!write_raw(cdh, sizeof(cdh), err_out)) return false;
        if (!write_raw(r.name.data(), r.name.size(), err_out)) return false;
        if (extra_len > 0) {
            if (!write_raw(extra, extra_len, err_out)) return false;
        }
    }

    const uint64_t cd_size = write_offset_ - cd_offset;
    const bool need_eocd64 = (total_entries >= kZip16Max || cd_size >= kZip32Max || cd_offset >= kZip32Max);

    if (need_eocd64) {
        const uint64_t eocd64_offset = write_offset_;

        uint8_t eocd64[56];
        put_u32(eocd64 + 0, 0x06064b50u); /* ZIP64 EOCD signature */
        put_u64(eocd64 + 4, 44);          /* Size of remaining ZIP64 EOCD */
        put_u16(eocd64 + 12, (3u << 8) | 45);
        put_u16(eocd64 + 14, 45);
        put_u32(eocd64 + 16, 0);          /* Disk number */
        put_u32(eocd64 + 20, 0);          /* Disk with start of CD */
        put_u64(eocd64 + 24, total_entries);
        put_u64(eocd64 + 32, total_entries);
        put_u64(eocd64 + 40, cd_size);
        put_u64(eocd64 + 48, cd_offset);
        if (!write_raw(eocd64, sizeof(eocd64), err_out)) return false;

        uint8_t loc[20];
        put_u32(loc + 0, 0x07064b50u); /* ZIP64 EOCD Locator signature */
        put_u32(loc + 4, 0);           /* Disk with ZIP64 EOCD */
        put_u64(loc + 8, eocd64_offset);
        put_u32(loc + 16, 1);          /* Total disks */
        if (!write_raw(loc, sizeof(loc), err_out)) return false;
    }

    uint8_t eocd[22];
    put_u32(eocd + 0, 0x06054b50u);
    put_u16(eocd + 4, 0);
    put_u16(eocd + 6, 0);
    put_u16(eocd + 8,  total_entries >= kZip16Max ? kZip16Max : static_cast<uint16_t>(total_entries));
    put_u16(eocd + 10, total_entries >= kZip16Max ? kZip16Max : static_cast<uint16_t>(total_entries));
    put_u32(eocd + 12, cd_size >= kZip32Max ? kZip32Max : static_cast<uint32_t>(cd_size));
    put_u32(eocd + 16, cd_offset >= kZip32Max ? kZip32Max : static_cast<uint32_t>(cd_offset));
    put_u16(eocd + 20, 0);
    if (!write_raw(eocd, sizeof(eocd), err_out)) return false;

    if (fflush(fp_) != 0 || fclose(fp_) != 0) {
        fp_ = nullptr;
        err_out = "Failed flushing/closing ZIP part: " + partial_path_;
        return false;
    }
    fp_ = nullptr;

    if (pst_utf8_rename_atomic(partial_path_.c_str(), final_path_.c_str()) != 0) {
        err_out = "Failed renaming completed ZIP part: " + partial_path_ + " -> " + final_path_;
        return false;
    }

    ZipPartSummary summary;
    summary.part_num = current_part_num_;
    summary.filename = final_name_;
    summary.entries = total_entries;
    summary.raw_bytes = part_raw_bytes_;
    summary.zip_bytes = write_offset_;
    completed_zip_bytes_ += write_offset_;
    write_offset_ = 0;
    summaries_.push_back(summary);
    if (on_part_done_) {
        on_part_done_(summary);
    }
    return true;
}

bool Zip64SplitWriter::finish(std::string &err_out) {
    if (!fp_) return true;
    if (records_.empty()) {
        fclose(fp_);
        fp_ = nullptr;
        pst_utf8_remove(partial_path_.c_str());
        return true;
    }
    return close_current_part(err_out);
}

void Zip64SplitWriter::abort_cleanup() {
    if (fp_) {
        fclose(fp_);
        fp_ = nullptr;
        if (!partial_path_.empty()) {
            pst_utf8_remove(partial_path_.c_str());
        }
    }
}
