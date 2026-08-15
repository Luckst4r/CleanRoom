# Bitmain BM1720 — driver recovered from shipped firmware

Reverse-engineering notes and a reconstructed driver for the Bitmain BM1720
mining ASIC (Blake2b / Siacoin), built from two firmware images.

**Read this first:** there is no standalone BM1720 driver in either image to
"pull out". Both firmwares drive the chip from *userspace*, with the driver
statically compiled into the `cgminer` binary, and both binaries ship without
source and without symbols. What can be recovered is the driver's *data* and
its *observable behaviour* — and it turns out that is most of what matters.
The PLL programming model came out intact and byte-exact.

## Source material

| | AntRouter R3 | Antminer A3 |
|---|---|---|
| File | `AntRouterR3LTCSIADASH20180815.bin` | `AntminerA32018111311360M.tar.gz` |
| md5 | `b140788f524824b1c6a9dac6d109141f` | `baf95d2fab7445ae879782eadc928d30` |
| Container | SquashFS 4.0 (xz) at offset 0, uImage kernel at `0xe30000` | uImage-wrapped gzip cpio initramfs |
| Miner binary | `usr/bin/cgminer`, MIPS32r2 big-endian, **not stripped of strings**, 1.05 MB | `usr/bin/cgminer`, ARM EABI5 little-endian, **stripped**, 521 KB |
| md5 of binary | `6773072352636f62db7ada7d5d33b0bb` | `215f51d863f257e71dead64bdf3fa39d` |
| cgminer version | 4.8.0 | 4.9.0 |
| Driver source file | `driver-antrouter.c` | `driver-btm-sia.c` |
| Upstream (per opkg) | — | `git://git@gitlab.bitmain.com/antminer/cgminer-sia.git` |

Neither rootfs contains a mining-related kernel module — the only `.ko` files
present are stock network and USB drivers. The ASIC is reached from userspace
over a UART: `/dev/ttyATH0` on the AntRouter, `/dev/ttyO%d` on the A3 (plus
`/dev/i2c-0` for the A3's voltage/temperature I²C).

The AntRouter binary is the more useful of the two, because it kept its
`__FILE__` strings and all its log format strings. The A3 binary is stripped
but confirms the same chip family and command vocabulary.

## The decisive find: chip-type dispatch

`get_plldata()` in the AntRouter binary switches on a numeric chip type and
selects one of three PLL tables. Disassembled at `0x44ed20`:

```
44ed24:  li   v0,1387      beq -> table @0x50af6c  (100 entries)
44ed40:  li   v0,1485      beq -> table @0x50af6c  (100 entries)
44ed4c:  li   v0,1760      beq -> table @0x50bbdc  ( 99 entries)
44ed54:  li   v0,1720      beq -> table @0x50b5ac  ( 99 entries)
         default           ->     table @0x50af6c
```

with entry counts loaded as literals right at each target (`li a1,100`,
`li a1,99`, `li a1,99`), matching the extracted tables exactly. The firmware
also carries the matching fallback message:

```
Wrong chiptype %d! Use default frep_pll_1387
```

So **chip type 1720 selects the 99-entry table at `0x50b5ac`**, spanning
100–800 MHz. That table is reproduced byte-for-byte in `bm1720_pll_table.h`.
(The 1720 and 1760 tables have identical contents in this build; 1387 and
1485 share a different, legacy fixed-divider table.)

## The PLL encoding, fully decoded

Each table entry is a 16-byte struct:

```c
struct freq_pll { const char *freq; uint32 fildiv1, fildiv2, vilpll; };
```

Decoding `vilpll` as four bit-fields and assuming a 25 MHz reference clock
reproduces every label in the table:

```
fbdiv    = (vilpll >> 16) & 0xff
refdiv   = (vilpll >>  8) & 0xff
postdiv1 = (vilpll >>  4) & 0x0f
postdiv2 =  vilpll        & 0x0f

freq MHz = 25 * fbdiv / (refdiv * postdiv1 * postdiv2)
fildiv1  = (fbdiv    << 12) | 0x40
fildiv2  = (postdiv1 <<  8) | 0x20
```

**All three relations hold for all 99 BM1720 entries** (and all 99 BM1760
entries). Worked examples:

| Label | `vilpll` | fbdiv | refdiv | pd1 | pd2 | computed |
|---|---|---|---|---|---|---|
| 100 | `0x200241` | 32 | 2 | 4 | 1 | 100.00 |
| 404 | `0x610231` | 97 | 2 | 3 | 1 | 404.17 |
| 500 | `0x500221` | 80 | 2 | 2 | 1 | 500.00 |
| 800 | `0x800221` | 128 | 2 | 2 | 1 | 800.00 |

This is the part worth having. It means frequency control is not limited to
the tabulated values — `bm1720_compute_pll()` solves the same divider space
directly, and the test suite checks it reproduces every vendor entry.

## Command set

The BM1720 speaks Bitmain's VIL (variable-length instruction) protocol, the
same family as the BM1387/BM1485. Frame layout:

```
[0] type   = 0x40 | (all << 4) | cmd
[1] length = total frame length, CRC included
[2] chip   = chip address (ignored when the broadcast bit is set)
[3] reg    = register address
[4..n-2]   = payload, big-endian
[n-1]      = CRC5
```

Frame **lengths are confirmed**, because the firmware logs every command as a
run of `%02x` and counting them gives the exact on-wire size:

| Firmware log string | Bytes | Command |
|---|---|---|
| `vil Set addr %02x×5` | 5 | set chip address |
| `vil Set ChainInactive %02x×5` | 5 | chain inactive (broadcast) |
| `vil Send reg %02x getstatus %02x×5` | 5+1 | register read request |
| `vil Set pll %02x×9` | 9 | set PLL |
| `Set misc_ctrl %02x×9` | 9 | misc control |
| `Set ticket mask %02x×9` | 9 | ticket mask |
| `vil set general IIC %02x×9` | 9 | I²C passthrough |
| `Recv %d rdreg %02x =%02x×9` | 9 | register read response |

The type bytes `0x41`, `0x51`, `0x52`, `0x55` and `0x58` all appear as
immediates inside the driver's command builders (e.g. `li a1,65` at
`0x44d354` feeding the shared send routine at `0x44cef8`), which is
consistent with the `0x40 | all<<4 | cmd` decomposition above.

Alongside VIL, the same driver retains a legacy fixed-length mode (`--antrouter-vil`
toggles between them), with 4- and 7-byte commands: `Send frequency %02x×4`,
`Send voltage %02x×4`, `Set blk_en %02x×4`, `Send addr %02x×7`.

## Runtime configuration

From `usr/bin/startCgminer.sh` and `etc/config/cgminer`, the option string is
`baud:timeout:freq:regdata`:

```
LTC  115200:600:425:0b83
DASH 115200:128:500:0783
SIA  115200:3:500:0783      <- the BM1720/Blake2b profile
```

The parser accepts only 115200 or 57600 baud, requires timeout > 0, and
requires work division in {1,2,4,8}. Note the SIA profile's timeout of 3 —
Blake2b work is consumed far faster than scrypt, so the read window is much
shorter.

## What's in this directory

| File | |
|---|---|
| `bm1720.h` / `bm1720.c` | reconstructed driver: CRC5/CRC16, VIL framing, chain enumeration, PLL lookup and computation, register read, nonce parse |
| `bm1720_pll_table.h` | the 99-entry BM1720 PLL table, generated, byte-exact from firmware |
| `test_bm1720.c` | self-checks (encoding, lookup, compute, frame lengths, CRC, nonce parse) |
| `tools/extract_pll_tables.py` | re-derives the tables from a `cgminer` binary, so nothing here has to be trusted on faith |
| `Makefile` | `make` builds a static lib, `make test` runs the checks |

```
$ make test
pll encoding: 99 entries, 0 errors
lookup: 99/99
compute: 99/99 within 1 MHz

all checks passed
```

```
$ python3 tools/extract_pll_tables.py /path/to/cgminer --chip 1720
table 0 @0x50af6c  entries=100  100..650 MHz  chiptype=1387,1485  encoding MISMATCH ...
table 1 @0x50b5ac  entries= 99  100..800 MHz  chiptype=1720       encoding OK
table 2 @0x50bbdc  entries= 99  100..800 MHz  chiptype=1760       encoding OK
```

(The reported mismatch on table 0 is correct behaviour, not a bug: the
1387/1485 table uses a constant `fildiv1` of `0x020040` and does not follow
the BM1720 divider relations.)

## Confirmed vs. inferred

Being explicit about this, because the difference matters if you put it on
hardware.

**Confirmed — read directly out of the binaries:**

- The 99-entry BM1720 PLL table, byte-exact, and that chip type 1720 selects it.
- The `fbdiv`/`refdiv`/`postdiv` decode and the `fildiv1`/`fildiv2` relations
  (verified against all 99 entries, plus 99 more for the 1760).
- The 25 MHz reference clock, in the sense that it is the only value that makes
  the whole table self-consistent.
- Command inventory and exact on-wire frame lengths.
- Option grammar, baud constraints, per-coin timing profiles.
- Transport: userspace UART, no kernel module.

**Inferred — follows the Bitmain VIL family, not pinned instruction-by-instruction:**

- The exact bit assignment inside the type byte, and which opcode nibble maps
  to which command name.
- Register offsets (`BM1720_REG_*`). These come from the BM1387/BM1485 map and
  the firmware's own naming; treat them as probe candidates.
- The CRC5 polynomial (x⁵+x²+1, init all-ones) and CRC16 (CCITT). Framing
  length is confirmed; the check value itself is not.
- Nonce response field layout beyond the 2-byte header and the 32-bit nonce,
  both of which the firmware does confirm.

**Not attempted:** voltage/I²C control beyond noting the commands exist, and
anything requiring live silicon.

## Suggested next steps

1. The cheapest way to convert the inferred half into the confirmed half is to
   capture a few seconds of real UART traffic during startup — chain inactive,
   address assignment and the PLL write all happen in the first moments and
   would confirm the type byte, CRC5 and register offsets at once.
2. The A3's `driver-btm-sia.c` is the fuller driver (three chains, per-chain
   voltage and temperature). It is stripped, so recovering its specifics needs
   real disassembly rather than string archaeology.
3. `bmminer`-family sources published for the S9 (BM1387) are a good
   cross-check for the register map, since the VIL layer is shared.

## Provenance

Everything here was derived from the two firmware images listed above using
`unsquashfs`, `gzip`/`cpio`, `objdump` and the included Python tool. No vendor
source was used, and no Bitmain code is reproduced — the PLL table is extracted
factual data, and the driver is a clean reimplementation from the observed
interface.
