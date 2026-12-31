# Writes the SHA-256 of FILE into OUT, as 64 hexadecimal digits and nothing else.
file(SHA256 "${FILE}" hash)
file(WRITE "${OUT}" "${hash}")
