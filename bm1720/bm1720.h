/* bm1720.h - driver interface for the Bitmain BM1720 mining ASIC.
 *
 * Reconstructed from shipped firmware, not from vendor sources. See README.md
 * for what is confirmed from the binaries and what is inferred from the wider
 * Bitmain VIL command family. Anything marked INFERRED has not been validated
 * against real silicon.
 */

#ifndef BM1720_H
#define BM1720_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ *
 * Chip identity
 * ------------------------------------------------------------------ */

/* get_plldata() in the AntRouter cgminer dispatches on these values.
 * CONFIRMED: 1387, 1485, 1720 and 1760 are compared as literals, and 1720
 * selects the 99-entry PLL table reproduced in bm1720_pll_table.h. */
#define BM1720_CHIPTYPE            1720

/* Reference clock feeding the on-chip PLL. INFERRED from the divider
 * arithmetic: 25 MHz is the only value that makes all 99 table entries
 * reproduce their own labels. */
#define BM1720_REF_CLK_MHZ         25

/* ------------------------------------------------------------------ *
 * VIL command framing
 * ------------------------------------------------------------------ *
 *
 * A VIL frame is
 *
 *     [0] type   : 0x40 | (all << 4) | cmd
 *     [1] length : total frame length in bytes, CRC included
 *     [2] chip   : chip address (ignored when the "all" bit is set)
 *     [3] reg    : register address, or 0 for commands without one
 *     [4..n-2]   : payload, big-endian
 *     [n-1]      : CRC5 in the low 5 bits
 *
 * CONFIRMED from the binary: the frame lengths below (each logging format
 * string in the firmware prints exactly this many %02x), and that the type
 * bytes 0x41, 0x51, 0x55 and 0x58 are materialised as immediates inside the
 * driver's command builders.
 *
 * INFERRED: the exact bit assignment of the type byte, and which opcode maps
 * to which command name. This follows the documented BM1387/BM1485 VIL layout,
 * which the BM1720 shares, but the individual opcode-to-name pairing was not
 * pinned down instruction-by-instruction.
 */

#define BM1720_VIL_TYPE            0x40  /* high nibble marks a VIL frame  */
#define BM1720_VIL_ALL             0x10  /* broadcast to every chip        */

#define BM1720_CMD_SET_ADDRESS     0x01
#define BM1720_CMD_SET_PLL         0x02
#define BM1720_CMD_GET_STATUS      0x04  /* read a register back           */
#define BM1720_CMD_CHAIN_INACTIVE  0x05
#define BM1720_CMD_SET_CONFIG      0x08  /* misc ctrl, ticket mask, ...    */

/* Frame lengths, in bytes, including the trailing CRC5.
 * CONFIRMED by counting the %02x in the firmware's own log strings:
 *   "vil Set addr %02x%02x%02x%02x%02x"                       -> 5
 *   "vil Set ChainInactive %02x%02x%02x%02x%02x"              -> 5
 *   "Set misc_ctrl %02x{9}" / "vil Set pll %02x{9}"           -> 9
 *   "Set ticket mask %02x{9}"                                 -> 9
 */
#define BM1720_VIL_LEN_SHORT       5   /* no payload: addr, chain inactive */
#define BM1720_VIL_LEN_REG         9   /* 4-byte register payload          */

/* Registers addressed by SET_CONFIG / GET_STATUS.
 * INFERRED from the BM1387/BM1485 register map plus the firmware's own
 * naming ("Set misc_ctrl", "Set ticket mask", "read back pll Freq"). Treat
 * these offsets as a starting point to probe, not as established fact. */
#define BM1720_REG_CHIP_ADDR       0x00
#define BM1720_REG_PLL_PARAM       0x0c
#define BM1720_REG_TICKET_MASK     0x14
#define BM1720_REG_MISC_CONTROL    0x1c
#define BM1720_REG_GENERAL_I2C     0x20

/* ------------------------------------------------------------------ *
 * Transport
 * ------------------------------------------------------------------ *
 *
 * Two transports appear across the two firmware images that carry this chip:
 * a plain UART on the AntRouter R3 (CONFIRMED: 115200 or 57600 baud, rejected
 * otherwise by the option parser) and a memory-mapped FPGA bridge on the
 * Antminer A3. Only the framing above is shared, so the transport is a
 * vtable rather than being baked into the command layer.
 */

struct bm1720_transport {
	int (*write)(void *ctx, const uint8_t *buf, size_t len);
	int (*read)(void *ctx, uint8_t *buf, size_t len, int timeout_ms);
	void *ctx;
};

struct bm1720_chain {
	struct bm1720_transport tp;
	int chip_count;       /* chips enumerated by bm1720_enumerate()      */
	int addr_interval;    /* address step between chips on the chain     */
	int freq_mhz;         /* frequency last programmed                   */
	bool vil_mode;        /* false selects the legacy fixed-length mode  */
};

/* ------------------------------------------------------------------ *
 * CRC
 * ------------------------------------------------------------------ */

/* CRC5 over a VIL frame, x^5 + x^2 + 1, initial register all ones. The
 * length is in BITS, matching Bitmain's own callers, which pass
 * (frame_len - 1) * 8 so the CRC byte itself is excluded. */
uint8_t bm1720_crc5(const uint8_t *data, size_t bit_len);

/* CRC16 as used to protect work payloads. */
uint16_t bm1720_crc16(const uint8_t *data, size_t len);

/* ------------------------------------------------------------------ *
 * Command layer
 * ------------------------------------------------------------------ */

/* Build a VIL frame into buf (which must hold at least len bytes) and stamp
 * the CRC5. Returns the frame length, or -1 if the arguments don't fit. */
int bm1720_build_vil(uint8_t *buf, size_t buf_len, uint8_t cmd, bool all,
		     uint8_t chip, uint8_t reg,
		     const uint8_t *payload, size_t payload_len);

/* Send one VIL command. payload may be NULL. */
int bm1720_send_vil(struct bm1720_chain *chain, uint8_t cmd, bool all,
		    uint8_t chip, uint8_t reg,
		    const uint8_t *payload, size_t payload_len);

/* Chain bring-up: broadcast CHAIN_INACTIVE, then walk the chain handing out
 * addresses in steps of addr_interval. */
int bm1720_chain_inactive(struct bm1720_chain *chain);
int bm1720_set_address(struct bm1720_chain *chain, uint8_t chip_addr);
int bm1720_enumerate(struct bm1720_chain *chain);

/* Look up the PLL words for a frequency. Returns the table index, or -1 when
 * the frequency is not tabulated. Either output pointer may be NULL. */
int bm1720_lookup_pll(int freq_mhz, uint32_t *vilpll, uint32_t *fildiv1,
		      uint32_t *fildiv2);

/* Compute PLL words for an arbitrary frequency instead of looking one up.
 * Uses the divider relations verified against the whole shipped table. */
int bm1720_compute_pll(int freq_mhz, uint32_t *vilpll, uint32_t *fildiv1,
		       uint32_t *fildiv2);

/* Program the chain frequency (broadcast). */
int bm1720_set_frequency(struct bm1720_chain *chain, int freq_mhz);

/* Ticket mask controls which nonces the chip bothers returning. */
int bm1720_set_ticket_mask(struct bm1720_chain *chain, uint32_t mask);

/* Read a register back from one chip. buf must hold at least
 * BM1720_VIL_LEN_REG bytes. */
int bm1720_read_register(struct bm1720_chain *chain, uint8_t chip, uint8_t reg,
			 uint8_t *buf, int timeout_ms);

/* ------------------------------------------------------------------ *
 * Nonce return
 * ------------------------------------------------------------------ */

/* A returned nonce as the chip reports it.
 * CONFIRMED: the firmware validates a 2-byte header before accepting a
 * response ("parse_rxnonce data wrong header %02x%02x") and treats the nonce
 * itself as 32 bits ("antrouter_get_nonce:0x%08x"). The placement of the
 * chip/core identifier inside the response is INFERRED. */
struct bm1720_nonce {
	uint32_t nonce;
	uint8_t chip;
	uint8_t core;
	uint8_t work_id;
};

int bm1720_parse_nonce(const uint8_t *buf, size_t len, struct bm1720_nonce *out);

#endif /* BM1720_H */
