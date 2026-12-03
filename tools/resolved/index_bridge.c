#include "dobutsutable.h"

#include <stdint.h>
#include <string.h>

size_t resolved_entries(void) {
    return POSITION_TOTAL_COUNT;
}

// Negative offset denotes adjacent lions (an immediate win for the mover).
int resolved_offset(const unsigned char pieces[8], unsigned status) {
    struct position position;
    memcpy(position.pieces, pieces, 8);
    position.status = status;
    position.map = 0;
    poscode code;
    encode_position(&code, &position);
    return code.lionpos < LIONPOS_COUNT ? (int)position_offset(code) : -1;
}

// Iterate dense offsets for independent forward verification.
// Returns 0 for ownership aliases that cannot be emitted by the encoder.
int resolved_decode(unsigned ownership,
                    unsigned cohort,
                    unsigned lion,
                    unsigned map,
                    unsigned char pieces[8],
                    unsigned* status,
                    unsigned* offset) {
    poscode code = {ownership, cohort, lion, map};
    if (!has_valid_ownership(code)) {
        return 0;
    }
    struct position position;
    decode_poscode(&position, code);
    memcpy(pieces, position.pieces, 8);
    *status = position.status;
    *offset = position_offset(code);
    return 1;
}

unsigned resolved_cohort_maps(unsigned cohort) {
    return cohort_size[cohort].size;
}

unsigned resolved_lion_pairs(void) {
    return LIONPOS_COUNT;
}
