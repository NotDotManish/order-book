#include "lob/csv_parser.hpp"

#include <gtest/gtest.h>

namespace lob {
namespace {

OrderMsg ok(std::string_view line) {
    const CsvLine r = parse_csv_order(line);
    EXPECT_EQ(r.kind, CsvLineKind::Order) << line << " -> " << r.error;
    return r.msg;
}

void expect_kind(std::string_view line, CsvLineKind kind) {
    EXPECT_EQ(parse_csv_order(line).kind, kind) << line;
}

TEST(CsvParser, Limit) {
    EXPECT_EQ(ok("L,1,B,10050,100"), OrderMsg::limit(1, Side::Buy, 10050, 100));
    EXPECT_EQ(ok("limit,2,sell,99,5,123"), OrderMsg::limit(2, Side::Sell, 99, 5, 123));
}

TEST(CsvParser, Market) {
    EXPECT_EQ(ok("M,9,S,,50"), OrderMsg::market(9, Side::Sell, 50));
    EXPECT_EQ(ok("MARKET,9,B,0,50,7"), OrderMsg::market(9, Side::Buy, 50, 7));
}

TEST(CsvParser, Cancel) {
    EXPECT_EQ(ok("C,5"), OrderMsg::cancel(5));
    EXPECT_EQ(ok("  c , 5 ,,, "), OrderMsg::cancel(5));
    EXPECT_EQ(ok("CANCEL,5,,,,99"), OrderMsg::cancel(5, 99));
}

TEST(CsvParser, Reduce) {
    EXPECT_EQ(ok("R,5,,,3"), OrderMsg::reduce(5, 3));
    EXPECT_EQ(ok("reduce,5,B,100,3,77"), OrderMsg::reduce(5, 3, 77));
    expect_kind("R,5", CsvLineKind::Error); // amount required
}

TEST(CsvParser, WhitespaceAndCrlf) {
    EXPECT_EQ(ok(" L , 1 , B , 100 , 5 \r"), OrderMsg::limit(1, Side::Buy, 100, 5));
}

TEST(CsvParser, NonPositiveQtyParsesSoEngineCanReject) {
    EXPECT_EQ(ok("L,1,B,100,-3").qty, -3);
    EXPECT_EQ(ok("L,1,B,100,0").qty, 0);
}

TEST(CsvParser, SkippedLines) {
    expect_kind("", CsvLineKind::Skip);
    expect_kind("   \r", CsvLineKind::Skip);
    expect_kind("# comment", CsvLineKind::Skip);
    expect_kind("type,id,side,price,qty", CsvLineKind::Skip);
}

TEST(CsvParser, Errors) {
    expect_kind("X,1,B,100,5", CsvLineKind::Error);                  // unknown type
    expect_kind("L,,B,100,5", CsvLineKind::Error);                   // missing id
    expect_kind("L,-1,B,100,5", CsvLineKind::Error);                 // negative id
    expect_kind("L,1,Q,100,5", CsvLineKind::Error);                  // bad side
    expect_kind("L,1,B,,5", CsvLineKind::Error);                     // limit without price
    expect_kind("L,1,B,12abc,5", CsvLineKind::Error);                // trailing junk
    expect_kind("L,1,B,100", CsvLineKind::Error);                    // missing qty
    expect_kind("L,1,B,100,5,1,2", CsvLineKind::Error);              // too many fields
    expect_kind("L,1,B,100,5,x", CsvLineKind::Error);                // bad timestamp
    expect_kind("C", CsvLineKind::Error);                            // cancel without id
    expect_kind("L,99999999999999999999,B,1,1", CsvLineKind::Error); // id overflow
    EXPECT_FALSE(parse_csv_order("X,1").error.empty());
}

} // namespace
} // namespace lob
