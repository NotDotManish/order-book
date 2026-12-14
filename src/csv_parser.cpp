#include "lob/csv_parser.hpp"

#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <optional>
#include <system_error>

namespace lob {

namespace {

constexpr std::size_t kMaxFields = 6;

std::string_view trim(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) {
        s.remove_suffix(1);
    }
    return s;
}

bool iequals(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::toupper(static_cast<unsigned char>(a[i])) !=
            std::toupper(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

template <class Int>
std::optional<Int> parse_int(std::string_view s) noexcept {
    Int v{};
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc{} || end != s.data() + s.size() || s.empty()) {
        return std::nullopt;
    }
    return v;
}

std::optional<MsgType> parse_type(std::string_view s) noexcept {
    if (iequals(s, "L") || iequals(s, "LIMIT")) {
        return MsgType::Limit;
    }
    if (iequals(s, "M") || iequals(s, "MARKET")) {
        return MsgType::Market;
    }
    if (iequals(s, "C") || iequals(s, "CANCEL")) {
        return MsgType::Cancel;
    }
    if (iequals(s, "R") || iequals(s, "REDUCE")) {
        return MsgType::Reduce;
    }
    return std::nullopt;
}

std::optional<Side> parse_side(std::string_view s) noexcept {
    if (iequals(s, "B") || iequals(s, "BUY")) {
        return Side::Buy;
    }
    if (iequals(s, "S") || iequals(s, "SELL")) {
        return Side::Sell;
    }
    return std::nullopt;
}

CsvLine error(std::string_view why) noexcept {
    return {CsvLineKind::Error, {}, why};
}

} // namespace

CsvLine parse_csv_order(std::string_view line) noexcept {
    line = trim(line);
    if (line.empty() || line.front() == '#') {
        return {};
    }

    // Split on commas into at most kMaxFields trimmed fields.
    std::array<std::string_view, kMaxFields> f{};
    std::size_t n = 0;
    while (true) {
        const std::size_t comma = line.find(',');
        if (n == kMaxFields) {
            return error("too many fields (expected type,id,side,price,qty[,ts])");
        }
        f[n++] = trim(line.substr(0, comma));
        if (comma == std::string_view::npos) {
            break;
        }
        line.remove_prefix(comma + 1);
    }

    if (iequals(f[0], "type")) {
        return {}; // header row
    }
    const auto type = parse_type(f[0]);
    if (!type) {
        return error("unknown type (expected L, M, C or R)");
    }
    const auto id = parse_int<OrderId>(f[1]);
    if (!id) {
        return error("missing or invalid order id");
    }
    Timestamp ts = 0;
    if (!f[5].empty()) {
        const auto t = parse_int<Timestamp>(f[5]);
        if (!t) {
            return error("invalid timestamp");
        }
        ts = *t;
    }

    if (*type == MsgType::Cancel) {
        return {CsvLineKind::Order, OrderMsg::cancel(*id, ts), {}};
    }
    if (*type == MsgType::Reduce) {
        const auto by = parse_int<Qty>(f[4]);
        if (!by) {
            return error("missing or invalid quantity for reduce");
        }
        return {CsvLineKind::Order, OrderMsg::reduce(*id, *by, ts), {}};
    }

    const auto side = parse_side(f[2]);
    if (!side) {
        return error("missing or invalid side (expected B or S)");
    }
    const auto qty = parse_int<Qty>(f[4]);
    if (!qty) {
        return error("missing or invalid quantity");
    }
    if (*type == MsgType::Market) {
        return {CsvLineKind::Order, OrderMsg::market(*id, *side, *qty, ts), {}};
    }
    const auto price = parse_int<Price>(f[3]);
    if (!price) {
        return error("missing or invalid price for limit order");
    }
    return {CsvLineKind::Order, OrderMsg::limit(*id, *side, *price, *qty, ts), {}};
}

} // namespace lob
