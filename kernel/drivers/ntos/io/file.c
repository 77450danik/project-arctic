// SPDX-License-Identifier: LGPL-2.1-or-later
/*
 * Server-side file management
 *
 * Copyright (C) 1998 Alexandre Julliard
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#include "ntos.h"  /* ntos: all that the server's headers and the C library gave */

#ifdef HAVE_UTIME_H
#endif

static const WCHAR file_name[] = {'F','i','l','e'};

struct type_descr file_type =
{
    { file_name, sizeof(file_name) },   /* name */
    FILE_ALL_ACCESS,                    /* valid_access */
    {                                   /* mapping */
        FILE_GENERIC_READ,
        FILE_GENERIC_WRITE,
        FILE_GENERIC_EXECUTE,
        FILE_ALL_ACCESS
    },
};

struct nt_file
{
    struct object       obj;            /* object header */
    struct nt_fd          *fd;             /* file descriptor for this file */
    unsigned int        access;         /* file access (FILE_READ_DATA etc.) */
    mode_t              mode;           /* file stat.st_mode */
    uid_t               uid;            /* file stat.st_uid */
    struct list         kernel_object;  /* list of kernel object pointers */
};

static void file_dump( struct object *obj, int verbose );
static struct nt_fd *file_get_fd( struct object *obj );
static struct security_descriptor *file_get_sd( struct object *obj );
static int file_set_sd( struct object *obj, const struct security_descriptor *sd, unsigned int set_info );
static struct object *file_lookup_name( struct object *obj, struct unicode_str *name,
                                      unsigned int attr, struct object *root );
static struct object *file_open_file( struct object *obj, unsigned int access,
                                      unsigned int sharing, unsigned int options );
static struct list *file_get_kernel_obj_list( struct object *obj );
static void file_destroy( struct object *obj );

static enum server_fd_type file_get_fd_type( struct nt_fd *fd );

static const struct object_ops file_ops =
{
    .size                = sizeof(struct nt_file),
    .type                = &file_type,
    .dump                = file_dump,
    .get_fd              = file_get_fd,
    .get_sync            = default_fd_get_sync,
    .get_sd              = file_get_sd,
    .set_sd              = file_set_sd,
    .get_full_name       = default_fd_get_full_name,
    .lookup_name         = file_lookup_name,
    .open_file           = file_open_file,
    .get_kernel_obj_list = file_get_kernel_obj_list,
    .destroy             = file_destroy,
};

static const struct fd_ops file_fd_ops =
{
    .get_fd_type   = file_get_fd_type,
    .get_file_info = default_fd_get_file_info,
    .ioctl         = default_fd_ioctl,
    .queue_async   = default_fd_queue_async,
};

/* create a file from a file descriptor */
/* if the function fails the fd is closed */
struct nt_file *create_file_for_fd( int fd, unsigned int access, unsigned int sharing )
{
    struct nt_file *file;
    struct nt_stat st;

    if (nt_fstat( fd, &st ) == -1)
    {
        file_set_error();
        nt_close( fd );
        return NULL;
    }

    if (!(file = alloc_object( &file_ops )))
    {
        nt_close( fd );
        return NULL;
    }

    file->mode = st.st_mode;
    file->access = default_map_access( &file->obj, access );
    wlist_init( &file->kernel_object );
    if (!(file->fd = create_anonymous_fd( &file_fd_ops, fd, &file->obj,
                                          FILE_SYNCHRONOUS_IO_NONALERT )))
    {
        release_object( file );
        return NULL;
    }
    allow_fd_caching( file->fd );
    return file;
}

/* create a file by duplicating an fd object */
struct nt_file *create_file_for_fd_obj( struct nt_fd *fd, unsigned int access, unsigned int sharing )
{
    struct nt_file *file;
    struct nt_stat st;

    if (nt_fstat( get_unix_fd(fd), &st ) == -1)
    {
        file_set_error();
        return NULL;
    }

    if ((file = alloc_object( &file_ops )))
    {
        file->mode = st.st_mode;
        file->access = default_map_access( &file->obj, access );
        wlist_init( &file->kernel_object );
        if (!(file->fd = dup_fd_object( fd, access, sharing, FILE_SYNCHRONOUS_IO_NONALERT )))
        {
            release_object( file );
            return NULL;
        }
        set_fd_user( file->fd, &file_fd_ops, &file->obj );
    }
    return file;
}

static struct object *create_file_obj( struct nt_fd *fd, unsigned int access, mode_t mode )
{
    struct nt_file *file = alloc_object( &file_ops );

    if (!file) return NULL;
    file->access  = access;
    file->mode    = mode;
    file->uid     = ~(uid_t)0;
    file->fd      = fd;
    wlist_init( &file->kernel_object );
    grab_object( fd );
    set_fd_user( fd, &file_fd_ops, &file->obj );
    return &file->obj;
}

int is_file_executable( const char *name )
{
    int len = strlen( name );
    return len >= 4 && (!strcasecmp( name + len - 4, ".exe") || !strcasecmp( name + len - 4, ".com" ));
}

static struct object *create_file( struct nt_fd *root, const char *nameptr, data_size_t len,
                                   struct unicode_str nt_name,
                                   unsigned int access, unsigned int sharing, int create,
                                   unsigned int options, unsigned int attrs,
                                   const struct security_descriptor *sd )
{
    struct object *obj = NULL;
    struct nt_fd *fd;
    int flags;
    char *name;
    mode_t mode;

    if (!len || ((nameptr[0] == '/') ^ !root) || (nt_name.len && ((nt_name.str[0] == '\\') ^ !root)))
    {
        set_error( STATUS_OBJECT_PATH_SYNTAX_BAD );
        return NULL;
    }
    if (!(name = mem_alloc( len + 1 ))) return NULL;
    memcpy( name, nameptr, len );
    name[len] = 0;

    switch(create)
    {
    case FILE_CREATE:       flags = O_CREAT | O_EXCL; break;
    case FILE_OVERWRITE_IF: /* FIXME: the difference is whether we trash existing attr or not */
                            access |= FILE_WRITE_ATTRIBUTES;
    case FILE_SUPERSEDE:    flags = O_CREAT | O_TRUNC; break;
    case FILE_OPEN:         flags = 0; break;
    case FILE_OPEN_IF:      flags = O_CREAT; break;
    case FILE_OVERWRITE:    flags = O_TRUNC;
                            access |= FILE_WRITE_ATTRIBUTES; break;
    default:                set_error( STATUS_INVALID_PARAMETER ); goto done;
    }

    if (sd)
    {
        const struct sid *owner = sd_get_owner( sd );
        if (!owner)
            owner = token_get_owner( nt_current->process->token );
        mode = sd_to_mode( sd, owner );
    }
    else if (options & FILE_DIRECTORY_FILE)
        mode = (attrs & FILE_ATTRIBUTE_READONLY) ? 0555 : 0777;
    else
        mode = (attrs & FILE_ATTRIBUTE_READONLY) ? 0444 : 0666;

    if (is_file_executable( name ))
    {
        if (mode & S_IRUSR)
            mode |= S_IXUSR;
        if (mode & S_IRGRP)
            mode |= S_IXGRP;
        if (mode & S_IROTH)
            mode |= S_IXOTH;
    }

    access = map_access( access, &file_type.mapping );

    /* FIXME: should set error to STATUS_OBJECT_NAME_COLLISION if file existed before */
    fd = open_fd( root, name, nt_name, flags | O_NONBLOCK, &mode, access, sharing, options );
    if (!fd) goto done;

    /* a new file with its own access list (any other may have been there before) */
    if (sd && create == FILE_CREATE)
    {
        int unix_fd = get_unix_fd( fd );
        struct nt_stat st;

        if (unix_fd == -1) clear_error();
        else if (!nt_fstat( unix_fd, &st )) store_dacl( unix_fd, sd, st.st_mode, st.st_uid );
    }

    if (S_ISDIR(mode))
        obj = create_dir_obj( fd, access, mode );
    else if (S_ISCHR(mode) && is_serial_fd( fd ))
        obj = create_serial( fd );
    else
        obj = create_file_obj( fd, access, mode );

    release_object( fd );

done:
    nt_free( name );
    return obj;
}

static void file_dump( struct object *obj, int verbose )
{
    struct nt_file *file = (struct nt_file *)obj;
    assert( obj->ops == &file_ops );
    nt_fprintf( stderr, "File fd=%p\n", file->fd );
}

static enum server_fd_type file_get_fd_type( struct nt_fd *fd )
{
    struct nt_file *file = get_fd_user( fd );

    if (S_ISREG(file->mode) || S_ISBLK(file->mode)) return FD_TYPE_FILE;
    if (S_ISDIR(file->mode)) return FD_TYPE_DIR;
    return FD_TYPE_CHAR;
}

static struct nt_fd *file_get_fd( struct object *obj )
{
    struct nt_file *file = (struct nt_file *)obj;
    assert( obj->ops == &file_ops );
    return (struct nt_fd *)grab_object( file->fd );
}

struct security_descriptor *mode_to_sd( mode_t mode, const struct sid *user, const struct sid *group )
{
    struct security_descriptor *sd;
    unsigned char flags;
    size_t dacl_size;
    struct ace *ace;
    struct acl *dacl;
    char *ptr;

    dacl_size = sizeof(*dacl) + sizeof(*ace) + sid_len( &local_system_sid );
    if (mode & S_IRWXU) dacl_size += sizeof(*ace) + sid_len( user );
    if ((!(mode & S_IRUSR) && (mode & (S_IRGRP|S_IROTH))) ||
        (!(mode & S_IWUSR) && (mode & (S_IWGRP|S_IWOTH))) ||
        (!(mode & S_IXUSR) && (mode & (S_IXGRP|S_IXOTH))))
        dacl_size += sizeof(*ace) + sid_len( user );
    if (mode & S_IRWXO) dacl_size += sizeof(*ace) + sid_len( &world_sid );

    sd = mem_alloc( sizeof(*sd) + sid_len( user ) + sid_len( group ) + dacl_size );
    if (!sd) return sd;

    sd->control = SE_DACL_PRESENT;
    sd->owner_len = sid_len( user );
    sd->group_len = sid_len( group );
    sd->sacl_len = 0;
    sd->dacl_len = dacl_size;

    ptr = mem_append( sd + 1, user, sd->owner_len );
    ptr = mem_append( ptr, group, sd->group_len );

    dacl = (struct acl *)ptr;
    dacl->revision = ACL_REVISION;
    dacl->pad1     = 0;
    dacl->size     = dacl_size;
    dacl->count    = 1;
    dacl->pad2     = 0;
    if (mode & S_IRWXU) dacl->count++;
    if ((!(mode & S_IRUSR) && (mode & (S_IRGRP|S_IROTH))) ||
        (!(mode & S_IWUSR) && (mode & (S_IWGRP|S_IWOTH))) ||
        (!(mode & S_IXUSR) && (mode & (S_IXGRP|S_IXOTH))))
        dacl->count++;
    if (mode & S_IRWXO) dacl->count++;

    flags = (mode & S_IFDIR) ? OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE : 0;

    /* always give FILE_ALL_ACCESS for Local System */
    ace = set_ace( (struct ace *)(dacl + 1), &local_system_sid,
                   ACCESS_ALLOWED_ACE_TYPE, flags, FILE_ALL_ACCESS );

    if (mode & S_IRWXU)
    {
        /* appropriate access rights for the user */
        ace = set_ace( ace_next( ace ), user, ACCESS_ALLOWED_ACE_TYPE, flags, WRITE_DAC | WRITE_OWNER );
        if (mode & S_IRUSR) ace->mask |= FILE_GENERIC_READ | FILE_GENERIC_EXECUTE;
        if (mode & S_IWUSR) ace->mask |= FILE_GENERIC_WRITE | DELETE | FILE_DELETE_CHILD;
    }
    if ((!(mode & S_IRUSR) && (mode & (S_IRGRP|S_IROTH))) ||
        (!(mode & S_IWUSR) && (mode & (S_IWGRP|S_IWOTH))) ||
        (!(mode & S_IXUSR) && (mode & (S_IXGRP|S_IXOTH))))
    {
        /* deny just in case the user is a member of the group */
        ace = set_ace( ace_next( ace ), user, ACCESS_DENIED_ACE_TYPE, flags, 0 );
        if (!(mode & S_IRUSR) && (mode & (S_IRGRP|S_IROTH)))
            ace->mask |= FILE_GENERIC_READ | FILE_GENERIC_EXECUTE;
        if (!(mode & S_IWUSR) && (mode & (S_IWGRP|S_IROTH)))
            ace->mask |= FILE_GENERIC_WRITE | DELETE | FILE_DELETE_CHILD;
        ace->mask &= ~STANDARD_RIGHTS_ALL; /* never deny standard rights */
    }
    if (mode & S_IRWXO)
    {
        /* appropriate access rights for Everyone */
        ace = set_ace( ace_next( ace ), &world_sid, ACCESS_ALLOWED_ACE_TYPE, flags, 0 );
        if (mode & S_IROTH) ace->mask |= FILE_GENERIC_READ | FILE_GENERIC_EXECUTE;
        if (mode & S_IWOTH) ace->mask |= FILE_GENERIC_WRITE | DELETE | FILE_DELETE_CHILD;
    }

    return sd;
}

/* Arctic: the access list as it was given. The permissions of a file are its
 * Unix mode, which knows the owner and everyone: a list that names others
 * (Administrators) came back as another one, and programs that check what
 * they set gave up (G HUB's installer: "Unable to safely run this program").
 * The list is kept beside the file, with the mode it became and the owner; it
 * counts as long as both are the same. Access is still decided by the mode. */
#define XATTR_DACL "user.NTDACL"
#define DACL_VERSION 1
#define DACL_MODE    (S_IRWXU | S_IRWXG | S_IRWXO)
#define DACL_MAX     4000
/* inherited or not is part of the list: PROTECTED keeps the parent's out */
#define DACL_CONTROL (SE_DACL_PROTECTED | SE_DACL_AUTO_INHERITED)

struct stored_dacl
{
    unsigned int version;
    unsigned int mode;
    unsigned int uid;
    unsigned int control; /* DACL_CONTROL's bits of the descriptor */
    unsigned int size;    /* of the struct acl that follows */
};

/* before the mode is set: without the right to write, the attribute cannot be */
void store_dacl( int unix_fd, const struct security_descriptor *sd, mode_t mode, uid_t uid )
{
    struct stored_dacl *stored;
    struct ace *ace;
    unsigned int i;
    int present;
    const struct acl *dacl = sd_get_dacl( sd, &present );

    if (!present || !dacl || sd->dacl_len > DACL_MAX)
    {
        nt_fremovexattr( unix_fd, XATTR_DACL );
        return;
    }
    if (!(stored = mem_alloc( sizeof(*stored) + sd->dacl_len )))
    {
        clear_error();
        return;
    }
    stored->version = DACL_VERSION;
    stored->mode    = mode & DACL_MODE;
    stored->uid     = uid;
    stored->control = sd->control & DACL_CONTROL;
    stored->size    = sd->dacl_len;
    memcpy( stored + 1, dacl, sd->dacl_len );
    /* GENERIC_ALL and the like are a file's own rights once they are set; what
     * only its children get stays as it is */
    ace = (struct ace *)((struct acl *)(stored + 1) + 1);
    for (i = 0; i < dacl->count; i++, ace = ace_next( ace ))
        if ((ace->type == ACCESS_ALLOWED_ACE_TYPE || ace->type == ACCESS_DENIED_ACE_TYPE) &&
            !(ace->flags & INHERIT_ONLY_ACE))
            ace->mask = map_access( ace->mask, &file_type.mapping );
    /* a file system without attributes keeps the mode alone, as before */
    nt_fsetxattr( unix_fd, XATTR_DACL, stored, sizeof(*stored) + sd->dacl_len, 0 );
    nt_free( stored );
}

/* the security of a file: the list it was given, or else what its mode says */
struct security_descriptor *load_sd( int unix_fd, const struct nt_stat *st )
{
    const struct sid *user = security_unix_uid_to_sid( st->st_uid );
    const struct sid *group = token_get_primary_group( nt_current->process->token );
    struct security_descriptor *sd = NULL;
    struct stored_dacl *stored;
    nt_ssize_t len;
    char *ptr;

    if ((stored = mem_alloc( sizeof(*stored) + DACL_MAX )))
    {
        len = nt_fgetxattr( unix_fd, XATTR_DACL, stored, sizeof(*stored) + DACL_MAX );
        if (len > (nt_ssize_t)sizeof(*stored) && stored->version == DACL_VERSION &&
            stored->size == len - sizeof(*stored) && stored->mode == (st->st_mode & DACL_MODE) &&
            stored->uid == st->st_uid && acl_is_valid( (struct acl *)(stored + 1), stored->size ) &&
            (sd = mem_alloc( sizeof(*sd) + sid_len( user ) + sid_len( group ) + stored->size )))
        {
            sd->control   = SE_DACL_PRESENT | (stored->control & DACL_CONTROL);
            sd->owner_len = sid_len( user );
            sd->group_len = sid_len( group );
            sd->sacl_len  = 0;
            sd->dacl_len  = stored->size;
            ptr = mem_append( sd + 1, user, sd->owner_len );
            ptr = mem_append( ptr, group, sd->group_len );
            memcpy( ptr, stored + 1, stored->size );
        }
        nt_free( stored );
    }
    else clear_error();
    return sd ? sd : mode_to_sd( st->st_mode, user, group );
}

static struct security_descriptor *file_get_sd( struct object *obj )
{
    struct nt_file *file = (struct nt_file *)obj;
    struct nt_stat st;
    int unix_fd;
    struct security_descriptor *sd;

    assert( obj->ops == &file_ops );

    unix_fd = get_file_unix_fd( file );

    if (unix_fd == -1 || nt_fstat( unix_fd, &st ) == -1)
        return obj->sd;

    /* mode and uid the same? if so, no need to re-generate security descriptor */
    if (obj->sd && (st.st_mode & (S_IRWXU|S_IRWXO)) == (file->mode & (S_IRWXU|S_IRWXO)) &&
        (st.st_uid == file->uid))
        return obj->sd;

    if (!(sd = load_sd( unix_fd, &st ))) return obj->sd;

    file->mode = st.st_mode;
    file->uid = st.st_uid;
    nt_free( obj->sd );
    obj->sd = sd;
    return sd;
}

static mode_t file_access_to_mode( unsigned int access )
{
    mode_t mode = 0;

    access = map_access( access, &file_type.mapping );
    if (access & FILE_READ_DATA)  mode |= 4;
    if (access & (FILE_WRITE_DATA|FILE_APPEND_DATA)) mode |= 2;
    if (access & FILE_EXECUTE)    mode |= 1;
    return mode;
}

mode_t sd_to_mode( const struct security_descriptor *sd, const struct sid *owner )
{
    mode_t new_mode = 0;
    mode_t bits_to_set = ~0;
    mode_t mode;
    int present;
    const struct acl *dacl = sd_get_dacl( sd, &present );

    if (present && dacl)
    {
        const struct ace *ace = (const struct ace *)(dacl + 1);
        unsigned int i;

        for (i = 0; i < dacl->count; i++, ace = ace_next( ace ))
        {
            const struct sid *sid = (const struct sid *)(ace + 1);

            if (ace->flags & INHERIT_ONLY_ACE) continue;

            mode = file_access_to_mode( ace->mask );
            switch (ace->type)
            {
                case ACCESS_DENIED_ACE_TYPE:
                    if (equal_sid( sid, &world_sid ))
                    {
                        bits_to_set &= ~((mode << 6) | (mode << 3) | mode); /* all */
                    }
                    else if (token_sid_present( nt_current->process->token, owner, TRUE ) &&
                             token_sid_present( nt_current->process->token, sid, TRUE ))
                    {
                        bits_to_set &= ~((mode << 6) | (mode << 3));  /* user + group */
                    }
                    else if (equal_sid( sid, owner ))
                    {
                        bits_to_set &= ~(mode << 6);  /* user only */
                    }
                    break;
                case ACCESS_ALLOWED_ACE_TYPE:
                    if (equal_sid( sid, &world_sid ))
                    {
                        mode = (mode << 6) | (mode << 3) | mode;  /* all */
                        new_mode |= mode & bits_to_set;
                        bits_to_set &= ~mode;
                    }
                    else if (token_sid_present( nt_current->process->token, owner, FALSE ) &&
                             token_sid_present( nt_current->process->token, sid, FALSE ))
                    {
                        mode = (mode << 6) | (mode << 3);  /* user + group */
                        new_mode |= mode & bits_to_set;
                        bits_to_set &= ~mode;
                    }
                    else if (equal_sid( sid, owner ))
                    {
                        mode = (mode << 6);  /* user only */
                        new_mode |= mode & bits_to_set;
                        bits_to_set &= ~mode;
                    }
                    break;
            }
        }
    }
    else
        /* no ACL means full access rights to anyone */
        new_mode = S_IRWXU | S_IRWXG | S_IRWXO;

    return new_mode;
}

static int file_set_sd( struct object *obj, const struct security_descriptor *sd,
                        unsigned int set_info )
{
    struct nt_file *file = (struct nt_file *)obj;
    const struct sid *owner;
    struct nt_stat st;
    mode_t mode;
    int unix_fd;

    assert( obj->ops == &file_ops );

    unix_fd = get_file_unix_fd( file );

    if (unix_fd == -1 || nt_fstat( unix_fd, &st ) == -1) return 1;

    if (set_info & OWNER_SECURITY_INFORMATION)
    {
        owner = sd_get_owner( sd );
        if (!owner)
        {
            set_error( STATUS_INVALID_SECURITY_DESCR );
            return 0;
        }
        if (!obj->sd || !equal_sid( owner, sd_get_owner( obj->sd ) ))
        {
            /* FIXME: get Unix uid and call fchown */
        }
    }
    else if (obj->sd)
        owner = sd_get_owner( obj->sd );
    else
        owner = token_get_owner( nt_current->process->token );

    /* group and sacl not supported */

    if (set_info & DACL_SECURITY_INFORMATION)
    {
        /* keep the bits that we don't map to access rights in the ACL */
        mode = st.st_mode & (S_ISUID|S_ISGID|S_ISVTX);
        mode |= sd_to_mode( sd, owner );
        store_dacl( unix_fd, sd, mode, st.st_uid );
        file->uid = ~(uid_t)0;  /* read again by the next file_get_sd */

        if (((st.st_mode ^ mode) & (S_IRWXU|S_IRWXG|S_IRWXO)) && nt_fchmod( unix_fd, mode ) == -1)
        {
            file_set_error();
            return 0;
        }
    }
    return 1;
}

static struct object *file_lookup_name( struct object *obj, struct unicode_str *name,
                                        unsigned int attr, struct object *root )
{
    if (!name || !name->len) return NULL;  /* open the file itself */

    set_error( STATUS_OBJECT_PATH_NOT_FOUND );
    return NULL;
}

static struct object *file_open_file( struct object *obj, unsigned int access,
                                      unsigned int sharing, unsigned int options )
{
    struct nt_file *file = (struct nt_file *)obj;
    struct object *new_file = NULL;
    char *unix_name;

    assert( obj->ops == &file_ops );

    if ((unix_name = dup_fd_name( file->fd, "" )))
    {
        new_file = create_file( NULL, unix_name, strlen(unix_name), get_nt_name(file->fd), access,
                                sharing, FILE_OPEN, options, 0, NULL );
        nt_free( unix_name );
    }
    else set_error( STATUS_OBJECT_TYPE_MISMATCH );
    return new_file;
}

static struct list *file_get_kernel_obj_list( struct object *obj )
{
    struct nt_file *file = (struct nt_file *)obj;
    return &file->kernel_object;
}

static void file_destroy( struct object *obj )
{
    struct nt_file *file = (struct nt_file *)obj;
    assert( obj->ops == &file_ops );

    if (file->fd) release_object( file->fd );
}

/* set the last error depending on errno */
void file_set_error(void)
{
    switch (errno)
    {
    case ETXTBSY:
    case EAGAIN:    set_error( STATUS_SHARING_VIOLATION ); break;
    case EBADF:     set_error( STATUS_INVALID_HANDLE ); break;
    case ENOSPC:    set_error( STATUS_DISK_FULL ); break;
    case EACCES:
    case ESRCH:
    case EROFS:
    case EPERM:     set_error( STATUS_ACCESS_DENIED ); break;
    case EBUSY:     set_error( STATUS_FILE_LOCK_CONFLICT ); break;
    case ENOENT:    set_error( STATUS_NO_SUCH_FILE ); break;
    case EISDIR:    set_error( STATUS_FILE_IS_A_DIRECTORY ); break;
    case ENFILE:
    case EMFILE:    set_error( STATUS_TOO_MANY_OPENED_FILES ); break;
    case EEXIST:    set_error( STATUS_OBJECT_NAME_COLLISION ); break;
    case EINVAL:    set_error( STATUS_INVALID_PARAMETER ); break;
    case ESPIPE:    set_error( STATUS_ILLEGAL_FUNCTION ); break;
    case ENOTEMPTY: set_error( STATUS_DIRECTORY_NOT_EMPTY ); break;
    case EIO:       set_error( STATUS_ACCESS_VIOLATION ); break;
    case ENOTDIR:   set_error( STATUS_NOT_A_DIRECTORY ); break;
    case EFBIG:     set_error( STATUS_SECTION_TOO_BIG ); break;
    case ENODEV:    set_error( STATUS_NO_SUCH_DEVICE ); break;
    case ENXIO:     set_error( STATUS_NO_SUCH_DEVICE ); break;
    case EXDEV:     set_error( STATUS_NOT_SAME_DEVICE ); break;
    case ELOOP:     set_error( STATUS_REPARSE_POINT_NOT_RESOLVED ); break;
#ifdef EOVERFLOW
    case EOVERFLOW: set_error( STATUS_INVALID_PARAMETER ); break;
#endif
    default:
        nt_perror("wineserver: file_set_error() can't map error");
        set_error( STATUS_UNSUCCESSFUL );
        break;
    }
}

struct nt_file *get_file_obj( struct process *process, obj_handle_t handle, unsigned int access )
{
    return (struct nt_file *)get_handle_obj( process, handle, access, &file_ops );
}

int get_file_unix_fd( struct nt_file *file )
{
    return get_unix_fd( file->fd );
}

/* create a file */
DECL_HANDLER(create_file)
{
    struct object *file;
    struct nt_fd *root_fd = NULL;
    struct object_params params;
    const char *name;
    data_size_t name_len;

    if (!get_req_object_attributes( &params )) return;
    if (params.root) release_object( params.root );

    if (params.objattr->rootdir)
    {
        struct dir *root;

        if (!(root = get_dir_obj( nt_current->process, params.objattr->rootdir, 0 ))) return;
        root_fd = get_obj_fd( (struct object *)root );
        release_object( root );
        if (!root_fd) return;
    }

    name = get_req_data_after_objattr( &params, &name_len );

    reply->handle = 0;
    if ((file = create_file( root_fd, name, name_len, params.name, req->access, req->sharing,
                             req->create, req->options, req->attrs, params.sd )))
    {
        reply->handle = alloc_handle( nt_current->process, file, req->access, params.attr );
        release_object( file );
    }
    if (root_fd) release_object( root_fd );
}

/* allocate a file handle for a Unix fd */
DECL_HANDLER(alloc_file_handle)
{
    struct nt_file *file;
    int fd;

    reply->handle = 0;
    if ((fd = thread_get_inflight_fd( nt_current, req->fd )) == -1)
    {
        set_error( STATUS_INVALID_HANDLE );
        return;
    }
    if ((file = create_file_for_fd( fd, req->access, FILE_SHARE_READ | FILE_SHARE_WRITE )))
    {
        reply->handle = alloc_handle( nt_current->process, file, req->access, req->attributes );
        release_object( file );
    }
}

/* lock a region of a file */
DECL_HANDLER(lock_file)
{
    struct nt_file *file;

    if ((file = get_file_obj( nt_current->process, req->handle, 0 )))
    {
        reply->handle = lock_fd( file->fd, req->offset, req->count, req->shared, req->wait );
        reply->overlapped = is_fd_overlapped( file->fd );
        release_object( file );
    }
}

/* unlock a region of a file */
DECL_HANDLER(unlock_file)
{
    struct nt_file *file;

    if ((file = get_file_obj( nt_current->process, req->handle, 0 )))
    {
        unlock_fd( file->fd, req->offset, req->count );
        release_object( file );
    }
}
