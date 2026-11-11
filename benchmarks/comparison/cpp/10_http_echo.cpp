// HTTP Echo Benchmark
// Port of the Seen reference benchmarks/production/10_http_echo.seen.
// Parameters: n = 20,000,000 requests. Each response is built as
// header prefix + echoed body + suffix appended into a reused std::string
// that is cleared per request. checksum += len + byte at (i % len).
// Single-shot protocol: one `Checksum:` line, no timing, no warmup.
// Differences from Seen: Seen's StringBuilder.toString() materializes a fresh
// contiguous string per request and releases it afterwards. In C++ the reused
// std::string buffer already is the contiguous string, so no extra
// per-request copy/allocation is made here.
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <string>

static int64_t benchmark_http(int64_t n) {
    const std::string test_data = "{\"user\":\"test\",\"action\":\"ping\",\"timestamp\":1234567890}";
    const std::string prefix =
        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nServer: Seen/1.0\r\n\r\n{\"echo\":\"";
    const std::string middle = "\",\"seq\":";
    const std::string suffix = "}";
    std::string sb;
    int64_t checksum = 0;
    for (int64_t i = 0; i < n; i++) {
        sb.clear();
        sb.append(prefix);
        sb.append(test_data);
        sb.append(middle);
        char num[24];
        const auto res = std::to_chars(num, num + sizeof(num), i);
        sb.append(num, static_cast<size_t>(res.ptr - num));
        sb.append(suffix);
        const int64_t len = static_cast<int64_t>(sb.size());
        checksum += len + static_cast<unsigned char>(sb[i % len]);
    }
    return checksum;
}

int main() {
    const int64_t n = 20000000;
    std::printf("Checksum: %lld\n", static_cast<long long>(benchmark_http(n)));
    return 0;
}
