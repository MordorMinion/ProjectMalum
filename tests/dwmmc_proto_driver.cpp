// SPDX-License-Identifier: MIT
/* By Sven Guenther (github.com/0x6e3078/ProjectMalum, 9a80710, tests/test_rk3588_pack.py). */
#include "../malum-kext/dwmmc_proto.hpp"
#include "../malum-kext/sd_cid.hpp"
#include <cstdio>
using namespace malum::dwmmc;
#define CHECK(cond)                                                                                          \
    do {                                                                                                     \
        if (!(cond)) return std::printf("line %d: %s\n", __LINE__, #cond), 1;                                \
    } while (0)
int main() {
    /* CMD0 with init sequence */
    const uint32_t c0 = encode_cmd(0u, RespType::None, false, false, false, true);
    CHECK((c0 & 0x3Fu) == 0u && (c0 & kCmdStart) && (c0 & kCmdUseHoldReg) && (c0 & kCmdInit));
    CHECK((c0 & (kCmdRespExp | kCmdDataExp)) == 0u);

    /* CMD18 multi-block read with auto-stop */
    const uint32_t c18 = encode_cmd(18u, RespType::R1, true, false, true, false);
    CHECK((c18 & 0x3Fu) == 18u && (c18 & kCmdRespExp) && (c18 & kCmdRespCrc));
    CHECK((c18 & kCmdDataExp) && !(c18 & kCmdDataWr) && (c18 & kCmdSendStop) && (c18 & kCmdPrvDatWait));

    /* CMD25 multi-block write with auto-stop */
    const uint32_t c25 = encode_cmd(25u, RespType::R1, true, true, true, false);
    CHECK((c25 & 0x3Fu) == 25u && (c25 & kCmdDataExp) && (c25 & kCmdDataWr) && (c25 & kCmdSendStop));

    /* CSD v2.0 (SDXC 128 GiB: C_SIZE = 249855 -> (249855+1)*1024 = 255852544 blocks = 122 GiB) */
    const uint32_t c_size = 249855u; /* 0x03CFFF */
    const uint32_t csd_v2[4] = {0u, (c_size & 0xFFFFu) << 16, (c_size >> 16) & 0x3Fu, 0x400E0032u};
    CHECK(decode_csd_blocks(csd_v2) == (static_cast<uint64_t>(c_size) + 1ULL) * 1024ULL);

    /* CSD v1.0 (SDSC: READ_BL_LEN=9 (512B), C_SIZE=3999, C_SIZE_MULT=7 (mult=512) -> 4000*512 blocks) */
    const uint32_t c1 = 3999u;
    const uint32_t csd_v1[4] = {0u, ((c1 & 0x3u) << 30) | (7u << 15), (9u << 16) | (c1 >> 2), 0x00260032u};
    CHECK(decode_csd_blocks(csd_v1) == 4000ULL * 512ULL);

    /* Invalid CSD structure (2) returns 0 */
    const uint32_t csd_bad[4] = {0u, 0u, 0u, 0x80000000u};
    CHECK(decode_csd_blocks(csd_bad) == 0ULL);

    /* dw_mmc raw R2 CID -> SDHCI shift -> malum::sd::decode_sdhci_cid */
    /* MID=0x1b (Samsung), OID="SM", PNM="ED2S5", PRV=0x30 (3.0) */
    const uint32_t cid_dw[4] = {0x00000001u, 0x35300000u, 0x44325335u, 0x1B534D45u};
    uint32_t cid_sdhci[4] = {};
    dwmmc_r2_to_sdhci(cid_dw, cid_sdhci);
    const auto id = malum::sd::decode_sdhci_cid(cid_sdhci, true);
    CHECK(id.valid && id.mid == 0x1Bu && id.oid[0] == 'S' && id.oid[1] == 'M');
    CHECK(id.pnm[0] == 'E' && id.pnm[1] == 'D' && id.pnm[2] == '2' && id.pnm[3] == 'S' && id.pnm[4] == '5');

    /* Bounds & overflow validation */
    CHECK(validate_io_range(0ULL, 128ULL, 1000ULL, 128ULL * 512ULL));
    CHECK(!validate_io_range(0ULL, 0ULL, 1000ULL, 512ULL));
    CHECK(!validate_io_range(1000ULL, 1ULL, 1000ULL, 512ULL));
    CHECK(!validate_io_range(999ULL, 2ULL, 1000ULL, 1024ULL));
    CHECK(!validate_io_range(0ULL, 2ULL, 1000ULL, 512ULL));
    CHECK(!validate_io_range(0ULL, UINT64_MAX, UINT64_MAX, UINT64_MAX));

    /* HCON & FIFOTH helpers */
    CHECK(hcon_data_width_bits(1u << 7) == 32u);
    CHECK(hcon_data_width_bits(2u << 7) == 64u);
    CHECK(fifo_count(128u << 17) == 128u);
    CHECK(((fifoth_value(256u) >> 16) & 0xFFFu) == 127u);
    CHECK((fifoth_value(256u) & 0xFFFu) == 128u);
    std::puts("ok");
    return 0;
}
