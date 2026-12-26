#include "cdrom_cue.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void) {
    /* 1. MSF <-> LBA round-trip */
    cdrom_msf_t m0 = cdrom_lba_to_disc_msf(0u);
    assert(m0.m == 0 && m0.s == 2 && m0.f == 0);
    assert(cdrom_disc_msf_to_lba(m0) == 0u);
    cdrom_msf_t m1 = cdrom_lba_to_disc_msf(4500u); /* 60s + 2s = 01:02:00 */
    assert(m1.m == 1 && m1.s == 2 && m1.f == 0);
    assert(cdrom_disc_msf_to_lba(m1) == 4500u);
    printf("PASS 1: CD-ROM MSF <-> LBA conversion exact\n");

    /* 2. Synthetic multi-track Mode1/2352 + Audio .cue/.bin */
    assert(system("rm -rf /tmp/test_cdrom_cue && mkdir -p /tmp/test_cdrom_cue") == 0);
    const char *bin_path = "/tmp/test_cdrom_cue/game.bin";
    const char *cue_path = "/tmp/test_cdrom_cue/game.cue";

    FILE *bf = fopen(bin_path, "wb");
    assert(bf);
    /* 4 sectors Track 1 (MODE1/2352) + 2 sectors Track 2 pregap + 4 sectors Track 2 (AUDIO) */
    uint8_t sec[CDROM_RAW_SECTOR];
    for (int s = 0; s < 4; s++) {
        memset(sec, 0, sizeof(sec));
        sec[0] = 0x00; memset(sec + 1, 0xFF, 10); sec[11] = 0x00; /* sync */
        sec[15] = 0x01; /* Mode 1 */
        for (int b = 0; b < 2048; b++) sec[16 + b] = (uint8_t)((s * 37 + b) & 0xFF);
        assert(fwrite(sec, 1, sizeof(sec), bf) == sizeof(sec));
    }
    /* 2 pregap sectors (zeros) */
    memset(sec, 0, sizeof(sec));
    assert(fwrite(sec, 1, sizeof(sec), bf) == sizeof(sec));
    assert(fwrite(sec, 1, sizeof(sec), bf) == sizeof(sec));
    /* 4 audio sectors */
    for (int s = 0; s < 4; s++) {
        for (unsigned b = 0; b < CDROM_RAW_SECTOR; b++) sec[b] = (uint8_t)(0x80u ^ ((s * 19 + b) & 0xFF));
        assert(fwrite(sec, 1, sizeof(sec), bf) == sizeof(sec));
    }
    fclose(bf);

    FILE *cf = fopen(cue_path, "w");
    assert(cf);
    fprintf(cf,
        "FILE \"game.bin\" BINARY\n"
        "  TRACK 01 MODE1/2352\n"
        "    INDEX 01 00:00:00\n"
        "  TRACK 02 AUDIO\n"
        "    INDEX 00 00:00:04\n"
        "    INDEX 01 00:00:06\n");
    fclose(cf);

    cdrom_cue_t cd;
    assert(cdrom_cue_open(&cd, cue_path) == 0);
    assert(cd.num_tracks == 2);
    assert(cd.tracks[0].type == CD_TRACK_MODE1_2352 && cd.tracks[0].start_lba == 0 && cd.tracks[0].length_lba == 4);
    assert(cd.tracks[1].type == CD_TRACK_AUDIO && cd.tracks[1].pregap_lba == 4 &&
           cd.tracks[1].start_lba == 6 && cd.tracks[1].length_lba == 4);
    assert(cd.leadout_lba == 10);
    printf("PASS 2: Multi-track .cue TOC parsing exact\n");

    /* 3. Cooked 2048-byte data sector extraction (strips 16-byte Mode1/2352 header) */
    uint8_t cooked[CDROM_COOKED_SECTOR];
    for (uint32_t lba = 0; lba < 4; lba++) {
        assert(cdrom_read_data_sector(&cd, lba, cooked) == 0);
        for (int b = 0; b < 2048; b++) {
            assert(cooked[b] == (uint8_t)((lba * 37u + (uint32_t)b) & 0xFFu));
        }
    }
    assert(cdrom_read_data_sector(&cd, 6u, cooked) != 0); /* Audio track rejects data read */
    printf("PASS 3: Mode1/2352 -> cooked 2048B extraction exact\n");

    /* 4. CDDA 2352-byte PCM audio frame readback + silent pregap */
    uint8_t pcm[CDROM_RAW_SECTOR];
    assert(cdrom_read_cdda_frame(&cd, 4u, pcm) == 0); /* pregap -> zeros */
    for (unsigned b = 0; b < CDROM_RAW_SECTOR; b++) assert(pcm[b] == 0);
    for (uint32_t s = 0; s < 4; s++) {
        assert(cdrom_read_cdda_frame(&cd, 6u + s, pcm) == 0);
        for (unsigned b = 0; b < CDROM_RAW_SECTOR; b++) {
            assert(pcm[b] == (uint8_t)(0x80u ^ ((s * 19u + (uint32_t)b) & 0xFFu)));
        }
    }
    assert(cdrom_read_cdda_frame(&cd, 0u, pcm) != 0); /* Data track rejects CDDA read */
    printf("PASS 4: CDDA 2352B PCM & pregap readback exact\n");

    cdrom_cue_close(&cd);

    /* 5. Multi-file ISO (MODE1/2048) + RIFF/WAVE CDDA + PREGAP (TurboGrafx-CD format) */
    const char *wav_path  = "/tmp/test_cdrom_cue/trk01.wav";
    const char *iso_path  = "/tmp/test_cdrom_cue/trk02.iso";
    const char *wcue_path = "/tmp/test_cdrom_cue/pcecd.cue";
    FILE *wf = fopen(wav_path, "wb");
    assert(wf);
    uint32_t wav_pcm_bytes = 3u * CDROM_RAW_SECTOR;
    uint8_t whdr[44] = {
        'R','I','F','F', 0,0,0,0, 'W','A','V','E',
        'f','m','t',' ', 16,0,0,0, 1,0, 2,0, 0x44,0xAC,0,0, 0x10,0xB1,2,0, 4,0, 16,0,
        'd','a','t','a', 0,0,0,0
    };
    uint32_t riff_sz = 36u + wav_pcm_bytes;
    whdr[4]  = (uint8_t)(riff_sz & 0xFFu);        whdr[5]  = (uint8_t)((riff_sz >> 8) & 0xFFu);
    whdr[6]  = (uint8_t)((riff_sz >> 16) & 0xFFu); whdr[7]  = (uint8_t)((riff_sz >> 24) & 0xFFu);
    whdr[40] = (uint8_t)(wav_pcm_bytes & 0xFFu);        whdr[41] = (uint8_t)((wav_pcm_bytes >> 8) & 0xFFu);
    whdr[42] = (uint8_t)((wav_pcm_bytes >> 16) & 0xFFu); whdr[43] = (uint8_t)((wav_pcm_bytes >> 24) & 0xFFu);
    assert(fwrite(whdr, 1, sizeof(whdr), wf) == sizeof(whdr));
    for (int s = 0; s < 3; s++) {
        for (unsigned b = 0; b < CDROM_RAW_SECTOR; b++) sec[b] = (uint8_t)((0x55u + s * 7 + b) & 0xFFu);
        assert(fwrite(sec, 1, sizeof(sec), wf) == sizeof(sec));
    }
    fclose(wf);

    FILE *isf = fopen(iso_path, "wb");
    assert(isf);
    uint8_t isec[CDROM_COOKED_SECTOR];
    for (int s = 0; s < 2; s++) {
        for (unsigned b = 0; b < CDROM_COOKED_SECTOR; b++) isec[b] = (uint8_t)((0xA0u + s * 13 + b) & 0xFFu);
        assert(fwrite(isec, 1, sizeof(isec), isf) == sizeof(isec));
    }
    fclose(isf);

    FILE *wcf = fopen(wcue_path, "w");
    assert(wcf);
    fprintf(wcf,
        "FILE \"trk01.wav\" WAVE\n"
        "  TRACK 01 AUDIO\n"
        "    INDEX 01 00:00:00\n"
        "FILE \"trk02.iso\" BINARY\n"
        "  TRACK 02 MODE1/2048\n"
        "    PREGAP 00:03:00\n"
        "    INDEX 01 00:00:00\n");
    fclose(wcf);

    cdrom_cue_t wcd;
    assert(cdrom_cue_open(&wcd, wcue_path) == 0);
    assert(wcd.num_tracks == 2);
    assert(wcd.tracks[0].type == CD_TRACK_AUDIO && wcd.tracks[0].start_lba == 0 &&
           wcd.tracks[0].length_lba == 3 && wcd.tracks[0].file_offset == 44);
    assert(wcd.tracks[1].type == CD_TRACK_MODE1_2048 && wcd.tracks[1].pregap_lba == 3 &&
           wcd.tracks[1].start_lba == 228 && wcd.tracks[1].length_lba == 2);
    assert(wcd.leadout_lba == 230);
    assert(cdrom_read_cdda_frame(&wcd, 0u, pcm) == 0);
    assert(pcm[0] == 0x55u && pcm[1] == 0x56u); /* skipped 44-byte RIFF/WAVE header! */
    assert(cdrom_read_data_sector(&wcd, 228u, cooked) == 0);
    assert(cooked[0] == 0xA0u && cooked[1] == 0xA1u);
    assert(cdrom_read_data_sector(&wcd, 229u, cooked) == 0);
    assert(cooked[0] == 0xADu && cooked[1] == 0xAEu);
    cdrom_cue_close(&wcd);
    printf("PASS 5: RIFF/WAVE CDDA header skip + MODE1/2048 + PREGAP exact\n");

    assert(system("rm -rf /tmp/test_cdrom_cue") == 0);
    printf("ALL 5/5 test_cdrom_cue TESTS PASSED!\n");
    return 0;
}
