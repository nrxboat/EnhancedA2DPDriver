/*=============================================================================
 * a2dp_media.h — A2DP media packet formation (RTP + SBC payload header).
 *
 * Specification: A2DP 1.3.2 §4.3.3 and §4.3.4 (pages 22-23).
 *
 * One encoded SBC frame becomes one or more media packets:
 *
 *   +---------------------------+
 *   | RTP header, 12 bytes      |  RFC 3550 §5.1: V=2, P=X=CC=0, M=0
 *   +---------------------------+
 *   | media payload header, 1 B |  Figure 4.3: F S L RFA | nrof_frames
 *   +---------------------------+
 *   | SBC frame (or fragment)   |
 *   +---------------------------+
 *
 * The packet size budget is the L2CAP MTU of the media transport channel.
 * When the frame plus both headers does not fit, the frame is fragmented
 * across packets of equal size except the last (§4.3.4), and the F/S/L bits
 * plus the 4-bit fragment counter describe the split (Figure 4.3).
 *
 * Design choice: one SBC frame per media packet where it fits.  §4.3.4 allows
 * an integral number of frames per packet; one is the lowest-latency choice
 * and needs no jitter-buffer growth to absorb coalescing.
 *===========================================================================*/

#ifndef EAD_A2DP_MEDIA_H
#define EAD_A2DP_MEDIA_H

#include <stdint.h>
#include <stddef.h>

#define A2DP_RTP_HDR_LEN        12
#define A2DP_MEDIA_HDR_LEN       1
#define A2DP_MEDIA_OVERHEAD     (A2DP_RTP_HDR_LEN + A2DP_MEDIA_HDR_LEN)

/* LDAC is a vendor codec (A2DP 1.3.2 §4.7.3/§4.7.4): its media payload is a
 * one-octet header with the same F/S/L | number-of-frames layout as Figure
 * 4.3, followed by one or more LDAC transport frames.  libldac produces the
 * complete transport-frame sequence (including each frame's 3-octet header);
 * the packer below only adds the RTP and payload headers. */
#define A2DP_LDAC_MEDIA_HDR_LEN  1
#define A2DP_LDAC_MAX_FRAMES     15

/* LHDC V5 media payload header (A2DP vendor codec framing, as implemented by
 * PipeWire's a2dp-codec-lhdc.c):
 *   byte 0: latency (bits 1:0) | frame_count (bits 7:2)
 *   byte 1: media sequence number, incremented once per media packet
 * The encoder output is a sequence of complete LHDC frames; it is not
 * fragmented. */
#define A2DP_LHDC_MEDIA_HDR_LEN  2
#define A2DP_LHDC_MAX_FRAMES     63

/* The 4-bit frame/fragment counter of Figure 4.3 caps a split at 15. */
#define A2DP_MAX_FRAGMENTS      15

typedef struct {
    /* configuration */
    uint16_t mtu;               /* max media packet bytes, RTP header included */
    uint8_t  payload_type;      /* RTP dynamic PT chosen for this stream */
    uint32_t ssrc;
    uint16_t samples_per_frame; /* nrof_blocks * nrof_subbands */

    /* stream state, advanced once per packed frame */
    uint16_t seq;
    uint32_t timestamp;
    uint8_t  media_seq;         /* LHDC per-packet media sequence number */
} a2dp_media_t;

typedef struct {
    uint16_t offset;            /* into the caller's output buffer */
    uint16_t len;
} a2dp_pkt_desc_t;

void a2dp_media_init(a2dp_media_t *m, uint16_t mtu, uint8_t payload_type,
                     uint32_t ssrc, uint16_t samples_per_frame);

/* How many packets one SBC frame of this length needs.
 * Returns 0 for an invalid configuration, otherwise 1..A2DP_MAX_FRAGMENTS. */
size_t a2dp_media_packet_count(const a2dp_media_t *m, size_t sbc_len);

/* Pack one SBC frame into consecutive packets.
 *
 *   out/out_cap    destination for every packet, back to back
 *   descs/max_desc descriptors, one per packet (offset into out, length)
 *   n_desc_out     number of descriptors written
 *
 * Returns 0 on success, negative when the frame cannot be packed (MTU too
 * small, would need more than 15 fragments, or the buffer is too small).
 * On success the stream's sequence number advances by one per packet and the
 * timestamp by samples_per_frame; all packets of a fragmented frame carry the
 * same timestamp, per §4.3.3.1.
 */
int a2dp_media_pack_frame(a2dp_media_t *m, const uint8_t *sbc, size_t sbc_len,
                          uint8_t *out, size_t out_cap,
                          a2dp_pkt_desc_t *descs, size_t max_desc,
                          size_t *n_desc_out);

/* Pack an integral number of complete SBC frames into one media packet
 * (A2DP 1.3.2 Figure 4.2(a): RTP header + Figure 4.3 header with the frame
 * count + the concatenated frames; no fragmentation).  The timestamp of the
 * packet is the timestamp of its first frame and advances by
 * frame_count * samples_per_frame after packing.  Used by the pump to halve
 * the BRB send rate for SBC (two frames per packet). */
int a2dp_media_pack_sbc_frames(a2dp_media_t *m, const uint8_t *frames,
                               size_t frame_len, unsigned frame_count,
                               uint8_t *out, size_t out_cap, size_t *out_len);

/* Pack one LDAC frame sequence into a single media packet:
 *   RTP header (12) | LDAC media payload header (1) | frame sequence
 *
 * `frame_num` is the number of LDAC frames in the sequence (1..15); it goes
 * into the low nibble of the payload header and advances the RTP timestamp by
 * frame_num * m->samples_per_frame.  LDAC does not fragment its frames over
 * several packets, so the whole sequence must fit in the MTU.
 * Returns 0 on success, negative if it does not fit or the arguments are bad. */
int a2dp_media_pack_ldac(a2dp_media_t *m, const uint8_t *ldac, size_t ldac_len,
                         unsigned frame_num, uint8_t *out, size_t out_cap,
                         size_t *out_len);

/* Pack one LHDC V5 frame sequence into a single media packet:
 *   RTP header (12) | LHDC media payload header (2) | frame sequence
 *
 * `frame_count` is the number of 5 ms LHDC frames in the sequence (1..63);
 * byte 0 carries it in bits 7:2 with latency bits 1:0 = 0, byte 1 is the
 * per-packet media sequence number.  RTP timestamp advances by
 * frame_count * m->samples_per_frame.  Returns 0 on success, negative if it
 * does not fit or the arguments are bad. */
int a2dp_media_pack_lhdc(a2dp_media_t *m, const uint8_t *lhdc, size_t lhdc_len,
                         unsigned frame_count, uint8_t *out, size_t out_cap,
                         size_t *out_len);

#endif /* EAD_A2DP_MEDIA_H */
