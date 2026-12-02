#include <windows.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <softpub.h>
#include <string.h>
#include <util/platform.h>
#include <util/bmem.h>
#include <util/threading.h>
#include <util/windows/win-version.h>

#include "hook-signer.h"

#pragma comment(lib, "wintrust.lib")
#pragma comment(lib, "crypt32.lib")

#define CACHE_SIZE 8

struct signer_entry {
	char path[MAX_PATH];
	/* the file as it was when checked: a replaced file is checked again */
	uint64_t size;
	uint64_t write_time;
	char signer[128];
	bool valid;
};

static struct signer_entry cache[CACHE_SIZE];
static size_t cache_next;
static SRWLOCK cache_lock = SRWLOCK_INIT;

static bool verify_trust(const wchar_t *path)
{
	WINTRUST_FILE_INFO file = {0};
	file.cbStruct = sizeof(file);
	file.pcwszFilePath = path;

	GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
	WINTRUST_DATA data = {0};
	data.cbStruct = sizeof(data);
	data.dwUIChoice = WTD_UI_NONE;
	data.fdwRevocationChecks = WTD_REVOKE_NONE;
	data.dwUnionChoice = WTD_CHOICE_FILE;
	data.pFile = &file;
	data.dwStateAction = WTD_STATEACTION_VERIFY;
	data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;

	LONG status = WinVerifyTrust(NULL, &action, &data);

	data.dwStateAction = WTD_STATEACTION_CLOSE;
	WinVerifyTrust(NULL, &action, &data);
	return status == ERROR_SUCCESS;
}

static bool read_signer(const wchar_t *path, char *signer, size_t signer_len)
{
	HCERTSTORE store = NULL;
	HCRYPTMSG msg = NULL;
	PCMSG_SIGNER_INFO info = NULL;
	PCCERT_CONTEXT cert = NULL;
	DWORD size = 0;
	bool found = false;
	CERT_INFO cert_info = {0};

	if (!CryptQueryObject(CERT_QUERY_OBJECT_FILE, path,
			      CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED,
			      CERT_QUERY_FORMAT_FLAG_BINARY, 0, NULL, NULL,
			      NULL, &store, &msg, NULL))
		goto done;

	if (!CryptMsgGetParam(msg, CMSG_SIGNER_INFO_PARAM, 0, NULL, &size) ||
	    !size)
		goto done;
	info = bmalloc(size);
	if (!CryptMsgGetParam(msg, CMSG_SIGNER_INFO_PARAM, 0, info, &size))
		goto done;

	cert_info.Issuer = info->Issuer;
	cert_info.SerialNumber = info->SerialNumber;
	cert = CertFindCertificateInStore(store, X509_ASN_ENCODING |
							 PKCS_7_ASN_ENCODING,
					  0, CERT_FIND_SUBJECT_CERT, &cert_info,
					  NULL);
	if (!cert)
		goto done;

	found = CertGetNameStringA(cert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0,
				   NULL, signer, (DWORD)signer_len) > 1;

done:
	if (cert)
		CertFreeCertificateContext(cert);
	bfree(info);
	if (msg)
		CryptMsgClose(msg);
	if (store)
		CertCloseStore(store, 0);
	return found;
}

void hook_file_signer(const char *path, char *signer, size_t signer_len,
		      bool *valid)
{
	*valid = false;
	strncpy(signer, "unsigned", signer_len - 1);
	signer[signer_len - 1] = 0;
	if (!path || !*path)
		return;

	wchar_t *wpath = NULL;
	if (!os_utf8_to_wcs_ptr(path, 0, &wpath))
		return;
	WIN32_FILE_ATTRIBUTE_DATA attr = {0};
	if (!GetFileAttributesExW(wpath, GetFileExInfoStandard, &attr)) {
		bfree(wpath);
		return;
	}
	uint64_t size = ((uint64_t)attr.nFileSizeHigh << 32) |
			attr.nFileSizeLow;
	uint64_t write_time =
		((uint64_t)attr.ftLastWriteTime.dwHighDateTime << 32) |
		attr.ftLastWriteTime.dwLowDateTime;

	AcquireSRWLockShared(&cache_lock);
	for (size_t i = 0; i < CACHE_SIZE; i++) {
		if (strcmp(cache[i].path, path) == 0 &&
		    cache[i].size == size &&
		    cache[i].write_time == write_time) {
			strncpy(signer, cache[i].signer, signer_len - 1);
			*valid = cache[i].valid;
			ReleaseSRWLockShared(&cache_lock);
			bfree(wpath);
			return;
		}
	}
	ReleaseSRWLockShared(&cache_lock);

	char name[128];
	if (read_signer(wpath, name, sizeof(name))) {
		strncpy(signer, name, signer_len - 1);
		*valid = verify_trust(wpath);
	}
	bfree(wpath);

	if (strlen(path) < MAX_PATH) {
		AcquireSRWLockExclusive(&cache_lock);
		struct signer_entry *e = &cache[cache_next++ % CACHE_SIZE];
		strcpy(e->path, path);
		e->size = size;
		e->write_time = write_time;
		strncpy(e->signer, signer, sizeof(e->signer) - 1);
		e->signer[sizeof(e->signer) - 1] = 0;
		e->valid = *valid;
		ReleaseSRWLockExclusive(&cache_lock);
	}
}

void hook_file_version(const char *path, char *version, size_t version_len)
{
	struct win_version_info ver = {0};
	wchar_t *wpath = NULL;

	version[0] = 0;
	if (!path || !os_utf8_to_wcs_ptr(path, 0, &wpath))
		return;
	if (get_dll_ver(wpath, &ver))
		snprintf(version, version_len, "%d.%d.%d.%d", ver.major,
			 ver.minor, ver.build, ver.revis);
	bfree(wpath);
}
