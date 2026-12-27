#ifndef DIR_UTIL_H
#define DIR_UTIL_H

/* Relative path made only of portable components: no "..", drive letters,
 * reserved device names, control characters or trailing dots. */
qboolean Dir_IsSafeRelativePath (const char *path);
/* True as well when the path cannot be examined. */
qboolean Dir_IsLink (const char *path);
/* Includes dangling links and paths that cannot be examined. */
qboolean Dir_Exists (const char *path);
qboolean Dir_Create (const char *path);
qboolean Dir_CreateParents (const char *path);
/* Fails when the destination exists. */
qboolean Dir_Move (const char *from, const char *to);
/* Fails when the directory cannot be read or the callback returns false. */
typedef qboolean (*dir_visit_t) (const char *name, const char *path, qboolean directory, void *context);
qboolean Dir_Visit (const char *path, dir_visit_t visit, void *context);
/* Stops at links instead of following or removing them. */
qboolean Dir_RemoveTree (const char *path);
qboolean Dir_FileInfo (const char *path, uint64_t *size, int64_t *mtime);
qboolean Dir_FreeSpace (const char *path, uint64_t *bytes);
qboolean Dir_LinkOrCopy (const char *from, const char *to);

#endif
