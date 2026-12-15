#include <windows.h>
#include <strsafe.h>
#include <shlobj.h>
#include <aclapi.h>
#include <sddl.h>
#include <obs-module.h>
#include <util/windows/win-version.h>
#include <util/platform.h>
#include <util/c99defs.h>
#include <util/base.h>
#include <util/bmem.h>
#include <stdio.h>
#include "hook-profile.h"

/* ------------------------------------------------------------------------- */
/* helper funcs                                                              */

static bool has_elevation_internal()
{
	SID_IDENTIFIER_AUTHORITY sia = SECURITY_NT_AUTHORITY;
	PSID sid = NULL;
	BOOL elevated = false;
	BOOL success;

	success = AllocateAndInitializeSid(&sia, 2, SECURITY_BUILTIN_DOMAIN_RID,
					   DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0,
					   0, 0, &sid);
	if (success && sid) {
		CheckTokenMembership(NULL, sid, &elevated);
		FreeSid(sid);
	}

	return elevated;
}

static bool has_elevation()
{
	static bool elevated = false;
	static bool initialized = false;
	if (!initialized) {
		elevated = has_elevation_internal();
		initialized = true;
	}

	return elevated;
}

static bool add_aap_perms(const wchar_t *dir)
{
	PSECURITY_DESCRIPTOR sd = NULL;
	SID *aap_sid = NULL;
	SID *bu_sid = NULL;
	PACL new_dacl1 = NULL;
	PACL new_dacl2 = NULL;
	bool success = false;

	PACL dacl;
	if (GetNamedSecurityInfoW(dir, SE_FILE_OBJECT,
				  DACL_SECURITY_INFORMATION, NULL, NULL, &dacl,
				  NULL, &sd) != ERROR_SUCCESS) {
		goto fail;
	}

	EXPLICIT_ACCESSW ea = {0};
	ea.grfAccessPermissions = GENERIC_READ | GENERIC_EXECUTE;
	ea.grfAccessMode = GRANT_ACCESS;
	ea.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
	ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;

	/* ALL_APP_PACKAGES */
	ConvertStringSidToSidW(L"S-1-15-2-1", &aap_sid);
	ea.Trustee.ptstrName = (wchar_t *)aap_sid;

	if (SetEntriesInAclW(1, &ea, dacl, &new_dacl1) != ERROR_SUCCESS) {
		goto fail;
	}

	// ASCENT_EDIT: OBS hook flavour (other users read, never replace, the DLL
	// we inject into games; upstream also granted GENERIC_WRITE here)
	ea.grfAccessPermissions = GENERIC_READ | GENERIC_EXECUTE;

	/* BUILTIN_USERS */
	ConvertStringSidToSidW(L"S-1-5-32-545", &bu_sid);
	ea.Trustee.ptstrName = (wchar_t *)bu_sid;

	DWORD s = SetEntriesInAclW(1, &ea, new_dacl1, &new_dacl2);
	if (s != ERROR_SUCCESS) {
		goto fail;
	}

	if (SetNamedSecurityInfoW((wchar_t *)dir, SE_FILE_OBJECT,
				  DACL_SECURITY_INFORMATION, NULL, NULL,
				  new_dacl2, NULL) != ERROR_SUCCESS) {
		goto fail;
	}

	success = true;
fail:
	if (sd)
		LocalFree(sd);
	if (new_dacl1)
		LocalFree(new_dacl1);
	if (new_dacl2)
		LocalFree(new_dacl2);
	if (aap_sid)
		LocalFree(aap_sid);
	if (bu_sid)
		LocalFree(bu_sid);
	return success;
}

static inline bool file_exists(const wchar_t *path)
{
	WIN32_FIND_DATAW wfd;
	HANDLE h = FindFirstFileW(path, &wfd);
	if (h == INVALID_HANDLE_VALUE)
		return false;
	FindClose(h);
	return true;
}

#define get_programdata_path(path, subpath)                        \
	do {                                                       \
		SHGetFolderPathW(NULL, CSIDL_COMMON_APPDATA, NULL, \
				 SHGFP_TYPE_CURRENT, path);        \
		StringCbCatW(path, sizeof(path), L"\\");           \
		StringCbCatW(path, sizeof(path), subpath);         \
	} while (false)

#define make_filename(str, name, ext)                                \
	do {                                                         \
		StringCbCatW(str, sizeof(str), name);                \
		StringCbCatW(str, sizeof(str), b64 ? L"64" : L"32"); \
		StringCbCatW(str, sizeof(str), ext);                 \
	} while (false)

/* ------------------------------------------------------------------------- */
/* function to get the path to the hook                                      */

// ASCENT_EDIT_START: OBS hook flavour
/* Our own hook always loads from the module folder. (The upstream code here
 * copied data/.../graphics-hookNN.dll into %ProgramData%\obs-studio-hook and
 * registered OBS's Vulkan layer path. We never ship a file by that name at
 * that place, so it never ran; it is removed so that OBS's own files, which
 * now ship under obs/, can never be copied over a real OBS install's copy.) */
char *get_hook_path(bool b64)
{
	return obs_module_file(b64 ? RECORDER_FILE_PREFIX "-graphics-hook64.dll"
				   : RECORDER_FILE_PREFIX "-graphics-hook32.dll");
}

/* OBS's unmodified hook is copied to a folder of our own, never OBS's
 * obs-studio-hook folder. Loading it from ProgramData is what OBS does, lets
 * sandboxed (AppContainer) games read it, and keeps the recorder library
 * folder free of a DLL a game holds open, so library updates never fail on
 * it. The copy keeps OBS's signature (Authenticode covers content, not path). */
#ifdef RECORDER_BRAND_CATCHTHAT
#define OBS_HOOK_PROGRAMDATA_DIR L"catchthat-obs-hook\\"
#else
#define OBS_HOOK_PROGRAMDATA_DIR L"ascent-obs-hook\\"
#endif

static bool programdata_obs64_hook_exists = false;
static bool programdata_obs32_hook_exists = false;

static bool files_equal(const wchar_t *a, const wchar_t *b);

char *get_profile_hook_path(const struct hook_profile *profile, bool b64)
{
	if (profile->flavor != HOOK_FLAVOR_OBS)
		return get_hook_path(b64);

	char *module =
		obs_module_file(b64 ? profile->hook_dll64 : profile->hook_dll32);

	if (module && ((b64 && programdata_obs64_hook_exists) ||
		       (!b64 && programdata_obs32_hook_exists))) {
		wchar_t path[MAX_PATH];
		wchar_t *module_w = NULL;
		bool same = false;
		get_programdata_path(path, OBS_HOOK_PROGRAMDATA_DIR);
		make_filename(path, L"graphics-hook", L".dll");
		/* checked again at every injection: the copy sits in a shared
		 * folder, so make sure it is still OBS's file before a game
		 * loads it */
		if (os_utf8_to_wcs_ptr(module, 0, &module_w))
			same = files_equal(path, module_w);
		bfree(module_w);
		if (same) {
			char *path_utf8 = NULL;
			os_wcs_to_utf8_ptr(path, 0, &path_utf8);
			bfree(module);
			return path_utf8;
		}
		blog(LOG_WARNING,
		     "[game-capture] ProgramData copy of OBS's hook no longer "
		     "matches %s; using the module folder copy",
		     module);
	}

	return module;
}

static bool files_equal(const wchar_t *a, const wchar_t *b)
{
	char *data_a = NULL, *data_b = NULL;
	size_t size_a = 0, size_b = 0;
	bool equal = false;
	FILE *fa = _wfopen(a, L"rb");
	FILE *fb = _wfopen(b, L"rb");

	if (!fa || !fb)
		goto done;

	fseek(fa, 0, SEEK_END);
	fseek(fb, 0, SEEK_END);
	size_a = (size_t)ftell(fa);
	size_b = (size_t)ftell(fb);
	if (size_a != size_b || size_a == 0 || size_a > 64 * 1024 * 1024)
		goto done;
	fseek(fa, 0, SEEK_SET);
	fseek(fb, 0, SEEK_SET);

	data_a = bmalloc(size_a);
	data_b = bmalloc(size_b);
	equal = fread(data_a, 1, size_a, fa) == size_a &&
		fread(data_b, 1, size_b, fb) == size_b &&
		memcmp(data_a, data_b, size_a) == 0;

done:
	bfree(data_a);
	bfree(data_b);
	if (fa)
		fclose(fa);
	if (fb)
		fclose(fb);
	return equal;
}

static bool update_obs_hook_file(bool b64)
{
	wchar_t dir[MAX_PATH];
	wchar_t dst[MAX_PATH];
	wchar_t *src = NULL;
	bool ok = false;

	char *src_utf8 = obs_module_file(b64 ? OBS_HOOK_DIR "graphics-hook64.dll"
					     : OBS_HOOK_DIR "graphics-hook32.dll");
	if (!src_utf8)
		return false;
	os_utf8_to_wcs_ptr(src_utf8, 0, &src);
	bfree(src_utf8);
	if (!src || !file_exists(src))
		goto done;

	get_programdata_path(dir, OBS_HOOK_PROGRAMDATA_DIR);
	StringCbCopyW(dst, sizeof(dst), dir);
	make_filename(dst, L"graphics-hook", L".dll");

	/* every start, also when the copy is already current: app-container
	 * (UWP) games can only load the hook if their group may read it. Fails
	 * harmlessly when another account created the folder. */
	CreateDirectoryW(dir, NULL);
	add_aap_perms(dir);

	if (file_exists(dst) && files_equal(src, dst)) {
		ok = true;
		goto done;
	}

	/* fails while a game still holds an older copy: then this session
	 * loads OBS's hook from the module folder instead */
	ok = !!CopyFileW(src, dst, false) && files_equal(src, dst);
	if (!ok)
		blog(LOG_WARNING,
		     "[game-capture] could not copy OBS's %s-bit hook to "
		     "ProgramData (%lu); using the module folder copy",
		     b64 ? "64" : "32", GetLastError());

done:
	bfree(src);
	return ok;
}
// ASCENT_EDIT_END: OBS hook flavour

/* ------------------------------------------------------------------------- */
/* initialization                                                            */

void init_hook_files()
{
	// ASCENT_EDIT: OBS hook flavour
	programdata_obs64_hook_exists = update_obs_hook_file(true);
	programdata_obs32_hook_exists = update_obs_hook_file(false);
}
