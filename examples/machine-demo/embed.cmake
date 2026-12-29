# The bytes of IN as numbers for an array in C: cmake -DIN=file -DOUT=file.inc -P embed.cmake
file(READ "${IN}" _hex HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _bytes "${_hex}")
string(REGEX REPLACE "(................................................................................)" "\\1\n" _bytes "${_bytes}")
file(WRITE "${OUT}" "${_bytes}\n")
