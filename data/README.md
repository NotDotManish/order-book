# Data

The replay uses a public **Nasdaq TotalView-ITCH 5.0** sample day: the full order-level feed of the Nasdaq exchange (every add, execute, cancel, delete and replace, for every symbol).

## What is committed and what isn't

| Path | Committed | Contents |
|---|---|---|
| `data/raw/` | **no** (gitignored) | Downloaded ITCH day, extracted symbols |
| `data/fixtures/itch/` | yes | **Hand-written** ITCH files plus the script that generates them |
| `data/fixtures/orders/` | yes | Hand-written CSV order files for `csv_driver` |

**No real ITCH bytes are committed.** Nasdaq publishes these sample files at `emi.nasdaq.com` for testing, but I found no licence for them. Secondhand sources say Nasdaq classes Historical TotalView-ITCH as not eligible for redistribution. So raw data stays local, and the test fixtures are synthetic messages in ITCH format, written by [`fixtures/itch/make_fixtures.py`](fixtures/itch/make_fixtures.py). The project publishes only aggregate results computed from the data, such as message counts, throughput and backtest statistics.

**Why not LOBSTER?** The project originally planned to use the LOBSTER sample files. Those are no longer freely downloadable, and LOBSTER's current Trial and Sample Data Terms forbid sharing the data in repositories and publishing results derived from it.

## Download and extract

Build the Release preset first (`itch_extract` streams the day and keeps one symbol), then:

```sh
data/fetch_itch_sample.sh AAPL
```

The script downloads the file into `data/raw/itch/`, checks it, and writes `data/raw/itch/AAPL.itch`. The same steps by hand:

```sh
mkdir -p data/raw/itch && cd data/raw/itch
curl -f -C - -o 01302019.NASDAQ_ITCH50.gz \
  "https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/01302019.NASDAQ_ITCH50.gz"
gzip -t 01302019.NASDAQ_ITCH50.gz                          # CRC-32 over the whole day
shasum -a 256 01302019.NASDAQ_ITCH50.gz                    # see below
gunzip -c 01302019.NASDAQ_ITCH50.gz | ../../../build/release/apps/itch_extract AAPL > AAPL.itch
```

| File | Size | SHA-256 |
|---|---|---|
| `01302019.NASDAQ_ITCH50.gz` | 4,764,426,091 bytes | `8c97b5b13bc451c012c2466fb7e258da134dab29aa47b67fe7b0088c78e870be` |

Notes:
- Nasdaq's `.md5sum` files are listed on the server but return 404 over HTTPS, and its FTP endpoint timed out, so integrity is checked with the gzip CRC plus the SHA-256 above.
- The server throttles each connection, to as little as 0.2 MB/s. Splitting the download into several parallel `curl -r` byte ranges and joining them in order is far faster. The joined file must still pass `gzip -t` and match the size and SHA-256 above.
- Uncompressed, the day is about 11.2 GB. `itch_extract` reads from a pipe, so it's never stored. Extracting AAPL takes about 20 s on an Apple M2.

## Format

Each message is preceded by a **2-byte big-endian length**. Every message starts with an 11-byte header:

| Offset | Length | Field |
|---|---|---|
| 0 | 1 | message type (ASCII) |
| 1 | 2 | stock locate (0 = market-wide) |
| 3 | 2 | tracking number |
| 5 | 6 | timestamp, nanoseconds since midnight |

All integers are unsigned and big-endian. Prices are `Price(4)`: integers with 4 implied decimals, so $100.02 is `1000200`. The replay uses them directly as ticks of $0.0001. Message layouts follow the [TotalView-ITCH 5.0 specification](https://nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHspecification.pdf).

The message types that affect the book:

| Type | Message | Book effect |
|---|---|---|
| `A` / `F` | add order (without / with MPID) | new resting order |
| `E` | order executed | reduce the order's shares (remove it at zero) |
| `C` | order executed with price | as `E`; the execution price differs from the display price |
| `X` | order cancel | partial cancel: reduce shares |
| `D` | order delete | remove the order |
| `U` | order replace | remove the old reference; add the new one (new price/size, loses time priority) |

`P` (hidden-order trade), `Q` (cross trade) and `B` (broken trade) report trades without changing the visible book. System events (`S`), the stock directory (`R`), trading actions (`H`) and the other administrative messages carry no orders.

## Sample day profile (AAPL)

These are aggregate statistics from the sample day, not the data itself.

| | |
|---|---|
| Messages in the full day (all symbols) | 368,366,634 |
| AAPL stock locate | 14 |
| AAPL messages (including market-wide) | 1,668,782 |
| Adds (`A` + `F`) | 749,136 + 3,839 |
| Deletes (`D`) | 685,024 |
| Replaces (`U`) | 122,963 |
| Executions (`E` + `C`) | 89,101 + 634 |
| Partial cancels (`X`) | 5,900 |
| Hidden-order trades (`P`) / crosses (`Q`) | 11,703 / 2 |
| References to unknown orders | **0** (the day starts from an empty book) |
| Executions or cancels larger than the resting shares | **0** |
| Orders resting at end of day | 0 |
| Peak simultaneously resting orders | 42,774 |
| Messages with the same timestamp as the previous one | 76,344 (4.6%) |
| Add price range | $0.0001 to $199,999.99 (the ITCH maximum) |
| Session | start of messages 03:03:59, system hours 04:00 to 20:00, market hours 09:30 to 16:00 |

## Hand-written fixtures

`fixtures/itch/basic_session.itch` (915 bytes, 30 messages) is a short invented session for symbol `TEST`. It has adds with and without MPID, executions with and without a price, a partial cancel, a delete, a replace, a halt and resume, hidden, cross and broken trades, plus a second symbol (`OTHR`) and unrelated message types that a replay must ignore. The expected book after each step is commented in the script. `basic_session_TEST.itch` is the expected output of `itch_extract TEST` and is checked byte for byte by a ctest.

`priority_session.itch` (388 bytes, 13 messages, symbol `PRIO`) contains two executions that visible price-time priority does not explain: one of an order that is not first in its queue, one of an order that is not at the best price. It is the committed example of the known exception that real days show, and `replay_cli` must list both as priority exceptions while exiting 0 (golden ctest `replay_cli.priority_exceptions`).

Regenerate all three with `python3 data/fixtures/itch/make_fixtures.py`. The script uses only the Python standard library.
