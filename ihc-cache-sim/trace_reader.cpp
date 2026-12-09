#include "trace_reader.h"

#include <charconv>
#include <istream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <system_error>

namespace ihc {
namespace {

template<class T>
T parse_integer(const std::string& text, const char* name) {
    T result{};
    const char* start = text.data();
    const char* end = start + text.size();
    if (start != end && *start == '+') {
        ++start;
        if (start != end && (*start == '+' || *start == '-')) {
            throw std::invalid_argument(std::string("Invalid integer for ") + name + ": " + text);
        }
    }
    const auto parsed = std::from_chars(start, end, result);
    if (start == end || parsed.ec != std::errc{} || parsed.ptr != end) {
        throw std::invalid_argument(std::string("Invalid integer for ") + name + ": " + text);
    }
    return result;
}

} // namespace

Count parse_unsigned(const std::string& text, const char* name) {
    return parse_integer<Count>(text, name);
}

TraceRecord parse_trace_line(const std::string& line, Count line_number) {
    try {
        std::istringstream fields(line);
        std::string a, b, c, d, extra;
        if (!(fields >> a >> b >> c >> d) || (fields >> extra)) {
            throw std::invalid_argument("Expected exactly four integer fields");
        }
        TraceRecord record;
        record.first = parse_unsigned(a, "starting_block");
        record.blocks = parse_unsigned(b, "size_of_blocks");
        record.ignored = parse_integer<std::int64_t>(c, "ignored");
        record.request_number = parse_integer<std::int64_t>(d, "request_number");
        if (!record.blocks || record.blocks - 1 > (std::numeric_limits<Block>::max)() - record.first) {
            throw std::invalid_argument("Nonpositive length or overflowing block range");
        }
        return record;
    } catch (const std::exception& e) {
        throw std::invalid_argument("Trace line " + std::to_string(line_number) + ": " + e.what());
    }
}

bool read_trace_record(std::istream& input, TraceRecord& record, Count& line_number) {
    std::string line;
    if (!std::getline(input, line)) {
        if (input.bad() || !input.eof()) throw std::runtime_error("Trace read error");
        return false;
    }
    if (line_number == (std::numeric_limits<Count>::max)()) throw std::overflow_error("Trace line count overflow");
    ++line_number;
    record = parse_trace_line(line, line_number);
    return true;
}

} // namespace ihc
