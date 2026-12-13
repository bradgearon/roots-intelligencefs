file(READ "${INPUT}" HEXDATA HEX)
string(REGEX REPLACE "(..)" "0x\\1," BYTES "${HEXDATA}")
file(WRITE "${OUTPUT}" "alignas(4) static const unsigned char ranf_chain_spv[] = {${BYTES}};\n")
