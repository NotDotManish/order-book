#pragma once

#include "lob/types.hpp"

#include <string_view>

namespace lob {

// Hand-written order files, one message per line:
//
//   type,id,side,price,qty[,ts]
//
//   type   L | LIMIT | M | MARKET | C | CANCEL | R | REDUCE   (case-insensitive)
//   side   B | BUY | S | SELL                    (ignored for CANCEL, REDUCE)
//   price  integer ticks                         (ignored for MARKET, CANCEL, REDUCE)
//   qty    integer; may be <= 0 so the engine can reject it (ignored for CANCEL;
//          for REDUCE it is the amount to remove)
//   ts     optional source timestamp in ns
//
// Fields a type ignores may be empty or omitted ("C,5", "R,5,,,3" and "M,9,S,,50" are valid).
// Blank lines, lines starting with '#', and a header line whose first field is
// "type" are skipped. Surrounding spaces and a trailing '\r' are ignored.

enum class CsvLineKind { Order, Skip, Error };

struct CsvLine {
    CsvLineKind kind = CsvLineKind::Skip;
    OrderMsg msg{};
    std::string_view error{}; // static message when kind == Error
};

// Parses one line. Does not allocate.
[[nodiscard]] CsvLine parse_csv_order(std::string_view line) noexcept;

} // namespace lob
