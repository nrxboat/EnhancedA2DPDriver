/*=============================================================================
 * sbc_tables.c — SBC tables sourced from the A2DP specification
 *
 * This file exists so that the boundary between "code we wrote" and "data the
 * spec publishes" is visible in one place.
 *
 * Every table below was transcribed from the local copy of
 * "Advanced Audio Distribution Profile Specification" (a2dp_457083.pdf,
 * Appendix B "Technical Specification of SBC"), not from any implementation.
 * Keep it that way: a table reconstructed from another encoder, or extracted
 * from a compiled binary, breaches the project's clean-room boundary and
 * taints the whole implementation.
 *===========================================================================*/

#include "sbc.h"

/*-----------------------------------------------------------------------------
 * Scale factors
 *
 * A2DP Appendix B, 12.6.2 (page 55):
 *
 *     scalefactor[ch][sb] = pow(2.0, (scale_factor[ch][sb] + 1))
 *
 * so the *value* applied to a subband is 2^(4-bit-field + 1): 2, 4, 8, ...
 * 65536.  There is no printed table for these; the formula is the definition,
 * and the values below are that formula evaluated over the 16 field states.
 *
 * Note the range: 65536 is the only factor that can represent a subband whose
 * largest sample is full-scale negative (-32768), which is consistent with the
 * filterbank's unity gain in the PCM domain (12.7.1 / 12.6.6 flow diagrams).
 *---------------------------------------------------------------------------*/
const int32_t sbc_scale_factor_table[16] = {
    2, 4, 8, 16, 32, 64, 128, 256,
    512, 1024, 2048, 4096, 8192, 16384, 32768, 65536
};

/*-----------------------------------------------------------------------------
 * Filter prototypes — A2DP Appendix B, Tables 12.23 and 12.24
 *
 * The specification gives one prototype per subband count, printed row-wise:
 *
 *   Table 12.23 "Filter coefficients for four subbands" — Proto_4_40, 40 taps
 *   Table 12.24 "Filter coefficients for eight subbands" — Proto_8_80, 80 taps
 *
 * Transcribed verbatim, in the printed order, signs included.  The prototype
 * is *not* tap-symmetric (the specification's second quarter carries sign
 * flips), so never "normalise" or re-order these values.  The windowing steps
 * that consume them apply their own scaling (x -4 for four subbands, x -8 for
 * eight — Appendix B 12.6.3 / 12.7.1).
 *---------------------------------------------------------------------------*/

/* Table 12.23 — Proto_4_40 (page 67), row-wise. */
const double sbc_proto_4_40[SBC_PROTO_LEN_4] = {
    0.00000000E+00, 5.36548976E-04, 1.49188357E-03, 2.73370904E-03,
    3.83720193E-03, 3.89205149E-03, 1.86581691E-03, -3.06012286E-03,
    1.09137620E-02, 2.04385087E-02, 2.88757392E-02, 3.21939290E-02,
    2.58767811E-02, 6.13245186E-03, -2.88217274E-02, -7.76463494E-02,
    1.35593274E-01, 1.94987841E-01, 2.46636662E-01, 2.81828203E-01,
    2.94315332E-01, 2.81828203E-01, 2.46636662E-01, 1.94987841E-01,
    -1.35593274E-01, -7.76463494E-02, -2.88217274E-02, 6.13245186E-03,
    2.58767811E-02, 3.21939290E-02, 2.88757392E-02, 2.04385087E-02,
    -1.09137620E-02, -3.06012286E-03, 1.86581691E-03, 3.89205149E-03,
    3.83720193E-03, 2.73370904E-03, 1.49188357E-03, 5.36548976E-04
};

/* Table 12.24 — Proto_8_80 (page 68), row-wise. */
const double sbc_proto_8_80[SBC_PROTO_LEN_8] = {
    0.00000000E+00, 1.56575398E-04, 3.43256425E-04, 5.54620202E-04,
    8.23919506E-04, 1.13992507E-03, 1.47640169E-03, 1.78371725E-03,
    2.01182542E-03, 2.10371989E-03, 1.99454554E-03, 1.61656283E-03,
    9.02154502E-04, -1.78805361E-04, -1.64973098E-03, -3.49717454E-03,
    5.65949473E-03, 8.02941163E-03, 1.04584443E-02, 1.27472335E-02,
    1.46525263E-02, 1.59045603E-02, 1.62208471E-02, 1.53184106E-02,
    1.29371806E-02, 8.85757540E-03, 2.92408442E-03, -4.91578024E-03,
    -1.46404076E-02, -2.61098752E-02, -3.90751381E-02, -5.31873032E-02,
    6.79989431E-02, 8.29847578E-02, 9.75753918E-02, 1.11196689E-01,
    1.23264548E-01, 1.33264415E-01, 1.40753505E-01, 1.45389847E-01,
    1.46955068E-01, 1.45389847E-01, 1.40753505E-01, 1.33264415E-01,
    1.23264548E-01, 1.11196689E-01, 9.75753918E-02, 8.29847578E-02,
    -6.79989431E-02, -5.31873032E-02, -3.90751381E-02, -2.61098752E-02,
    -1.46404076E-02, -4.91578024E-03, 2.92408442E-03, 8.85757540E-03,
    1.29371806E-02, 1.53184106E-02, 1.62208471E-02, 1.59045603E-02,
    1.46525263E-02, 1.27472335E-02, 1.04584443E-02, 8.02941163E-03,
    -5.65949473E-03, -3.49717454E-03, -1.64973098E-03, -1.78805361E-04,
    9.02154502E-04, 1.61656283E-03, 1.99454554E-03, 2.10371989E-03,
    2.01182542E-03, 1.78371725E-03, 1.47640169E-03, 1.13992507E-03,
    8.23919506E-04, 5.54620202E-04, 3.43256425E-04, 1.56575398E-04
};

/*-----------------------------------------------------------------------------
 * Bit-allocation offsets — A2DP Appendix B, Tables 12.21 and 12.22
 *
 * Indexed [subband][sampling frequency], with the columns in the
 * specification's order: 16000, 32000, 44100, 48000 Hz — which happens to be
 * exactly the SBC_SF_* enum.  A negative offset raises that subband's
 * allocation priority (the encoder subtracts it when computing the bit need
 * for the loudness allocation method); zero leaves it neutral.
 *---------------------------------------------------------------------------*/

/* Table 12.21 — offset table for four subbands. */
const int8_t sbc_offset4[4][4] = {
    { -1, -2, -2, -2 },   /* sb = 0 */
    {  0,  0,  0,  0 },   /* sb = 1 */
    {  0,  0,  0,  0 },   /* sb = 2 */
    {  0,  1,  1,  1 }    /* sb = 3 */
};

/* Table 12.22 — offset table for eight subbands. */
const int8_t sbc_offset8[8][4] = {
    { -2, -3, -4, -4 },   /* sb = 0 */
    {  0,  0,  0,  0 },   /* sb = 1 */
    {  0,  0,  0,  0 },   /* sb = 2 */
    {  0,  0,  0,  0 },   /* sb = 3 */
    {  0,  0,  0,  0 },   /* sb = 4 */
    {  0,  0,  0,  0 },   /* sb = 5 */
    {  0,  1,  1,  1 },   /* sb = 6 */
    {  1,  2,  2,  2 }    /* sb = 7 */
};

/*-----------------------------------------------------------------------------
 * Verification before the first on-air test
 *
 * These tables are trivially testable without Bluetooth hardware: encode a
 * known signal, decode it with an independent SBC decoder, and check the
 * round trip.  A wrong table shows up as broadband noise, which is easy to
 * misattribute to the radio link.  Do that before the first live stream.
 *---------------------------------------------------------------------------*/
