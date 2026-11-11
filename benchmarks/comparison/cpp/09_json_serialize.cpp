// JSON Serialization Benchmark
// Port of the Seen reference benchmarks/production/09_json_serialize.seen.
// Parameters: n = 5,000,000 objects, serialized one at a time into a reused
// std::string that is cleared per object. Object i has id = i,
// name = "Object<i>", value = i * 0.125 (exact in binary) written with
// exactly 6 fractional digits, active = (i is even), and five fixed tags.
// Integers and the float are formatted with std::to_chars (C++17 <charconv>).
// checksum += len + byte at (i % len) for every object.
// Single-shot protocol: one `Checksum:` line, no timing, no warmup.
// Differences from Seen: Seen's StringBuilder.toString() materializes a fresh
// contiguous string per object and releases it afterwards. In C++ the reused
// std::string buffer already is the contiguous string, so no extra
// per-object copy/allocation is made here.
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <string>

static void append_int(std::string& sb, int64_t value) {
    char buf[24];
    const auto res = std::to_chars(buf, buf + sizeof(buf), value);
    sb.append(buf, res.ptr);
}

static void append_float(std::string& sb, double value) {
    char buf[64];
    const auto res = std::to_chars(buf, buf + sizeof(buf), value, std::chars_format::fixed, 6);
    sb.append(buf, res.ptr);
}

static void serialize_into(std::string& sb, int64_t id, double value, int64_t active,
                           const std::string& tags_json) {
    sb.append("{\"id\":");
    append_int(sb, id);
    sb.append(",\"name\":\"Object");
    append_int(sb, id);
    sb.append("\",\"value\":");
    append_float(sb, value);
    if (active != 0) {
        sb.append(",\"active\":true,\"tags\":[");
    } else {
        sb.append(",\"active\":false,\"tags\":[");
    }
    sb.append(tags_json);
    sb.append("]}");
}

static int64_t benchmark_json(int64_t n) {
    const std::string tags_json = "\"tag1\",\"tag2\",\"tag3\",\"tag4\",\"tag5\"";
    std::string sb;
    int64_t checksum = 0;
    for (int64_t i = 0; i < n; i++) {
        sb.clear();
        const int64_t active_val = 1 - (i - (i / 2) * 2);
        const double value = static_cast<double>(i) * 0.125;
        serialize_into(sb, i, value, active_val, tags_json);
        const int64_t len = static_cast<int64_t>(sb.size());
        checksum += len + static_cast<unsigned char>(sb[i % len]);
    }
    return checksum;
}

int main() {
    const int64_t n = 5000000;
    std::printf("Checksum: %lld\n", static_cast<long long>(benchmark_json(n)));
    return 0;
}
