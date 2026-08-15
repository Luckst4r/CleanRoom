/* test_bm1720.c - self-checks for the reconstructed BM1720 driver.
 *
 * These validate the parts that came out of the firmware as hard data: the
 * PLL table and its encoding, and the frame lengths the firmware's own log
 * strings imply. They cannot validate anything against real silicon.
 *
 * Build and run with: make test
 */

#include <stdio.h>
#include <string.h>

#include "bm1720.h"
#include "bm1720_pll_table.h"

static int failures;

static void check(int cond, const char *what)
{
	if (!cond) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

static int parse_label(const char *s)
{
	int v = 0;

	for (; *s && *s != '.'; s++)
		v = v * 10 + (*s - '0');

	return v;
}

/* Every shipped entry must satisfy the divider relations documented in
 * bm1720_pll_table.h. This is the check that pins the encoding down. */
static void test_pll_encoding(void)
{
	size_t i;
	int errors = 0;

	for (i = 0; i < BM1720_FREQ_PLL_COUNT; i++) {
		const struct bm1720_freq_pll *e = &bm1720_freq_pll_table[i];
		unsigned int fb = (e->vilpll >> 16) & 0xff;
		unsigned int rd = (e->vilpll >> 8) & 0xff;
		unsigned int p1 = (e->vilpll >> 4) & 0xf;
		unsigned int p2 = e->vilpll & 0xf;
		double fout;

		if (!rd || !p1 || !p2) {
			errors++;
			continue;
		}

		fout = (double)BM1720_REF_CLK_MHZ * fb / (double)(rd * p1 * p2);

		if (fout < parse_label(e->freq) - 1.0 ||
		    fout > parse_label(e->freq) + 1.0)
			errors++;
		if (e->fildiv1 != ((fb << 12) | 0x40))
			errors++;
		if (e->fildiv2 != ((p1 << 8) | 0x20))
			errors++;
	}

	printf("pll encoding: %zu entries, %d errors\n",
	       BM1720_FREQ_PLL_COUNT, errors);
	check(errors == 0, "every table entry matches the documented encoding");
	check(BM1720_FREQ_PLL_COUNT == 99, "table has the 99 shipped entries");
}

static void test_lookup(void)
{
	size_t i;
	int ok = 0;

	for (i = 0; i < BM1720_FREQ_PLL_COUNT; i++) {
		uint32_t vil = 0;
		int freq = parse_label(bm1720_freq_pll_table[i].freq);

		if (bm1720_lookup_pll(freq, &vil, NULL, NULL) >= 0 &&
		    vil == bm1720_freq_pll_table[i].vilpll)
			ok++;
	}

	printf("lookup: %d/%zu\n", ok, BM1720_FREQ_PLL_COUNT);
	check(ok == (int)BM1720_FREQ_PLL_COUNT, "lookup returns the table value");
	check(bm1720_lookup_pll(1, NULL, NULL, NULL) < 0,
	      "lookup rejects an untabulated frequency");
}

/* compute_pll() is what lets the driver reach frequencies the vendor table
 * never listed, so it has to agree with the table where they overlap. */
static void test_compute(void)
{
	size_t i;
	int ok = 0;

	for (i = 0; i < BM1720_FREQ_PLL_COUNT; i++) {
		int freq = parse_label(bm1720_freq_pll_table[i].freq);
		uint32_t vil = 0, d1 = 0, d2 = 0;
		unsigned int fb, rd, p1, p2;
		double fout;

		if (bm1720_compute_pll(freq, &vil, &d1, &d2) != 0)
			continue;

		fb = (vil >> 16) & 0xff;
		rd = (vil >> 8) & 0xff;
		p1 = (vil >> 4) & 0xf;
		p2 = vil & 0xf;
		fout = (double)BM1720_REF_CLK_MHZ * fb / (double)(rd * p1 * p2);

		if (fout >= freq - 1.0 && fout <= freq + 1.0 &&
		    d1 == ((fb << 12) | 0x40) && d2 == ((p1 << 8) | 0x20))
			ok++;
	}

	printf("compute: %d/%zu within 1 MHz\n", ok, BM1720_FREQ_PLL_COUNT);
	check(ok == (int)BM1720_FREQ_PLL_COUNT,
	      "compute_pll reproduces every tabulated frequency");
	check(bm1720_compute_pll(0, NULL, NULL, NULL) < 0,
	      "compute_pll rejects a nonsense frequency");
}

/* The firmware logs each command as a run of %02x. Counting those gives the
 * exact on-wire length, which is the strongest framing evidence available. */
static void test_frame_lengths(void)
{
	uint8_t buf[16];
	uint8_t payload[4] = { 0x00, 0x50, 0x02, 0x21 };
	int n;

	n = bm1720_build_vil(buf, sizeof(buf), BM1720_CMD_CHAIN_INACTIVE, true,
			     0, 0, NULL, 0);
	check(n == BM1720_VIL_LEN_SHORT,
	      "chain inactive is 5 bytes, per \"vil Set ChainInactive %02x*5\"");
	check(buf[0] == 0x55, "chain inactive broadcasts as type 0x55");
	check(buf[1] == n, "length byte carries the frame length");

	n = bm1720_build_vil(buf, sizeof(buf), BM1720_CMD_SET_ADDRESS, false,
			     0x04, 0, NULL, 0);
	check(n == BM1720_VIL_LEN_SHORT,
	      "set address is 5 bytes, per \"vil Set addr %02x*5\"");
	check(buf[0] == 0x41, "set address is type 0x41");
	check(buf[2] == 0x04, "set address carries the chip address");

	n = bm1720_build_vil(buf, sizeof(buf), BM1720_CMD_SET_PLL, true, 0,
			     BM1720_REG_PLL_PARAM, payload, sizeof(payload));
	check(n == BM1720_VIL_LEN_REG,
	      "set pll is 9 bytes, per \"vil Set pll %02x*9\"");
	check(buf[3] == BM1720_REG_PLL_PARAM, "set pll addresses the PLL reg");
	check(memcmp(buf + 4, payload, 4) == 0, "payload is carried verbatim");

	/* Buffer that cannot hold the frame must be refused, not overrun. */
	check(bm1720_build_vil(buf, 4, BM1720_CMD_SET_PLL, true, 0, 0, payload,
			       sizeof(payload)) < 0,
	      "build refuses a short buffer");
}

static void test_crc5(void)
{
	uint8_t frame[5] = { 0x55, 0x05, 0x00, 0x00, 0x00 };
	uint8_t a, b;

	a = bm1720_crc5(frame, 4 * 8);
	check(a <= 0x1f, "crc5 fits in five bits");

	/* A CRC that ignored its input would be useless, so prove it moves. */
	frame[2] = 0x04;
	b = bm1720_crc5(frame, 4 * 8);
	check(a != b, "crc5 depends on the frame contents");
}

static void test_nonce_parse(void)
{
	uint8_t good[9] = { 0xaa, 0x55, 0xde, 0xad, 0xbe, 0xef, 0x02, 0x01, 0x07 };
	uint8_t bad[9]  = { 0x00, 0x00, 0xde, 0xad, 0xbe, 0xef, 0x02, 0x01, 0x07 };
	struct bm1720_nonce n;

	check(bm1720_parse_nonce(good, sizeof(good), &n) == 0,
	      "a well-formed response parses");
	check(n.nonce == 0xdeadbeef, "nonce is big-endian 32-bit");
	check(n.chip == 0x02, "chip id is recovered");
	check(bm1720_parse_nonce(bad, sizeof(bad), &n) < 0,
	      "a bad header is rejected, per \"parse_rxnonce data wrong header\"");
	check(bm1720_parse_nonce(good, 3, &n) < 0, "a short response is rejected");
}

int main(void)
{
	test_pll_encoding();
	test_lookup();
	test_compute();
	test_frame_lengths();
	test_crc5();
	test_nonce_parse();

	if (failures) {
		printf("\n%d check(s) failed\n", failures);
		return 1;
	}

	printf("\nall checks passed\n");

	return 0;
}
