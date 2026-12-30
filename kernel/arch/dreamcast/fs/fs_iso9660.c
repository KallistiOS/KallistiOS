/* KallistiOS ##version##

   fs_iso9660.c
   Copyright (C) 2000, 2001, 2003 Megan Potter
   Copyright (C) 2001 Andrew Kieschnick
   Copyright (C) 2002 Bero
   Copyright (C) 2012, 2013, 2014, 2016 Lawrence Sebald
   Copyright (C) 2025, 2026 Ruslan Rostovtsev

*/

/*

This module implements an ISO9660 file system for reading from a CDR or CD
in the DC's GD-Rom drive.

Rock Ridge support has now been implemented, thanks to Andrew Kieschnick
who donated the code. Thanks to Bero for the Joliet support here.

This FS is considerably simplified from what you'd find in a bigger kernel
like Linux or BSD, since we have the pleasure of working with only a single
device capable of ISO9660 at once =). So there are a number of things in here
that are global variables that might otherwise not be.

Some thanks are in order here to Marcus Comstedt for providing an ISO9660
implementation that was easy enough to understand without downloading the
full spec =). Thanks also in order to the creators of the BSD and Linux
ISO9660 systems, as these were used as references as well.

*/

#include <dc/fs_iso9660.h>
#include <dc/cdrom.h>
#include <dc/g1bus.h>
#include <dc/vblank.h>

#include <kos/thread.h>
#include <kos/mutex.h>
#include <kos/fs.h>
#include <kos/opts.h>
#include <kos/dbglog.h>
#include <kos/limits.h>

#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdalign.h>
#include <ctype.h>
#include <string.h>
#include <strings.h>
#include <sys/queue.h>
#include <errno.h>
#include <sys/ioctl.h>

static int init_percd(void);
static bool percd_done;

/********************************************************************************/
/* Low-level Joliet utils */

/* Joliet UCS is big endian */
static void utf2ucs(uint8_t *ucs, const uint8_t *utf) {
    int c;

    do {
        c = *utf++;

        if(c <= 0x7f) {
        }
        else if(c < 0xc0) {
            c = (c & 0x1f) << 6;
            c |= (*utf++) & 0x3f;
        }
        else {
            c = (c & 0x0f) << 12;
            c |= ((*utf++) & 0x3f) << 6;
            c |= (*utf++) & 0x3f;
        }

        *ucs++ = c >> 8;
        *ucs++ = c & 0xff;
    }
    while(c);
}

static void ucs2utfn(uint8_t *utf, const uint8_t *ucs, size_t len) {
    int c;

    len = len / 2;

    while(len) {
        len--;
        c = (*ucs++) << 8;
        c |= *ucs++;

        if(c == ';') break;

        if(c <= 0x7f) {
            *utf++ = c;
        }
        else if(c <= 0x7ff) {
            *utf++ = 0xc0 | (c >> 6);
            *utf++ = 0x80 | (c & 0x3f);
        }
        else {
            *utf++ = 0xe0 | (c >> 12);
            *utf++ = 0x80 | ((c >> 6) & 0x3f);
            *utf++ = 0x80 | (c & 0x3f);
        }
    }

    *utf = 0;
}

static int ucscompare(const uint8_t *isofn, const uint8_t *normalfn, int isosize) {
    int i, c0, c1 = 0;

    /* Compare ISO name */
    for(i = 0; i < isosize; i += 2) {
        c0 = ((int)isofn[i] << 8) | ((int)isofn[i + 1]);
        c1 = ((int)normalfn[i] << 8) | ((int)normalfn[i + 1]);

        if(c0 == ';') break;

        /* Otherwise, compare the chars normally */
        if(tolower(c0) != tolower(c1))
            return -1;
    }

    c1 = ((int)normalfn[i] << 8) | (normalfn[i + 1]);

    /* Catch ISO name shorter than normal name */
    if(c1 != '/' && c1 != '\0')
        return -1;
    else
        return 0;
}

static int isjoliet(const char *p) {
    if(p[0] == '%' && p[1] == '/') {
        switch(p[2]) {
            case '@':
                return 1;
            case 'C':
                return 2;
            case 'E':
                return 3;
        }
    }

    return 0;
}

static int joliet;

/********************************************************************************/
/* Low-level ISO utils */

/* ISO Directory entry */
typedef struct {
    uint8_t length;         /* 711 */
    uint8_t ext_attr_length;/* 711 */
    uint8_t extent[8];      /* 733 */
    uint8_t size[8];        /* 733 */
    uint8_t date[7];        /* 7x711 */
    uint8_t flags;
    uint8_t file_unit_size; /* 711 */
    uint8_t interleave;     /* 711 */
    uint8_t vol_sequence[4];/* 723 */
    uint8_t name_len;       /* 711 */
    char    name[1];
} iso_dirent_t;

/* Util function to reverse the byte order of a uint32_t */
/* static uint32_t ntohl_32(const void *data) {
    const uint8_t *d = (const uint8_t *)data;
    return (d[0] << 24) | (d[1] << 16) | (d[2] << 8) | (d[3] << 0);
} */

/* This seems kinda silly, but it's important since it allows us
   to do unaligned accesses on a buffer */
static uint32_t htohl_32(const void *data) {
    const uint8_t *d = (const uint8_t *)data;
    return (d[0] << 0) | (d[1] << 8) | (d[2] << 16) | (d[3] << 24);
}

/* Read red-book section 7.1.1 number (8 bit) */
/* static uint8_t iso_711(const uint8_t *from) { return (*from & 0xff); } */

/* Read red-book section 7.3.3 number (32 bit LE / 32 bit BE) */
static uint32_t iso_733(const uint8_t *from) {
    return htohl_32(from);
}


/********************************************************************************/
/* Low-level block caching routines. This implements a simple queue-based
   LRU/MRU caching system. Whenever a block is requested, it will be placed
   on the MRU end of the queue. As more blocks are loaded than can fit in
   the cache, blocks are deleted from the LRU end. */

/* Holds the data for one cache block, and a pointer to the next one.
   As sectors are read from the disc, they are added to the front of
   this cache. As the cache fills up, sectors are removed from the end
   of it. */
typedef struct {
    uint8_t   *data;          /* Sector data */
    uint32_t  sector;         /* CD sector */
} cache_block_t;

/* List of cache blocks (ordered least recently used to most recently) */
#define NUM_CACHE_BLOCKS 16
static cache_block_t *icache[NUM_CACHE_BLOCKS];     /* inode cache */
static cache_block_t *dcache[NUM_CACHE_BLOCKS];     /* data cache */

static unsigned char *cache_data;
static cache_block_t *caches;

/* Mutex protecting all of the driver's shared state: the block caches, the
   per-disc info, the list of open files and the current stream.

   Cache blocks are handed out by index, and the index of a block changes
   whenever another block gets graduated; so the lock must be held not only
   while looking up a block, but for as long as its data is being used. For
   that reason it is taken once in each of the VFS entry points, and all of
   the internal functions below expect it to be held by their caller. */
static mutex_t iso_mutex;

/* Clears all cache blocks */
static void bclear_cache(cache_block_t **cache) {
    for(size_t i = 0; i < NUM_CACHE_BLOCKS; i++)
        cache[i]->sector = (uint32_t)-1;
}

/* Graduate a block from its current position to the MRU end of the cache */
static void bgrad_cache(cache_block_t **cache, int block) {
    cache_block_t   *tmp;

    /* Don't try it with the end block */
    if(block < 0 || block >= (NUM_CACHE_BLOCKS - 1)) return;

    /* Make a copy and scoot everything down */
    tmp = cache[block];

    for(size_t i = block; i < (NUM_CACHE_BLOCKS - 1); i++)
        cache[i] = cache[i + 1];

    cache[NUM_CACHE_BLOCKS - 1] = tmp;
}

/* Pulls the requested sector into a cache block and returns the cache
   block index. Note that the sector in question may already be in the
   cache, in which case it just returns the containing block. */
static void iso_abort_stream(void);
static int bread_cache(cache_block_t **cache, uint32_t sector) {
    int i, j;

    /* Look for a pre-existing cache block */
    for(i = NUM_CACHE_BLOCKS - 1; i >= 0; i--) {
        if(cache[i]->sector == sector) {
            bgrad_cache(cache, i);
            return NUM_CACHE_BLOCKS - 1;
        }
    }

    /* If not, look for an open cache slot; if we find one, use it */
    for(i = 0; i < NUM_CACHE_BLOCKS; i++) {
        if(cache[i]->sector == (uint32_t)-1) break;
    }

    /* If we didn't find one, kick an LRU block out of cache */
    if(i >= NUM_CACHE_BLOCKS) {
        i = 0;
    }

    iso_abort_stream();
    // dbglog(DBG_DEBUG, "Stream stop for %s read\n", cache == icache ? "cached" : "inode");

    /* Load the requested block */
    j = cdrom_read_sectors_ex(cache[i]->data, sector + 150, 1, true);

    if(j != ERR_OK) {
        //dbglog(DBG_ERROR, "fs_iso9660: can't read_sectors for %d: %d\n",
        //  sector+150, j);
        if(j == ERR_DISC_CHG || j == ERR_NO_DISC) {
            init_percd();
        }

        return -1;
    }

    cache[i]->sector = sector;

    /* Move it to the most-recently-used position */
    bgrad_cache(cache, i);

    /* Return the new cache block index */
    return NUM_CACHE_BLOCKS - 1;
}

/* read data block */
static inline int bdread(uint32_t sector) {
    return bread_cache(dcache, sector);
}

/* read inode block */
static inline int biread(uint32_t sector) {
    return bread_cache(icache, sector);
}

/* Clear both caches */
static inline void bclear(void) {
    bclear_cache(dcache);
    bclear_cache(icache);
}

/********************************************************************************/
/* Higher-level ISO9660 primitives */

/* Root FS session location (in sectors) */
static uint32_t session_base = 0;

/* Root directory extent and size in bytes */
static uint32_t root_extent = 0, root_size = 0;

/* Root dirent */
static iso_dirent_t root_dirent;


/* Per-disc initialization; this is done every time it's discovered that
   a new CD has been inserted. */
static void iso_reset_locked(void);
static int init_percd(void) {
    int     i, blk;
    int     status, disc_type;
    cd_toc_t   toc;

    dbglog(DBG_NOTICE, "fs_iso9660: disc change detected\n");

    /* Start off with no cached blocks and no open files*/
    iso_reset_locked();

    /* Locate the root session */
    if((i = cdrom_reinit()) != 0) {
        dbglog(DBG_ERROR, "fs_iso9660:init_percd: cdrom_reinit returned %d\n", i);
        return -1;
    }

    /* A GD-ROM's filesystem is in its high-density area; a CD's in its last
       data track. */
    if(cdrom_get_status(&status, &disc_type) < 0)
        disc_type = CD_CDROM_XA;

    if((i = cdrom_read_toc(&toc, disc_type == CD_GDROM)) != 0)
        return i;

    if(!(session_base = cdrom_locate_data_track(&toc)))
        return -1;

    /* Check for joliet extensions */
    joliet = 0;

    for(i = 1; i <= 3; i++) {
        blk = biread(session_base + i + 16 - 150);

        if(blk < 0) return blk;

        if(memcmp((char *)icache[blk]->data, "\02CD001", 6) == 0) {
            joliet = isjoliet((char *)icache[blk]->data + 88);
            dbglog(DBG_NOTICE, "  (joliet level %d extensions detected)\n", joliet);

            if(joliet) break;
        }
    }

    /* If that failed, go after standard/RockRidge ISO */
    if(!joliet) {
        /* Grab and check the volume descriptor */
        blk = biread(session_base + 16 - 150);

        if(blk < 0) return i;

        if(memcmp((char*)icache[blk]->data, "\01CD001", 6)) {
            dbglog(DBG_ERROR, "fs_iso9660: disc is not iso9660\r\n");
            return -1;
        }
    }

    /* Locate the root directory */
    memcpy(&root_dirent, icache[blk]->data + 156, sizeof(iso_dirent_t));
    root_extent = iso_733(root_dirent.extent);
    root_size = iso_733(root_dirent.size);

    return 0;
}

/* Compare an ISO9660 filename against a normal filename. This takes into
   account the version code on the end and is not case sensitive. Also
   takes into account the trailing period that some CD burning software
   adds. */
static int fncompare(const char *isofn, int isosize, const char *normalfn) {
    int i;

    /* Compare ISO name */
    for(i = 0; i < isosize; i++) {
        /* Weed out version codes */
        if(isofn[i] == ';') break;

        /* Deal with crap '.' at end of filenames */
        if(isofn[i] == '.' &&
                (i == (isosize - 1) || isofn[i + 1] == ';'))
            break;

        /* Otherwise, compare the chars normally */
        if(tolower((int)isofn[i]) != tolower((int)normalfn[i]))
            return -1;
    }

    /* Catch ISO name shorter than normal name */
    if(normalfn[i] != '/' && normalfn[i] != '\0')
        return -1;
    else
        return 0;
}

/* Locate an ISO9660 object in the given directory; this can be a directory or
   a file, it works fine for either one. Pass in:

   fn:      object filename (relative to the passed directory)
   dir:     0 if looking for a file, 1 if looking for a dir
   dir_extent:  directory extent to start with
   dir_size:    directory size (in bytes)

   It will return a pointer to a transient dirent buffer (i.e., don't
   expect this buffer to stay around much longer than the call itself).
 */
static iso_dirent_t *find_object(const char *fn, int dir,
                                 uint32_t dir_extent, uint32_t dir_size) {
    int     i, c;
    iso_dirent_t    *de;

    /* RockRidge */
    int     len;
    uint8_t *pnt;
    char    rrname[NAME_MAX];
    int     rrnamelen;
    int     size_left;

    /* We need this to be signed for our while loop to end properly */
    size_left = (int)dir_size;

    /* Joliet */
    uint8_t *ucsname = (uint8_t *)rrname;

    /* If this is a Joliet CD, then UCSify the name */
    if(joliet)
        utf2ucs(ucsname, (uint8_t *)fn);

    while(size_left > 0) {
        c = biread(dir_extent);

        if(c < 0) return NULL;

        for(i = 0; i < 2048 && i < size_left;) {
            /* Locate the current dirent */
            de = (iso_dirent_t *)(icache[c]->data + i);

            if(!de->length) break;

            /* Try the Joliet filename if the CD is a Joliet disc */
            if(joliet) {
                if(!ucscompare((uint8_t *)de->name, ucsname, de->name_len)) {
                    if(!((dir << 1) ^ de->flags))
                        return de;
                }
            }
            else {
                /* Assume no Rock Ridge name */
                rrnamelen = 0;

                /* Check for Rock Ridge NM extension */
                len = de->length - sizeof(iso_dirent_t)
                      + sizeof(de->name) - de->name_len;
                pnt = (uint8_t *)de + sizeof(iso_dirent_t)
                      - sizeof(de->name) + de->name_len;

                if((de->name_len & 1) == 0) {
                    pnt++;
                    len--;
                }

                while((len >= 4) && ((pnt[3] == 1) || (pnt[3] == 2))) {
                    if(strncmp((char *)pnt, "NM", 2) == 0) {
                        rrnamelen = pnt[2] - 5;
                        strncpy(rrname, (char *)(pnt + 5), rrnamelen);
                        rrname[rrnamelen] = 0;
                    }

                    len -= pnt[2];
                    pnt += pnt[2];
                }

                /* Check the filename against the requested one */
                if(rrnamelen > 0) {
                    char *p = strchr(fn, '/');
                    int fnlen;

                    if(p)
                        fnlen = p - fn;
                    else
                        fnlen = strlen(fn);

                    if(!strncasecmp(rrname, fn, fnlen) && ! *(rrname + fnlen)) {
                        if(!((dir << 1) ^ de->flags))
                            return de;
                    }
                }
                else {
                    if(!fncompare(de->name, de->name_len, fn)) {
                        if(!((dir << 1) ^ de->flags))
                            return de;
                    }
                }
            }

            i += de->length;
        }

        dir_extent++;
        size_left -= 2048;
    }

    return NULL;
}

/* Locate an ISO9660 object anywhere on the disc, starting at the root,
   and expecting a fully qualified path name. This is analogous to find_object
   but it searches with the path in mind.

   fn:      object filename (relative to the passed directory)
   dir:     0 if looking for a file, 1 if looking for a dir
   dir_extent:  directory extent to start with
   dir_size:    directory size (in bytes)

   It will return a pointer to a transient dirent buffer (i.e., don't
   expect this buffer to stay around much longer than the call itself).
 */
static iso_dirent_t *find_object_path(const char *fn, int dir, iso_dirent_t *start) {
    char        *cur;

    /* If the object is in a sub-tree, traverse the trees looking
       for the right directory */
    while((cur = strchr(fn, '/'))) {
        if(cur != fn) {
            /* Note: trailing path parts don't matter since find_object
               only compares based on the FN length on the disc. */
            start = find_object(fn, 1, iso_733(start->extent), iso_733(start->size));

            if(start == NULL) return NULL;
        }

        fn = cur + 1;
    }

    /* Locate the file in the resulting directory */
    if(*fn) {
        start = find_object(fn, dir, iso_733(start->extent), iso_733(start->size));
        return start;
    }
    else {
        if(!dir)
            return NULL;
        else
            return start;
    }
}

/********************************************************************************/
/* File primitives */

typedef struct iso_fd {
    TAILQ_ENTRY(iso_fd) next;   /* Next handle in the linked list */
    uint32_t first_extent;      /* First sector */
    bool dir;                   /* True if a directory */
    uint32_t ptr;               /* Current read position in bytes */
    uint32_t size;              /* Length of file in bytes */
    dirent_t dirent;            /* A static dirent to pass back to clients */
    bool broken;                /* True if the CD has been swapped out since open */
    size_t stream_part;         /* Stream DMA part of 32 bytes */
    uint8_t alignas(32) stream_data[32];
} iso_fd_t;

static TAILQ_HEAD(iso_fd_queue, iso_fd) iso_fd_queue;

static iso_fd_t *stream_fd = NULL;

/* Break all of our open file descriptor. This is necessary when the disc
   is changed so that we don't accidentally try to keep on doing stuff
   with the old info. As files are closed and re-opened, the broken flag
   will be cleared. */
static inline void iso_break_all(void) {
    iso_fd_t *fd;

    TAILQ_FOREACH(fd, &iso_fd_queue, next) {
        fd->broken = true;
    }
}

/* Abort the current stream. */
static inline void iso_abort_stream(void) {
    if(stream_fd) {
        cdrom_stream_stop(false);
        stream_fd->stream_part = 0;
        stream_fd = NULL;
    }
}

/* Open a file or directory */
static void * iso_open(vfs_handler_t * vfs, const char *fn, int mode) {
    iso_dirent_t    *de;
    iso_fd_t *fd;

    (void)vfs;

    /* Make sure they don't want to open things as writeable */
    if((mode & O_MODE_MASK) != O_RDONLY) {
        errno = EROFS;
        return 0;
    }

    mutex_lock_scoped(&iso_mutex);

    /* Do this only when we need to (this is still imperfect) */
    if(!percd_done && init_percd() < 0) {
        errno = ENODEV;
        return 0;
    }

    percd_done = true;

    /* Find the file we want */
    de = find_object_path(fn, (mode & O_DIR) ? 1 : 0, &root_dirent);

    if(!de) {
        errno = ENOENT;
        return 0;
    }

    fd = aligned_alloc(32, sizeof(*fd));
    if(!fd) {
        errno = ENOMEM;
        return 0;
    }

    /* Fill in the file handle and return the fd */
    *fd = (iso_fd_t){
        .first_extent = iso_733(de->extent),
        .dir = (mode & O_DIR) != 0,
        .size = iso_733(de->size),
        .broken = false,
        .stream_part = 0,
        .stream_data = {0},
    };

    TAILQ_INSERT_TAIL(&iso_fd_queue, fd, next);

    return fd;
}

/* Close a file or directory */
static int iso_close(void * h) {
    iso_fd_t *fd = (iso_fd_t *)h;

    mutex_lock_scoped(&iso_mutex);

    if(fd == stream_fd) {
        iso_abort_stream();
        // dbglog(DBG_DEBUG, "Stream stop on close, fd=%p\n", fd);
    }

    TAILQ_REMOVE(&iso_fd_queue, fd, next);
    free(fd);

    return 0;
}

static int iso_stream_done(size_t *remain_size) {
    return cdrom_stream_progress(remain_size) != 1;
}

/* Read from a file */
static ssize_t iso_read(void *h, void *buf, size_t bytes) {
    int rv, c;
    size_t toread, thissect;
    uint8_t *outbuf;
    size_t remain_size = 0, req_size;
    uint32_t sector;
    iso_fd_t *fd = (iso_fd_t *)h;

    mutex_lock_scoped(&iso_mutex);

    /* Check that the fd is valid */
    if(fd->first_extent == 0 || fd->broken) {
        errno = EBADF;
        return -1;
    }

    rv = 0;
    outbuf = (uint8_t *)buf;

    /* Read zero or more sectors into the buffer from the current pos */
    while(bytes > 0) {
        /* Figure out how much we still need to read */
        toread = (bytes > (fd->size - fd->ptr)) ? fd->size - fd->ptr : bytes;

        if(toread == 0) break;

        /* If we have partial data from a stream, use it */
        if(fd->stream_part > 0) {
            size_t avail = 32 - fd->stream_part;
            size_t given = (toread > avail) ? avail : toread;

            memcpy(outbuf, &fd->stream_data[fd->stream_part], given);
            fd->stream_part = (fd->stream_part + given) & 31;

            outbuf += given;
            fd->ptr += given;
            bytes -= given;
            rv += given;
            toread -= given;

            if(toread == 0) continue;
        }

        /* How much more can we read in the current sector? */
        thissect = 2048 - (fd->ptr % 2048);
        sector = fd->first_extent + (fd->ptr / 2048);

        if((thissect & 31) == 0 && toread >= 32 && (((uintptr_t)outbuf) & 31) == 0) {

            if(stream_fd == fd) {
                toread &= ~31;
                c = cdrom_stream_request(outbuf, toread, 1);

                if(c) {
                    goto read_error;
                }
                cdrom_stream_progress(&remain_size);
                // dbglog(DBG_DEBUG, "Stream request: read=%d remain=%d out=%p fd=%p\n",
                //         toread, remain_size, outbuf, fd);
            }
            else if(thissect == 2048) {
                req_size = (fd->size - fd->ptr);

                if(req_size & 2047) {
                    req_size = (req_size + 2048) & ~2047;
                }
                if(stream_fd) {
                    iso_abort_stream();
                    // dbglog(DBG_DEBUG, "Stream stop for file fd: %p -> %p\n", stream_fd, fd);
                }
                c = cdrom_stream_start(sector + 150, req_size / 2048, true);

                if(c) {
                    goto read_loop;
                }
                fd->stream_part = 0;
                stream_fd = fd;
                // dbglog(DBG_DEBUG, "Stream start: lba=%ld cnt=%d fd=%p\n",
                //     sector + 150, req_size / 2048, fd);

                toread &= ~31;
                c = cdrom_stream_request(outbuf, toread, 1);

                if(c) {
                    goto read_error;
                }
                cdrom_stream_progress(&remain_size);
                // dbglog(DBG_DEBUG, "Stream request: read=%d remain=%d out=%p fd=%p\n",
                //         toread, remain_size, outbuf, fd);
            }
            else {
                goto read_loop;
            }

            if(remain_size == 0) {
                iso_abort_stream();
                // dbglog(DBG_DEBUG, "Stream stop on end, fd=%p\n", fd);
            }
            goto end_loop;
        }
        else if(stream_fd == fd && toread < 32) {

            toread = (toread > thissect) ? thissect : toread;

            c = cdrom_stream_request(fd->stream_data, 32, 0);
            if(c) {
                goto read_error;
            }

            thd_poll((thd_cb_t)iso_stream_done, &remain_size, 0);

            memcpy(outbuf, fd->stream_data, toread);
            fd->stream_part = toread & 31;

            // dbglog(DBG_DEBUG, "Stream request: read=%d remain=%d part=%d out=%p fd=%p\n",
            //         toread, remain_size, fd->stream_part, outbuf, fd);

            if(remain_size == 0) {
                iso_abort_stream();
                // dbglog(DBG_DEBUG, "Stream stop on end, fd=%p\n", fd);
            }
            goto end_loop;
        }

read_loop:
        /* If we're on a sector boundary and we have more than one
           full sector to read, then short-circuit the cache here
           and use the multi-sector reads from the CD unit. */
        if(thissect == 2048 && toread >= 2048 && __is_aligned(outbuf, 32)) {
            /* Round it off to an even sector count. */
            thissect = toread / 2048;
            toread = thissect * 2048;
            c = cdrom_read_sectors_ex(outbuf, sector + 150, thissect, true);

            if(c) {
                goto read_error;
            }
        }
        else {
            toread = (toread > thissect) ? thissect : toread;
            c = bdread(sector);

            if(c < 0) {
                goto read_error;
            }
            memcpy(outbuf, dcache[c]->data + (fd->ptr % 2048), toread);
        }

end_loop:
        /* Adjust pointers */
        outbuf += toread;
        fd->ptr += toread;
        bytes -= toread;
        rv += toread;
    }

    return rv;

read_error:
    errno = EIO;
    return -1;
}

/* Seek elsewhere in a file */
static off_t iso_seek(void * h, off_t offset, int whence) {
    uint32_t old_ptr;
    iso_fd_t *fd = (iso_fd_t *)h;

    mutex_lock_scoped(&iso_mutex);

    /* Check that the fd is valid */
    if(fd->first_extent == 0 || fd->broken) {
        errno = EBADF;
        return -1;
    }
    old_ptr = fd->ptr;

    /* Update current position according to arguments */
    switch(whence) {
        case SEEK_SET:
            if(offset < 0) {
                errno = EINVAL;
                return -1;
            }

            fd->ptr = offset;
            break;

        case SEEK_CUR:
            if(offset < 0 && ((uint32_t)-offset) > fd->ptr) {
                errno = EINVAL;
                return -1;
            }

            fd->ptr += offset;
            break;

        case SEEK_END:
            if(offset < 0 && ((uint32_t)-offset) > fd->size) {
                errno = EINVAL;
                return -1;
            }

            fd->ptr = fd->size + offset;
            break;

        default:
            errno = EINVAL;
            return -1;
    }

    /* Check bounds */
    if(fd->ptr > fd->size) fd->ptr = fd->size;

    if(old_ptr != fd->ptr) {
        fd->stream_part = 0;

        if(fd == stream_fd) {
            iso_abort_stream();
            // dbglog(DBG_DEBUG, "Stream stop on seek: %ld != %ld\n", old_ptr, fd->ptr);
        }
    }

    return fd->ptr;
}

/* Tell where in the file we are */
static off_t iso_tell(void * h) {
    iso_fd_t *fd = (iso_fd_t *)h;

    if(fd->first_extent == 0 || fd->broken) {
        errno = EBADF;
        return -1;
    }

    return fd->ptr;
}

/* Tell how big the file is */
static size_t iso_total(void * h) {
    iso_fd_t *fd = (iso_fd_t *)h;

    if(fd->first_extent == 0 || fd->broken) {
        errno = EBADF;
        return -1;
    }

    return fd->size;
}

/* Helper function for readdir: post-processes an ISO filename to make
   it a bit prettier. */
static void fn_postprocess(char *fnin) {
    char    * fn = fnin;

    while(*fn && *fn != ';') {
        *fn = tolower((int) * fn);
        fn++;
    }

    *fn = 0;

    /* Strip trailing dots */
    if(fn > fnin && fn[-1] == '.') {
        fn[-1] = 0;
    }
}

/* Read a directory entry */
static const dirent_t *iso_readdir(void * h) {
    int     c;
    iso_dirent_t    *de;

    /* RockRidge */
    int     len;
    uint8_t       *pnt;

    iso_fd_t *fd = (iso_fd_t *)h;

    mutex_lock_scoped(&iso_mutex);

    if(fd->first_extent == 0 || !fd->dir || fd->broken) {
        errno = EBADF;
        return NULL;
    }

    /* Scan forwards until we find the next valid entry, an
       end-of-entry mark, or run out of dir size. */
    c = -1;
    de = NULL;

    while(fd->ptr < fd->size) {
        /* Get the current dirent block */
        c = biread(fd->first_extent + fd->ptr / 2048);

        if(c < 0) return NULL;

        de = (iso_dirent_t *)(icache[c]->data + (fd->ptr % 2048));

        if(de->length) break;

        /* Skip to the next sector */
        fd->ptr += 2048 - (fd->ptr % 2048);
    }

    if(fd->ptr >= fd->size) return NULL;

    /* If we're at the first, skip the two blank entries */
    if(!de->name[0] && de->name_len == 1) {
        fd->ptr += de->length;
        de = (iso_dirent_t *)(icache[c]->data + (fd->ptr % 2048));
        fd->ptr += de->length;
        de = (iso_dirent_t *)(icache[c]->data + (fd->ptr % 2048));

        if(!de->length) return NULL;
    }

    if(joliet) {
        ucs2utfn((uint8_t *)fd->dirent.name, (uint8_t *)de->name, de->name_len);
    }
    else {
        /* Fill out the VFS dirent */
        strncpy(fd->dirent.name, de->name, de->name_len);
        fd->dirent.name[de->name_len] = 0;
        fn_postprocess(fd->dirent.name);

        /* Check for Rock Ridge NM extension */
        len = de->length - sizeof(iso_dirent_t) + sizeof(de->name) - de->name_len;
        pnt = (uint8_t *)de + sizeof(iso_dirent_t) - sizeof(de->name) + de->name_len;

        if((de->name_len & 1) == 0) {
            pnt++;
            len--;
        }

        while((len >= 4) && ((pnt[3] == 1) || (pnt[3] == 2))) {
            if(strncmp((char *)pnt, "NM", 2) == 0) {
                strncpy(fd->dirent.name, (char *)(pnt + 5), pnt[2] - 5);
                fd->dirent.name[pnt[2] - 5] = 0;
            }

            len -= pnt[2];
            pnt += pnt[2];
        }
    }

    if(de->flags & 2) {
        fd->dirent.size = -1;
        fd->dirent.attr = O_DIR;
    }
    else {
        fd->dirent.size = iso_733(de->size);
        fd->dirent.attr = 0;
    }

    fd->ptr += de->length;

    return &fd->dirent;
}

static int iso_ioctl(void *h, int cmd, va_list ap) {
    iso_fd_t *fd = (iso_fd_t *)h;
    void *arg = va_arg(ap, void*);

    switch(cmd) {
        case IOCTL_FS_ROOTBUS_DMA_READY:
            if(arg != NULL) {
                *(uint32_t *)arg = 32;
            }
            if(stream_fd == fd) {
                return (fd->ptr & 31) ? -1 : 0;
            }
            return (fd->ptr & 2047) ? -1 : 0;
        default:
            errno = EINVAL;
            return -1;
    }
}

static int iso_rewinddir(void * h) {
    iso_fd_t *fd = (iso_fd_t *)h;

    mutex_lock_scoped(&iso_mutex);

    if(fd->first_extent == 0 || !fd->dir || fd->broken) {
        errno = EBADF;
        return -1;
    }

    /* Rewind to the beginning of the directory. */
    fd->ptr = 0;
    return 0;
}

static void iso_reset_locked(void) {
    iso_break_all();
    bclear();
    iso_abort_stream();
    percd_done = false;
}

int iso_reset(void) {
    mutex_lock_scoped(&iso_mutex);

    iso_reset_locked();
    return 0;
}

/* This handler will be called during every vblank. We have to
   be careful about modifying variables that are in use in the
   foreground, so instead we'll just set a "dead" flag and next
   time someone calls in it'll get reset. */
static int iso_last_status;
static vblhnd_t *iso_vblank_hnd;
static void iso_vblank(uint32_t evt, void *data) {
    int status, disc_type;

    (void)evt;
    (void)data;

    /* Get the status. This may fail if a CD operation is in
       progress in the foreground. */
    if(cdrom_get_status(&status, &disc_type) < 0)
        return;

    if(iso_last_status != status) {
        if(status == CD_STATUS_OPEN || status == CD_STATUS_NO_DISC)
            percd_done = false;

        iso_last_status = status;
    }
}

static int iso_stat(vfs_handler_t *vfs, const char *path, struct stat *st,
                    int flag) {
    mode_t md;
    iso_dirent_t *de;
    size_t len = strlen(path);

    (void)vfs;
    (void)flag;

    /* Root directory of cd */
    if(len == 0 || (len == 1 && *path == '/')) {
        memset(st, 0, sizeof(struct stat));
        st->st_dev = (dev_t)('c' | ('d' << 8));
        st->st_mode = S_IFDIR | S_IRUSR | S_IRGRP | S_IROTH | S_IXUSR | 
            S_IXGRP | S_IXOTH;
        st->st_size = -1;
        st->st_nlink = 2;

        return 0;
    }

    mutex_lock_scoped(&iso_mutex);

    /* Do this only when we need to (this is still imperfect) */
    if(!percd_done && init_percd() < 0) {
        errno = ENODEV;
        return -1;
    }

    percd_done = true;

    /* First try opening as a file */
    de = find_object_path(path, 0, &root_dirent);
    md = S_IFREG;

    /* If we couldn't get it as a file, try as a directory */
    if(!de) {
        de = find_object_path(path, 1, &root_dirent);
        md = S_IFDIR;
    }

    /* If we still don't have it, then we're not going to get it. */
    if(!de) {
        errno = ENOENT;
        return -1;
    }

    memset(st, 0, sizeof(struct stat));
    st->st_dev = (dev_t)('c' | ('d' << 8));
    st->st_mode = md | S_IRUSR | S_IRGRP | S_IROTH | S_IXUSR | S_IXGRP | S_IXOTH;
    st->st_size = (md == S_IFDIR) ? -1 : (int)iso_733(de->size);
    st->st_nlink = (md == S_IFDIR) ? 2 : 1;
    st->st_blksize = 512;

    return 0;
}

static int iso_fcntl(void *h, int cmd, va_list ap) {
    iso_fd_t *fd = (iso_fd_t *)h;
    int rv = -1;

    (void)ap;

    if(!fd->first_extent || fd->broken) {
        errno = EBADF;
        return -1;
    }

    switch(cmd) {
        case F_GETFL:
            rv = O_RDONLY;

            if(fd->dir)
                rv |= O_DIR;

            break;

        case F_SETFL:
        case F_GETFD:
        case F_SETFD:
            rv = 0;
            break;

        default:
            errno = EINVAL;
    }

    return rv;
}

static int iso_fstat(void *h, struct stat *st) {
    iso_fd_t *fd = (iso_fd_t *)h;

    if(!fd->first_extent || fd->broken) {
        errno = EBADF;
        return -1;
    }

    memset(st, 0, sizeof(struct stat));
    st->st_dev = 'c' | ('d' << 8);
    st->st_mode = S_IRUSR | S_IRGRP | S_IROTH | S_IXUSR | S_IXGRP | S_IXOTH;
    st->st_mode |= fd->dir ? S_IFDIR : S_IFREG;
    st->st_size = fd->dir ? -1 : (int)fd->size;
    st->st_nlink = fd->dir ? 2 : 1;
    st->st_blksize = 512;

    return 0;
}

/* Put everything together */
static vfs_handler_t vh = {
    /* Name handler */
    {
        "/cd",          /* name */
        0,              /* tbfi */
        0x00010000,     /* Version 1.0 */
        0,              /* flags */
        NMMGR_TYPE_VFS, /* VFS handler */
        NMMGR_LIST_INIT
    },

    0, NULL,            /* no caching, privdata */

    iso_open,
    iso_close,
    iso_read,
    NULL,
    iso_seek,
    iso_tell,
    iso_total,
    iso_readdir,
    iso_ioctl,
    NULL,
    NULL,
    NULL,
    NULL,
    iso_stat,
    NULL,
    NULL,
    iso_fcntl,
    NULL,               /* poll */
    NULL,               /* link */
    NULL,               /* symlink */
    NULL,               /* seek64 */
    NULL,               /* tell64 */
    NULL,               /* total64 */
    NULL,               /* readlink */
    iso_rewinddir,
    iso_fstat
};

/* Initialize the file system */
void fs_iso9660_init(void) {
    int i;

    /* Init the linked list */
    TAILQ_INIT(&iso_fd_queue);

    /* Init thread mutexes */
    mutex_init(&iso_mutex, MUTEX_TYPE_NORMAL);

    /* Allocate cache block space, properly aligned for DMA access */
    cache_data = aligned_alloc(32, 2 * NUM_CACHE_BLOCKS * 2048);
    caches = malloc(2 * NUM_CACHE_BLOCKS * sizeof(cache_block_t));

    for(i = 0; i < NUM_CACHE_BLOCKS; i++) {
        icache[i] = &caches[i * 2];
        icache[i]->data = &cache_data[i * 2 * 2048];
        icache[i]->sector = -1;
        dcache[i] = &caches[i * 2 + 1];
        dcache[i]->data = &cache_data[i * 2 * 2048 + 2048];
        dcache[i]->sector = -1;
    }

    percd_done = false;
    iso_last_status = -1;

    /* Register with the vblank */
    iso_vblank_hnd = vblank_handler_add(iso_vblank, NULL);

    /* Register with VFS */
    nmmgr_handler_add(&vh.nmmgr);
}

/* De-init the file system */
void fs_iso9660_shutdown(void) {
    /* De-register with vblank */
    vblank_handler_remove(iso_vblank_hnd);

    /* Dealloc cache block space */
    free(cache_data);
    free(caches);

    /* Free muteces */
    mutex_destroy(&iso_mutex);

    nmmgr_handler_remove(&vh.nmmgr);
}

void fs_iso9660_release_stream(void) {
    if(stream_fd) {
        cdrom_stream_stop(false);
        stream_fd = NULL;
    }
}
