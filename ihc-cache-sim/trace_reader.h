#pragma once

#include "ihc.h"
#include <iosfwd>
#include <string>

namespace ihc {

struct TraceRecord {
    Block first = 0;
    Count blocks = 0;
    std::int64_t ignored = 0;
    std::int64_t request_number = 0;
};

TraceRecord parse_trace_line(const std::string& line, Count line_number);
bool read_trace_record(std::istream& input, TraceRecord& record, Count& line_number);
Count parse_unsigned(const std::string& text, const char* name);

} // namespace ihc
