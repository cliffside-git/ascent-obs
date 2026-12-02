#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Who signed a file, for the per-try hook log line. Fills `signer` with the
 * leaf certificate's display name ("OBS Project, LLC", "Cliffside", or
 * "unsigned") and `valid` with whether WinVerifyTrust accepts the signature
 * (no network: revocation isn't checked). Results are cached per path. */
void hook_file_signer(const char *path, char *signer, size_t signer_len,
		      bool *valid);

/* The file's version resource as "a.b.c.d", or "" if it has none. */
void hook_file_version(const char *path, char *version, size_t version_len);

#ifdef __cplusplus
}
#endif
