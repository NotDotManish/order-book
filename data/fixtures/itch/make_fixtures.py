#!/usr/bin/env python3
"""Writes hand-written Nasdaq TotalView-ITCH 5.0 fixture files.

These are synthetic: every message below is invented for testing and none is
copied from real Nasdaq data, so they can be committed. Layouts follow the
ITCH 5.0 specification. Framing matches Nasdaq's download files: each message
is preceded by a 2-byte big-endian length.

Run from anywhere (standard library only):
    python3 data/fixtures/itch/make_fixtures.py

Prices are ITCH Price(4) integers (4 implied decimals), so 100.00 -> 1000000.
The replay uses these integers directly as ticks.

basic_session_TEST.itch: the same session with only TEST and market-wide
messages, i.e. the expected output of `itch_extract TEST`.

priority_session.itch: symbol PRIO (locate 1) with two executions that visible
price-time priority does not explain (as happens on real days, e.g. when Nasdaq
ranks a queue by order reference number). Matching mode must report them as
priority exceptions, apply them directly and still end with an empty book.

basic_session.itch: symbol TEST (locate 1), with OTHR (locate 2) and unrelated
message types mixed in. Expected TEST book after each step is noted inline; the
final TEST book is:
    bids: ref 2  150 @ 99.99
    asks: ref 7   40 @ 100.02
"""

import os
import struct

HERE = os.path.dirname(os.path.abspath(__file__))


def px(dollars_str):
    """'100.02' -> 1000200 (exact decimal parse, no floats)."""
    whole, _, frac = dollars_str.partition(".")
    return int(whole) * 10000 + int((frac + "0000")[:4])


def sym(s):
    return s.encode("ascii").ljust(8, b" ")


def header(mtype, locate, ts_ns, tracking=0):
    return mtype.encode("ascii") + struct.pack(">HH", locate, tracking) + ts_ns.to_bytes(6, "big")


# --- message builders (offsets/lengths per ITCH 5.0 spec) ----------------------

def S(ts, code):
    return header("S", 0, ts) + code.encode()


def R(ts, locate, stock):
    body = (sym(stock) + b"Q" + b"N" + struct.pack(">I", 100) + b"N" + b"C" + b"Z " + b"P"
            + b"N" + b"N" + b"1" + b"N" + struct.pack(">I", 0) + b"N")
    return header("R", locate, ts) + body


def H(ts, locate, stock, state, reason="    "):
    return header("H", locate, ts) + sym(stock) + state.encode() + b" " + reason.encode()


def Y(ts, locate, stock, action="0"):
    return header("Y", locate, ts) + sym(stock) + action.encode()


def A(ts, locate, ref, side, shares, stock, price):
    return header("A", locate, ts) + struct.pack(">Q", ref) + side.encode() + struct.pack(">I", shares) + sym(stock) + struct.pack(">I", price)


def F(ts, locate, ref, side, shares, stock, price, mpid):
    return (header("F", locate, ts) + struct.pack(">Q", ref) + side.encode()
            + struct.pack(">I", shares) + sym(stock) + struct.pack(">I", price) + mpid.encode())


def E(ts, locate, ref, shares, match):
    return header("E", locate, ts) + struct.pack(">QIQ", ref, shares, match)


def C(ts, locate, ref, shares, match, printable, price):
    return header("C", locate, ts) + struct.pack(">QIQ", ref, shares, match) + printable.encode() + struct.pack(">I", price)


def X(ts, locate, ref, shares):
    return header("X", locate, ts) + struct.pack(">QI", ref, shares)


def D(ts, locate, ref):
    return header("D", locate, ts) + struct.pack(">Q", ref)


def U(ts, locate, old_ref, new_ref, shares, price):
    return header("U", locate, ts) + struct.pack(">QQII", old_ref, new_ref, shares, price)


def P(ts, locate, side, shares, stock, price, match):
    return header("P", locate, ts) + struct.pack(">Q", 0) + side.encode() + struct.pack(">I", shares) + sym(stock) + struct.pack(">I", price) + struct.pack(">Q", match)


def Q(ts, locate, shares, stock, price, match, cross_type):
    return header("Q", locate, ts) + struct.pack(">Q", shares) + sym(stock) + struct.pack(">I", price) + struct.pack(">Q", match) + cross_type.encode()


def B(ts, locate, match):
    return header("B", locate, ts) + struct.pack(">Q", match)


def I(ts, locate, stock):
    return (header("I", locate, ts) + struct.pack(">QQ", 0, 0) + b"N" + sym(stock)
            + struct.pack(">III", 0, 0, 0) + b"C" + b" ")


LENGTHS = {"S": 12, "R": 39, "H": 25, "Y": 20, "A": 36, "F": 40, "E": 31, "C": 36,
           "X": 23, "D": 19, "U": 35, "P": 44, "Q": 40, "B": 19, "I": 50}


def write(path, messages):
    with open(path, "wb") as f:
        for m in messages:
            expected = LENGTHS[chr(m[0])]
            assert len(m) == expected, (chr(m[0]), len(m), expected)
            f.write(struct.pack(">H", len(m)) + m)


def sec(hh, mm, ss=0, ns=0):
    return ((hh * 60 + mm) * 60 + ss) * 1_000_000_000 + ns


def basic_session():
    T, O = 1, 2  # stock locates
    return [
        S(sec(3, 5), "O"),                                    # start of messages
        R(sec(3, 6), T, "TEST"),
        R(sec(3, 6, 0, 1), O, "OTHR"),
        H(sec(3, 7), T, "TEST", "T"),
        S(sec(4, 0), "S"),                                    # start of system hours
        A(sec(4, 1), T, 1, "B", 100, "TEST", px("100.00")),   # bids 100.00:[1x100]
        A(sec(4, 2), T, 2, "B", 200, "TEST", px("99.99")),    # bids 99.99:[2x200]
        F(sec(4, 3), T, 3, "S", 150, "TEST", px("100.02"), "GSCO"),  # asks 100.02:[3x150]
        A(sec(4, 4), O, 4, "B", 500, "OTHR", px("50.00")),    # other symbol
        A(sec(4, 5), T, 5, "S", 100, "TEST", px("100.03")),   # asks 100.03:[5x100]
        Y(sec(4, 6), T, "TEST"),                              # noise
        S(sec(9, 30), "Q"),                                   # start of market hours
        E(sec(9, 30, 1), T, 3, 50, 1001),                     # ref 3: 150 -> 100
        C(sec(9, 30, 2), T, 1, 30, 1002, "Y", px("99.995")),  # ref 1: 100 -> 70 (exec at a different price)
        X(sec(9, 30, 3), T, 2, 50),                           # ref 2: 200 -> 150 (partial cancel)
        U(sec(9, 30, 4), T, 5, 6, 80, px("100.01")),          # ref 5 -> ref 6, 80 @ 100.01 (new best ask)
        P(sec(9, 30, 5), T, "B", 25, "TEST", px("100.015"), 1003),  # hidden trade: no book effect
        E(sec(9, 30, 6), T, 6, 80, 1004),                     # ref 6 fully executed, removed
        D(sec(9, 30, 7), T, 1),                               # ref 1 deleted (70 left)
        E(sec(9, 30, 8), O, 4, 500, 1005),                    # other symbol
        H(sec(10, 0), T, "TEST", "H", "LUDP"),                # halted...
        H(sec(10, 5), T, "TEST", "T"),                        # ...and resumed
        A(sec(10, 6), T, 7, "S", 40, "TEST", px("100.02")),   # asks 100.02:[3x100, 7x40]
        E(sec(10, 7), T, 3, 100, 1006),                       # ref 3 done; asks 100.02:[7x40]
        B(sec(10, 8), T, 1004),                               # broken trade: no book effect
        I(sec(15, 50), T, "TEST"),                            # noise
        S(sec(16, 0), "M"),                                   # end of market hours
        Q(sec(16, 0, 1), T, 1000, "TEST", px("100.02"), 1007, "C"),  # closing cross print
        S(sec(20, 0), "E"),                                   # end of system hours
        S(sec(20, 5), "C"),                                   # end of messages
    ]


def priority_session():
    T = 1
    return [
        S(sec(3, 5), "O"),
        R(sec(3, 6), T, "PRIO"),
        S(sec(9, 30), "Q"),
        A(sec(9, 30, 1), T, 10, "S", 100, "PRIO", px("10.00")),  # asks 10.00:[10x100]
        A(sec(9, 30, 2), T, 11, "S", 100, "PRIO", px("10.00")),  # asks 10.00:[10x100, 11x100]
        E(sec(9, 30, 3), T, 11, 30, 2001),                       # not first in queue: 11 -> 70
        E(sec(9, 30, 4), T, 10, 100, 2002),                      # front: engine matches, 10 gone
        E(sec(9, 30, 5), T, 11, 70, 2003),                       # now front: engine matches
        A(sec(9, 30, 6), T, 12, "B", 50, "PRIO", px("9.99")),    # bids 9.99:[12x50]
        A(sec(9, 30, 7), T, 13, "B", 50, "PRIO", px("9.98")),    # bids 9.99:[12x50], 9.98:[13x50]
        E(sec(9, 30, 8), T, 13, 50, 2004),                       # not at best price: 13 gone
        D(sec(9, 30, 9), T, 12),                                 # book empty
        S(sec(20, 5), "C"),
    ]


def keep_locate(messages, locate):
    """What `itch_extract` must output: market-wide (locate 0) plus one symbol."""
    return [m for m in messages if struct.unpack(">H", m[1:3])[0] in (0, locate)]


if __name__ == "__main__":
    msgs = basic_session()
    for name, data in [("basic_session.itch", msgs),
                       ("basic_session_TEST.itch", keep_locate(msgs, 1)),
                       ("priority_session.itch", priority_session())]:
        out = os.path.join(HERE, name)
        write(out, data)
        print("wrote", out, os.path.getsize(out), "bytes,", len(data), "messages")
