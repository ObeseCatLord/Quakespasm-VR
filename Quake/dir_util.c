/* Directory helpers shared by the installers. They keep no state, so worker
 * threads may call them. */
#include "quakedef.h"
#include "dir_util.h"

#include <errno.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/statvfs.h>
#endif

/* Archive member paths: relative, portable components only. */
static qboolean Dir_PathComponent (const char *name, size_t len)
{
	char stem[16];
	size_t i = 0, j;

	if (!len || len > 255 || name[len - 1] == '.' || name[len - 1] == ' ')
		return false;
#ifdef _WIN32
	if (!MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, name, (int)len, NULL, 0))
		return false;
#endif
	for (j = 0; j < len; j++)
		if ((unsigned char)name[j] < 32 || strchr ("\\/:*?\"<>|;", name[j]))
			return false;
	while (i < len && i < sizeof (stem) - 1 && name[i] != '.')
	{
		stem[i] = name[i];
		i++;
	}
	stem[i] = 0;
	if (!q_strcasecmp (stem, "con") || !q_strcasecmp (stem, "prn") ||
		!q_strcasecmp (stem, "aux") || !q_strcasecmp (stem, "nul"))
		return false;
	if (i == 4 && (!q_strncasecmp (stem, "com", 3) || !q_strncasecmp (stem, "lpt", 3)) &&
		stem[3] >= '0' && stem[3] <= '9')
		return false;
	return true;
}

qboolean Dir_IsSafeRelativePath (const char *path)
{
	const char *p = path;
	int depth = 0;

	if (!*p || strlen (p) >= MAX_OSPATH)
		return false;
	while (*p)
	{
		const char *end = strchr (p, '/');
		size_t len = end ? (size_t)(end - p) : strlen (p);
		if (++depth > 32 || !Dir_PathComponent (p, len))
			return false;
		p += len;
		if (*p)
			p++;
	}
	return true;
}

/* Refuse links/reparse points rather than following them out of the stage. */
qboolean Dir_IsLink (const char *path)
{
#ifdef _WIN32
	wchar_t wide[MAX_OSPATH];
	DWORD attributes;
	if (!MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, countof (wide)))
		return true;
	attributes = GetFileAttributesW (wide);
	return attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
	struct stat st;
	return lstat (path, &st) || (!S_ISREG (st.st_mode) && !S_ISDIR (st.st_mode));
#endif
}

/* Include dangling links and inaccessible paths in the existence check. */
qboolean Dir_Exists (const char *path)
{
#ifdef _WIN32
	wchar_t wide[MAX_OSPATH];
	DWORD error;
	if (!MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, countof (wide)))
		return true;
	if (GetFileAttributesW (wide) != INVALID_FILE_ATTRIBUTES)
		return true;
	error = GetLastError ();
	return error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND;
#else
	struct stat st;
	return lstat (path, &st) == 0 || errno != ENOENT;
#endif
}

qboolean Dir_Create (const char *path)
{
#ifdef _WIN32
	wchar_t wide[MAX_OSPATH];
	return MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, countof (wide)) &&
		CreateDirectoryW (wide, NULL);
#else
	return mkdir (path, 0777) == 0;
#endif
}

static qboolean Dir_RemoveEmpty (const char *path)
{
#ifdef _WIN32
	wchar_t wide[MAX_OSPATH];
	return MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, countof (wide)) &&
		RemoveDirectoryW (wide);
#else
	return rmdir (path) == 0;
#endif
}

/* Publish a complete directory without replacing an existing destination. */
qboolean Dir_Move (const char *from, const char *to)
{
#ifdef _WIN32
	wchar_t source[MAX_OSPATH], destination[MAX_OSPATH];
#endif
	if (Dir_Exists (to))
		return false;
#ifdef _WIN32
	return MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, from, -1, source, countof (source)) &&
		MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, to, -1, destination, countof (destination)) &&
		MoveFileExW (source, destination, 0);
#else
	return rename (from, to) == 0;
#endif
}

/* An unreadable directory must fail rather than look empty. */
qboolean Dir_Visit (const char *path, dir_visit_t visit, void *context)
{
	qboolean ok = true;
	char child[MAX_OSPATH];
	qboolean directory;
#ifdef _WIN32
	char pattern[MAX_OSPATH], name[MAX_OSPATH];
	wchar_t wide[MAX_OSPATH];
	WIN32_FIND_DATAW data;
	HANDLE handle;

	if ((size_t)q_snprintf (pattern, sizeof (pattern), "%s/*", path) >= sizeof (pattern) ||
		!MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, pattern, -1, wide, countof (wide)))
		return false;
	handle = FindFirstFileW (wide, &data);
	if (handle == INVALID_HANDLE_VALUE)
		return GetLastError () == ERROR_FILE_NOT_FOUND && Sys_FileType (path) == FS_ENT_DIRECTORY;
	do
	{
		if (!WideCharToMultiByte (CP_UTF8, 0, data.cFileName, -1, name, sizeof (name), NULL, NULL))
		{
			ok = false;
			break;
		}
		directory = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
	struct stat st;
	struct dirent *entry;
	const char *name;
	DIR *handle = opendir (path);

	if (!handle)
		return false;
	for (;;)
	{
		errno = 0;
		entry = readdir (handle);
		if (!entry)
		{
			ok = errno == 0;
			break;
		}
		name = entry->d_name;
#endif
		if (!strcmp (name, ".") || !strcmp (name, ".."))
			continue;
		if ((size_t)q_snprintf (child, sizeof (child), "%s/%s", path, name) >= sizeof (child))
		{
			ok = false;
			break;
		}
#ifndef _WIN32
		if (lstat (child, &st))
		{
			ok = false;
			break;
		}
		directory = S_ISDIR (st.st_mode);
#endif
		if (!visit (name, child, directory, context))
		{
			ok = false;
			break;
		}
#ifdef _WIN32
	} while (FindNextFileW (handle, &data));
	if (ok)
		ok = GetLastError () == ERROR_NO_MORE_FILES;
	FindClose (handle);
#else
	}
	closedir (handle);
#endif
	return ok;
}

static qboolean Dir_RemoveEntry (const char *name, const char *path, qboolean directory, void *context)
{
	(void)name; (void)context;
	if (Dir_IsLink (path))
		return false;
	return directory ? Dir_RemoveTree (path) : Sys_remove (path) == 0;
}

qboolean Dir_RemoveTree (const char *path)
{
	return !Dir_IsLink (path) &&
		Dir_Visit (path, Dir_RemoveEntry, NULL) &&
		Dir_RemoveEmpty (path);
}

/* 64-bit size and modification time of a regular file, following links. */
qboolean Dir_FileInfo (const char *path, uint64_t *size, int64_t *mtime)
{
#ifdef _WIN32
	wchar_t wide[MAX_OSPATH];
	WIN32_FILE_ATTRIBUTE_DATA data;
	if (!MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, countof (wide)) ||
		!GetFileAttributesExW (wide, GetFileExInfoStandard, &data) ||
		(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
		return false;
	*size = ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
	*mtime = (int64_t)(((uint64_t)data.ftLastWriteTime.dwHighDateTime << 32) | data.ftLastWriteTime.dwLowDateTime);
	return true;
#else
	struct stat st;
	if (stat (path, &st) || !S_ISREG (st.st_mode))
		return false;
	*size = (uint64_t)st.st_size;
	*mtime = (int64_t)st.st_mtime;
	return true;
#endif
}

/* Free bytes on the volume holding an existing directory. */
qboolean Dir_FreeSpace (const char *path, uint64_t *bytes)
{
#ifdef _WIN32
	wchar_t wide[MAX_OSPATH];
	ULARGE_INTEGER available;
	if (!MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, countof (wide)) ||
		!GetDiskFreeSpaceExW (wide, &available, NULL, NULL))
		return false;
	*bytes = available.QuadPart;
	return true;
#else
	struct statvfs fs;
	if (statvfs (path, &fs))
		return false;
	*bytes = (uint64_t)fs.f_bavail * fs.f_frsize;
	return true;
#endif
}

/* Create every missing parent directory of a file path. */
qboolean Dir_CreateParents (const char *path)
{
	char dir[MAX_OSPATH];
	size_t i;

	if (q_strlcpy (dir, path, sizeof (dir)) >= sizeof (dir))
		return false;
	for (i = 1; dir[i]; ++i)
	{
		if (dir[i] != '/' && dir[i] != '\\')
			continue;
		if (dir[i - 1] == ':' || dir[i - 1] == '/' || dir[i - 1] == '\\')
			continue;
		const char separator = dir[i];
		dir[i] = 0;
		if (Sys_FileType (dir) != FS_ENT_DIRECTORY && !Dir_Create (dir) &&
			Sys_FileType (dir) != FS_ENT_DIRECTORY)
			return false;
		dir[i] = separator;
	}
	return true;
}

/* A second name for the same file where the volume allows it, a copy otherwise.
 * Never replaces an existing destination. */
qboolean Dir_LinkOrCopy (const char *from, const char *to)
{
#ifdef _WIN32
	wchar_t source[MAX_OSPATH], destination[MAX_OSPATH];
	if (!MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, from, -1, source, countof (source)) ||
		!MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, to, -1, destination, countof (destination)))
		return false;
	return CreateHardLinkW (destination, source, NULL) || CopyFileW (source, destination, TRUE);
#else
	/* Link the file itself rather than a link to it. */
	if (!linkat (AT_FDCWD, from, AT_FDCWD, to, AT_SYMLINK_FOLLOW))
		return true;
	if (errno == EEXIST)
		return false;
	FILE *in = fopen (from, "rb"), *out = in ? fopen (to, "wbx") : NULL;
	qboolean ok = out != NULL;
	if (ok)
	{
		static const size_t chunk = 256 * 1024;
		char *buffer = (char *)malloc (chunk);
		size_t count;
		ok = buffer != NULL;
		while (ok && (count = fread (buffer, 1, chunk, in)) > 0)
			ok = fwrite (buffer, 1, count, out) == count;
		ok = ok && !ferror (in);
		free (buffer);
		if (fclose (out))
			ok = false;
		if (!ok)
			remove (to);
	}
	if (in)
		fclose (in);
	return ok;
#endif
}
