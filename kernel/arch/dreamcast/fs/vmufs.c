/* KallistiOS ##version##

   vmufs.c
   Copyright (C) 2003 Megan Potter

*/

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <kos/dbglog.h>
#include <kos/mutex.h>
#include <dc/vmufs.h>
#include <dc/maple.h>
#include <dc/maple/vmu.h>

/*

This is a whole new module that sits between the fs_vmu module and the maple
VMU driver. It's based loosely on the stuff in the old fs_vmu, but it's been
rewritten and reworked to be clearer, more clean, use threads better, etc.

Unlike the fs_vmu module, this code is stateless. You make a call and you get
back data (or have written it). There are no handles involved or anything
else like that. The new fs_vmu sits on top of this and provides a (mostly)
nice VFS interface similar to the old fs_vmu.

This module tends to do more work than it really needs to for some
functions (like reading a named file) but it does it that way to have very
clear, concise code that can be audited for bugs more easily. It's not
like you load and save on the VMU every frame or something. ;) But
the user may never give your program another frame of time if it corrupts
their save games! If you want better control to save loading and saving
stuff for a big batch of changes, then use the low-level funcs.

Function comments located in vmufs.h.

*/


/* ****************** Low level functions ******************** */


/* We need some sort of access control here for threads. This is somewhat
   less than optimal (one mutex for all VMUs) but I doubt it'll really
   be much of an issue :) */
static mutex_t mutex = MUTEX_INITIALIZER;

/* Convert a decimal number to BCD; max of two digits */
static uint8_t __pure dec_to_bcd(int dec) {
    uint8_t rv = 0;

    rv = dec % 10;
    rv |= ((dec / 10) % 10) << 4;

    return rv;
}

void vmufs_dir_fill_time(vmu_dir_t *d) {
    struct tm tm;
    int year;

    /* Get the time */
    time_t t = time(NULL);
    localtime_r(&t, &tm);
    year = tm.tm_year + 1900;

    /* Fill in the struct, converting to BCD */
    d->timestamp.cent = dec_to_bcd(year / 100);
    d->timestamp.year = dec_to_bcd(year % 100);
    d->timestamp.month = dec_to_bcd(tm.tm_mon + 1);
    d->timestamp.day = dec_to_bcd(tm.tm_mday);
    d->timestamp.hour = dec_to_bcd(tm.tm_hour);
    d->timestamp.min = dec_to_bcd(tm.tm_min);
    d->timestamp.sec = dec_to_bcd(tm.tm_sec);
    d->timestamp.dow = dec_to_bcd((tm.tm_wday + 6) % 7);
}

int vmufs_root_read(maple_device_t *dev, vmu_root_t *root_buf) {
    /* XXX: Assume root is at 255.. is there some way to figure this out dynamically? */
    if(vmu_block_read(dev, 255, (uint8_t *)root_buf) != 0) {
        dbglog(DBG_ERROR, "vmufs_root_read: can't read block %d on device %c%c\n",
               255, dev->port + 'A', dev->unit + '0');
        return -1;
    }

    return 0;
}

int vmufs_root_write(maple_device_t *dev, const vmu_root_t *root_buf) {
    /* XXX: Assume root is at 255.. is there some way to figure this out dynamically? */
    if(vmu_block_write(dev, 255, (const uint8_t *)root_buf) != 0) {
        dbglog(DBG_ERROR, "vmufs_root_write: can't write block %d on device %c%c\n",
               255, dev->port + 'A', dev->unit + '0');
        return -1;
    }
    else
        return 0;
}

int vmufs_dir_blocks(const vmu_root_t *root_buf) {
    return root_buf->dir_size * VMU_BLOCK_SIZE;
}

int vmufs_fat_blocks(const vmu_root_t *root_buf) {
    return root_buf->fat_size * VMU_BLOCK_SIZE;
}

/* Common code for both dir_read and dir_write */
static int vmufs_dir_ops(maple_device_t *dev, const vmu_root_t *root, vmu_dir_t *dir_buf, bool write) {
    int rv;

    /* Find the directory starting block and length */
    uint16_t dir_block = root->dir_loc;
    uint16_t dir_size = root->dir_size;

    /* The dir is stored backwards, so we start at the end and go back. */
    while(dir_size > 0) {
        bool needsop = false;

        if(write) {
            /* Scan this block for changes */
            for(size_t i = 0; i < VMU_BLOCK_SIZE / sizeof(vmu_dir_t); i++) {
                if(dir_buf[i].dirty) {
                    needsop = true;
                }

                dir_buf[i].dirty = false;
            }
        }
        else
            needsop = true;

        if(needsop) {
            if(!write)
                rv = vmu_block_read(dev, dir_block, (uint8_t *)dir_buf);
            else
                rv = vmu_block_write(dev, dir_block, (const uint8_t *)dir_buf);

            if(rv != 0) {
                dbglog(DBG_ERROR, "vmufs_dir_%s: can't %s block %d on device %c%c\n",
                       write ? "write" : "read",
                       write ? "write" : "read",
                       (int)dir_block, dev->port + 'A', dev->unit + '0');
                return -1;
            }
        }

        dir_block--;
        dir_size--;
        dir_buf += VMU_BLOCK_SIZE / sizeof(vmu_dir_t); /* == 16 */
    }

    return 0;
}

int vmufs_dir_read(maple_device_t *dev, const vmu_root_t *root, vmu_dir_t *dir_buf) {
    return vmufs_dir_ops(dev, root, dir_buf, false);
}

int vmufs_dir_write(maple_device_t *dev, const vmu_root_t *root, vmu_dir_t *dir_buf) {
    return vmufs_dir_ops(dev, root, dir_buf, true);
}

/* Common code for both fat_read and fat_write */
static int vmufs_fat_ops(maple_device_t *dev, const vmu_root_t *root, uint16_t *fat_buf, bool write) {
    int rv;

    /* Find the FAT starting block and length */
    uint16_t fat_block = root->fat_loc;
    uint16_t fat_size = root->fat_size;

    /* We can't reliably handle VMUs with a larger FAT... */
    if(fat_size > 1) {
        dbglog(DBG_ERROR, "vmufs_fat_%s: VMU has >1 (%d) FAT blocks on device %c%c\n",
               write ? "write" : "read",
               (int)fat_size, dev->port + 'A', dev->unit + '0');
        return -1;
    }

    if(!write)
        rv = vmu_block_read(dev, fat_block, (uint8_t *)fat_buf);
    else
        rv = vmu_block_write(dev, fat_block, (const uint8_t *)fat_buf);

    if(rv != 0) {
        dbglog(DBG_ERROR, "vmufs_fat_%s: can't %s block %d on device %c%c (error %d)\n",
               write ? "write" : "read",
               write ? "write" : "read",
               (int)fat_block, dev->port + 'A', dev->unit + '0', rv);
        return -2;
    }

    return 0;
}

int vmufs_fat_read(maple_device_t *dev, const vmu_root_t *root, uint16_t *fat_buf) {
    return vmufs_fat_ops(dev, root, fat_buf, false);
}

int vmufs_fat_write(maple_device_t *dev, const vmu_root_t *root, uint16_t *fat_buf) {
    return vmufs_fat_ops(dev, root, fat_buf, true);
}

int vmufs_dir_find(const vmu_root_t *root, const vmu_dir_t *dir, const char *fn) {
    size_t dcnt = root->dir_size * VMU_BLOCK_SIZE / sizeof(vmu_dir_t);

    for(size_t i = 0; i < dcnt; i++) {
        /* Not a file -> skip it */
        if(dir[i].filetype == VMU_FILE_NONE)
            continue;

        /* Check the filename */
        if(!strncmp(fn, dir[i].filename, VMU_FILENAME_SIZE))
            return i;
    }

    /* Didn't find anything */
    return -1;
}

int vmufs_dir_add(const vmu_root_t *root, vmu_dir_t *dir, const vmu_dir_t *newdirent) {
    size_t dcnt = root->dir_size * VMU_BLOCK_SIZE / sizeof(vmu_dir_t);

    for(size_t i = 0; i < dcnt; i++) {
        /* A file -> skip it */
        if(dir[i].filetype != VMU_FILE_NONE)
            continue;

        /* Copy in the entry */
        memcpy(dir + i, newdirent, sizeof(vmu_dir_t));

        /* Set this entry dirty so its dir block will get written out */
        dir[i].dirty = true;

        return 0;
    }

    /* Didn't find any open spaces */
    return -1;
}

int vmufs_file_read(maple_device_t *dev, const uint16_t *fat, const vmu_dir_t *dirent, void *outbuf) {
    uint8_t *out = (uint8_t *)outbuf;

    /* Find the first block */
    uint16_t curblk = dirent->firstblk;

    /* And the blocks remaining */
    uint16_t blkleft = dirent->filesize;

    /* While we've got stuff remaining... */
    while(blkleft > 0) {
        /* Make sure the FAT matches up with the directory */
        if(curblk == VMU_FAT_UNALLOCATED || curblk == VMU_FAT_LAST_IN_FILE) {
            dbglog(DBG_ERROR, "vmufs_file_read: file '%.12s' ends prematurely in fat on device %c%c\n",
                   dirent->filename, dev->port + 'A', dev->unit + '0');
            return -1;
        }

        /* Read the block */
        int rv = vmu_block_read(dev, curblk, out);

        if(rv != 0) {
            dbglog(DBG_ERROR, "vmufs_file_read: can't read block %d on device %c%c (error %d)\n",
                   curblk, dev->port + 'A', dev->unit + '0', rv);
            return -2;
        }

        /* Scoot our counters */
        curblk = fat[curblk];
        blkleft--;
        out += VMU_BLOCK_SIZE;
    }

    /* Make sure the FAT matches up with the directory */
    if(curblk != VMU_FAT_LAST_IN_FILE) {
        dbglog(DBG_ERROR, "vmufs_file_read: file '%.12s' is sized shorter than in the FAT on device %c%c\n",
               dirent->filename, dev->port + 'A', dev->unit + '0');
        return -3;
    }

    return 0;
}

/* Find an open block for writing in the FAT */
static int vmufs_find_block(const vmu_root_t *root, const uint16_t *fat, const vmu_dir_t *dirent) {
    if(dirent->filetype == VMU_FILE_DATA) {
        /* Data files -- count down from top */
        for(int i = root->blk_cnt - 1; i >= 0; i--) {
            if(fat[i] == VMU_FAT_UNALLOCATED)
                return i;
        }
    }
    else if(dirent->filetype == VMU_FILE_GAME) {
        /* VMU games -- count up from bottom */
        for(int i = 0; i < root->blk_cnt; i++) {
            if(fat[i] == VMU_FAT_UNALLOCATED)
                return i;
        }
    }
    else {
        /* Dunno what this is! */
        dbglog(DBG_ERROR, "vmufs_find_block: file '%.12s' has unknown type %d\n", dirent->filename, dirent->filetype);
        return -1;
    }

    /* No free blocks left */
    {
        dbglog(DBG_ERROR, "vmufs_find_block: can't find any more free blocks for file '%.12s'\n", dirent->filename);
    }
    return -2;
}

/* Write size blocks, of which only the first len bytes come from filebuf.
   The rest of the last block is zero-filled from a bounce buffer, so we
   never read past the end of the caller's data. */
static int vmufs_file_write_len(maple_device_t *dev, const vmu_root_t *root, uint16_t *fat,
                                vmu_dir_t *dir, vmu_dir_t *newdirent, const void *filebuf,
                                size_t size, size_t len) {
    int curblk, blkleft, rv;
    const uint8_t *out = (const uint8_t *)filebuf;

    /* The data has to end somewhere in the last block */
    assert(len > (size - 1) * VMU_BLOCK_SIZE && len <= size * VMU_BLOCK_SIZE);

    /* Files must be at least one block long */
    if(!size) {
        dbglog(DBG_ERROR, "vmufs_file_write: file '%s' is too short (%d blocks)\n", newdirent->filename, size);
        return -3;
    }

    /* Make sure this file isn't already in the directory */
    if(vmufs_dir_find(root, dir, newdirent->filename) >= 0) {
        dbglog(DBG_ERROR, "vmufs_file_write: file '%.12s' is already in the dir on device %c%c\n",
               newdirent->filename, dev->port + 'A', dev->unit + '0');
        return -4;
    }

    /* Don't even start if there isn't enough room to write the whole file */
    uint16_t vmuspaceleft = vmufs_fat_free(root, fat);

    if(vmuspaceleft < size) {
        dbglog(DBG_INFO, "vmufs_file_write: not enough space for file. Need %d blocks, have %d\n", size, vmuspaceleft);
        return -2;  /* Same error as is returned if a block can not be found below */
    }

    /* Find ourselves an open slot for the first block */
    curblk = newdirent->firstblk = vmufs_find_block(root, fat, newdirent);

    if(curblk < 0)
        return curblk;

    /* And the blocks remaining */
    blkleft = newdirent->filesize = size;

    /* While we've got stuff remaining... */
    while(blkleft > 0) {
        /* Write the block, going through the bounce buffer if the
           caller's data ends partway through it */
        if(len < VMU_BLOCK_SIZE) {
            uint8_t tail[VMU_BLOCK_SIZE] = {0};

            memcpy(tail, out, len);
            rv = vmu_block_write(dev, curblk, tail);
        }
        else {
            rv = vmu_block_write(dev, curblk, out);
        }

        if(rv != 0) {
            dbglog(DBG_ERROR, "vmufs_file_write: can't write block %d on device %c%c (error %d)\n",
                   curblk, dev->port + 'A', dev->unit + '0', rv);
            return -5;
        }

        /* Scoot our counters */
        blkleft--;
        out += VMU_BLOCK_SIZE;
        len -= VMU_BLOCK_SIZE;

        /* If we have blocks left, find another free block. Otherwise,
           write out a terminator. */
        if(blkleft) {
            // Set the pointer to the terminator just in case:
            // a) vmufs_find_block() fails to find a block, AND
            // b) the calling code for some reason writes the FAT back out anyway.
            // This may render the save game unusable but at least we won't link
            // into some other file (or worse, a game!)
            fat[curblk] = VMU_FAT_LAST_IN_FILE;
            rv = vmufs_find_block(root, fat, newdirent);

            if(rv < 0)
                return rv;

            fat[curblk] = rv;
            curblk = rv;
        }
        else {
            fat[curblk] = VMU_FAT_LAST_IN_FILE;
        }
    }

    /* Add the entry to the directory */
    if(vmufs_dir_add(root, dir, newdirent) < 0) {
        dbglog(DBG_ERROR, "vmufs_file_write: can't find an open dirent on device %c%c\n",
               dev->port + 'A', dev->unit + '0');
        return -6;
    }

    return 0;
}

int vmufs_file_write(maple_device_t *dev, const vmu_root_t *root, uint16_t *fat,
                     vmu_dir_t *dir, vmu_dir_t *newdirent, const void *filebuf, size_t size) {
    return vmufs_file_write_len(dev, root, fat, dir, newdirent, filebuf,
                                size, size * VMU_BLOCK_SIZE);
}

int vmufs_file_delete(const vmu_root_t *root, uint16_t *fat, vmu_dir_t *dir, const char *fn) {
    uint16_t blk, nextblk;

    /* Find the file */
    int idx = vmufs_dir_find(root, dir, fn);

    if(idx < 0) {
        dbglog(DBG_ERROR, "vmufs_file_delete: can't find file '%s'\n", fn);
        return -1;
    }

    /* Find its first block, and go through clearing FAT blocks. */
    blk = dir[idx].firstblk;

    while(blk != VMU_FAT_LAST_IN_FILE) {
        if(blk == VMU_FAT_UNALLOCATED || blk > root->blk_cnt) {
            dbglog(DBG_ERROR, "vmufs_file_delete: inconsistency -- corrupt FAT or dir\n");
            return -2;
        }

        /* Free it */
        nextblk = fat[blk];
        fat[blk] = VMU_FAT_UNALLOCATED;

        /* Move to the next one */
        blk = nextblk;
    }

    /* Now clear out its dirent also */
    memset(dir + idx, 0, sizeof(vmu_dir_t));

    /* Set it dirty so it'll be flushed out */
    dir[idx].dirty = true;

    return 0;
}

/* hee hee :) */
uint16_t vmufs_fat_free(const vmu_root_t *root, const uint16_t *fat) {
    uint16_t freeblocks = 0;

    for(size_t i = 0; i < root->blk_cnt; i++) {
        /* only count user blocks */
        if(fat[i] == VMU_FAT_UNALLOCATED)
            freeblocks++;
    }

    return freeblocks;
}

uint16_t vmufs_dir_free(const vmu_root_t *root, const vmu_dir_t *dir) {
    uint16_t freeblocks = 0;

    for(size_t i = 0; i < root->dir_size * VMU_BLOCK_SIZE / sizeof(vmu_dir_t); i++) {
        if(dir[i].filetype == VMU_FILE_NONE)
            freeblocks++;
    }

    return freeblocks;
}

int vmufs_mutex_lock(void) {
    return mutex_lock(&mutex);
}

int vmufs_mutex_unlock(void) {
    return mutex_unlock(&mutex);
}

/* ****************** Higher level functions ******************** */

/* Internal function to tear everything down for you */
static void vmufs_teardown(vmu_dir_t *dir, uint16_t *fat) {
    free(dir);
    free(fat);

    vmufs_mutex_unlock();
}

/* Internal function gets everything setup for you */
__nonnull((2)) /* root will not be null */
static int vmufs_setup(maple_device_t *dev, vmu_root_t *root, vmu_dir_t **dir, int *dirsize,
                       uint16_t **fat, int *fatsize) {
    /* Check to make sure this is a valid device right now */
    if(!dev || !(dev->info.functions & MAPLE_FUNC_MEMCARD)) {
        if(!dev)
            dbglog(DBG_ERROR, "vmufs_setup: device is invalid\n");
        else
            dbglog(DBG_ERROR, "vmufs_setup: device %c%c is not a memory card\n",
                   dev->port + 'A', dev->unit + '0');

        return -1;
    }

    vmufs_mutex_lock();

    /* Read its root block */
    if(vmufs_root_read(dev, root) < 0)
        goto dead;

    if(dir) {
        /* Alloc enough space for the whole dir, and ensure it's 0'd */
        *dirsize = vmufs_dir_blocks(root);
        *dir = (vmu_dir_t *)calloc(1, *dirsize);

        if(!*dir) {
            dbglog(DBG_ERROR, "vmufs_setup: can't alloc %d bytes for dir on device %c%c\n",
                   *dirsize, dev->port + 'A', dev->unit + '0');
            goto dead;
        }

        /* Read it */
        if(vmufs_dir_read(dev, root, *dir) < 0) {
            goto dead;
        }
    }

    if(fat) {
        /* Alloc enough space for the fat */
        *fatsize = vmufs_fat_blocks(root);
        *fat = (uint16_t *)malloc(*fatsize);

        if(!*fat) {
            dbglog(DBG_ERROR, "vmufs_setup: can't alloc %d bytes for FAT on device %c%c\n",
                   *fatsize, dev->port + 'A', dev->unit + '0');
            goto dead;
        }

        /* Read it */
        if(vmufs_fat_read(dev, root, *fat) < 0) {
            goto dead;
        }
    }

    /* Ok, everything's cool */
    return 0;

dead:
    /* Tear any that were passed in down. */
    vmufs_teardown(dir ? *dir : NULL, fat ? *fat : NULL);
    return -1;
}

int vmufs_readdir(maple_device_t *dev, vmu_dir_t **outbuf, int *outcnt) {
    vmu_root_t root;
    vmu_dir_t *dir;
    int dircnt = 0, dirsize, rv = 0;

    *outbuf = NULL;
    *outcnt = 0;

    /* Init everything */
    if(vmufs_setup(dev, &root, &dir, &dirsize, NULL, NULL) < 0)
        return -1;

    /* Go through and move all entries to the lowest-numbered spots. */
    for(size_t i = 0; i < dirsize / sizeof(vmu_dir_t); i++) {
        /* Skip blanks */
        if(dir[i].filetype == VMU_FILE_NONE)
            continue;

        /* Not a blank -- look for an earlier slot that's empty. If
           we don't find one, just leave it alone. */
        for(size_t j = 0; j < i; j++) {
            if(dir[j].filetype == VMU_FILE_NONE) {
                memcpy(dir + j, dir + i, sizeof(vmu_dir_t));
                dir[i].filetype = VMU_FILE_NONE;
                break;
            }
        }

        /* Update the entry count */
        dircnt++;
    }

    /* Resize the buffer to match the number of entries */
    *outcnt = dircnt;
    *outbuf = (vmu_dir_t *)realloc(dir, dircnt * sizeof(vmu_dir_t));

    if(!*outbuf && dircnt) {
        dbglog(DBG_ERROR, "vmufs_readdir: can't realloc %d bytes for dir on device %c%c\n",
               dircnt * sizeof(vmu_dir_t), dev->port + 'A', dev->unit + '0');
        free(dir);
        rv = -2;
        goto ex;
    }

ex:
    vmufs_teardown(NULL, NULL);
    return rv;
}

/* Shared code between read/read_dirent */
static int vmufs_read_common(maple_device_t *dev, const vmu_dir_t *dirent, const uint16_t *fat, void **outbuf, int *outsize) {
    /* Allocate the output space */
    int filesize = dirent->filesize * VMU_BLOCK_SIZE;
    void *file = malloc(filesize);

    if(!file) {
        dbglog(DBG_ERROR, "vmufs_read: can't alloc %d bytes for reading a file  on device %c%c\n",
               filesize, dev->port + 'A', dev->unit + '0');
        return -1;
    }

    /* Ok, go ahead and read it */
    if(vmufs_file_read(dev, fat, dirent, file) < 0) {
        free(file);
        return -1;
    }

    *outsize = filesize;
    *outbuf = file;
    return 0;
}

int vmufs_read(maple_device_t *dev, const char *fn, void **outbuf, int *outsize) {
    vmu_root_t  root;
    vmu_dir_t   *dir = NULL;
    uint16_t    *fat = NULL;
    int     fatsize, dirsize, idx, rv = 0;

    /* Init everything */
    if(vmufs_setup(dev, &root, &dir, &dirsize, &fat, &fatsize) < 0)
        return -1;

    /* Look for the file we want */
    idx = vmufs_dir_find(&root, dir, fn);

    if(idx < 0) {
        //dbglog(DBG_ERROR, "vmufs_read: can't find file '%s' on device %c%c\n",
        //  fn, dev->port+'A', dev->unit+'0');
        rv = -2;
        goto ex;
    }

    if(vmufs_read_common(dev, dir + idx, fat, outbuf, outsize) < 0) {
        rv = -3;
        goto ex;
    }

ex:
    vmufs_teardown(dir, fat);
    return rv;
}

int vmufs_read_dirent(maple_device_t *dev, const vmu_dir_t *dirent, void **outbuf, int *outsize) {
    vmu_root_t  root;
    uint16_t      *fat = NULL;
    int     fatsize, rv = 0;

    /* Init everything */
    if(vmufs_setup(dev, &root, NULL, NULL, &fat, &fatsize) < 0)
        return -1;

    if(vmufs_read_common(dev, dirent, fat, outbuf, outsize) < 0)
        rv = -2;

    vmufs_teardown(NULL, fat);
    return rv;
}

/* Returns 0 for success, -7 for 'not enough space', and other values for other errors. :-)  */
int vmufs_write(maple_device_t *dev, const char *fn, void *inbuf, int insize, int flags) {
    vmu_root_t  root;
    vmu_dir_t   *dir = NULL, nd;
    uint16_t    *fat = NULL;
    int     oldinsize, fatsize, dirsize, idx, rv = 0, st;

    if(insize <= 0) {
        dbglog(DBG_ERROR, "vmufs_write: can't write file '%s' with size %d\n", fn, insize);
        return -1;
    }

    /* Round up the size if necessary */
    oldinsize = insize;
    insize = __align_up(insize, VMU_BLOCK_SIZE);

    if(oldinsize != insize) {
        dbglog(DBG_WARNING, "vmufs_write: padded file '%s' from %d to %d bytes\n",
               fn, oldinsize, insize);
    }

    /* Init everything */
    if(vmufs_setup(dev, &root, &dir, &dirsize, &fat, &fatsize) < 0)
        return -1;

    /* Check if the file already exists */
    idx = vmufs_dir_find(&root, dir, fn);

    if(idx >= 0) {
        if(!(flags & VMUFS_OVERWRITE)) {
            dbglog(DBG_ERROR, "vmufs_write: file '%s' already exists on device %c%c\n",
                   fn, dev->port + 'A', dev->unit + '0');
            rv = -2;
            goto ex;
        }
        else {
            /* Check if there enough free blocks before deletion */
            int blksfile = insize / VMU_BLOCK_SIZE;
            int blkavail = dir[idx].filesize + vmufs_fat_free(&root, fat);
            if(blkavail < blksfile) {
                dbglog(
                    DBG_INFO, "vmufs_write: not enough space for file. Need %d blocks, have %d\n", blksfile, blkavail
                );
                rv =  -7;
                goto ex;
            }

            if(vmufs_file_delete(&root, fat, dir, fn) < 0) {
                dbglog(DBG_ERROR, "vmufs_write: can't delete old file '%s' on device %c%c\n",
                       fn, dev->port + 'A', dev->unit + '0');
                rv = -3;
                goto ex;
            }
        }
    }

    /* Fill out a new dirent for this file */
    memset(&nd, 0, sizeof(nd));
    nd.filetype = (flags & VMUFS_VMUGAME) ? VMU_FILE_GAME : VMU_FILE_DATA;
    nd.copyprotect = (flags & VMUFS_NOCOPY) ? VMU_FILE_PROTECTED : VMU_FILE_COPYABLE;
    nd.firstblk = 0;

    strncpy(nd.filename, fn, VMU_FILENAME_SIZE);

    vmufs_dir_fill_time(&nd);
    nd.filesize = insize / VMU_BLOCK_SIZE;
    nd.hdroff = (flags & VMUFS_VMUGAME) ? 1 : 0;
    nd.dirty = true;

    // If any of these fail, the action to take can be decided by the caller.

    /* Write out the data and update our structs */
    if((st = vmufs_file_write_len(dev, &root, fat, dir, &nd, inbuf,
                                   insize / VMU_BLOCK_SIZE, oldinsize)) < 0) {
        if(st == -2)
            rv = -7;
        else
            rv = -4;
        goto ex;
    }

    /* Ok, everything's looking good so far.. update the FAT */
    if(vmufs_fat_write(dev, &root, fat) < 0) {
        rv = -5;
        goto ex;
    }

    /* This is the critical point. If the dir doesn't save correctly, then
       we may have an unusable card (until it's reformatted) or leaked
       blocks not attached to a file. Cross your fingers! */
    if(vmufs_dir_write(dev, &root, dir) < 0) {
        /* doh! */
        dbglog(DBG_ERROR, "vmufs_write: warning, card may be corrupted or leaking blocks!\n");
        rv = -6;
        goto ex;
    }

    /* Looks like everything was good */
ex:
    vmufs_teardown(dir, fat);
    return rv;
}

int vmufs_delete(maple_device_t *dev, const char *fn) {
    vmu_root_t  root;
    vmu_dir_t   *dir = NULL;
    uint16_t    *fat = NULL;
    int     fatsize, dirsize, rv = 0;

    /* Init everything */
    if(vmufs_setup(dev, &root, &dir, &dirsize, &fat, &fatsize) < 0)
        return -2;

    /* Ok, try to delete the file */
    rv = vmufs_file_delete(&root, fat, dir, fn);

    if(rv < 0) goto ex;

    /* If we succeeded, write back the dir and fat */
    if(vmufs_dir_write(dev, &root, dir) < 0) {
        rv = -2;
        goto ex;
    }

    /* This is the critical point. If the fat doesn't save correctly, then
       we may have an unusable card (until it's reformatted) or leaked
       blocks not attached to a file. Cross your fingers! */
    if(vmufs_fat_write(dev, &root, fat) < 0) {
        /* doh! */
        dbglog(DBG_ERROR, "vmufs_delete: warning, card may be corrupted or leaking blocks!\n");
        rv = -2;
        goto ex;
    }

    /* Looks like everything was good */
ex:
    vmufs_teardown(dir, fat);
    return rv;
}

int vmufs_free_blocks(maple_device_t *dev) {
    vmu_root_t  root;
    uint16_t      *fat = NULL;
    int     fatsize, rv;

    /* Init everything */
    if(vmufs_setup(dev, &root, NULL, NULL, &fat, &fatsize) < 0)
        return -1;

    rv = vmufs_fat_free(&root, fat);

    vmufs_teardown(NULL, fat);
    return rv;
}

int vmufs_init(void) {
    return 0;
}

int vmufs_shutdown(void) {
    mutex_destroy(&mutex);
    return 0;
}
