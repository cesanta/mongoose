// Copyright (c) 2023 Cesanta Software Limited
// SPDX-License-Identifier: GPL-2.0-only or commercial

#include "flash.h"
#include "util.h"
#include "lfs.h"

#if MG_ENABLE_LFS

#ifndef LFS_USE_RAM
#define LFS_USE_RAM 0  // If 1, use RAM FS. If 0, use flash
#endif

#ifndef MG_LFS_SIZE
#define MG_LFS_SIZE (64 * 1024)
#endif

#ifndef MG_LFS_BUF_SIZE
#define MG_LFS_BUF_SIZE 64  // Buffer size used for reads, writes, and cache
#endif

#ifndef MG_LFS_FD_BASE
#define MG_LFS_FD_BASE 12000  // Starting file descriptor number
#endif

#ifndef MG_LFS_FLASH
#define MG_LFS_FLASH mg_flash  // Flash used by the FS, struct mg_flash *
#endif

#if LFS_USE_RAM && !defined(MG_LFS_BLOCK_SIZE)
#define MG_LFS_BLOCK_SIZE 8192
#endif

struct mg_lfs_fd {
  struct mg_lfs_fd *next;
  bool isopen;
  lfs_file_t file;
  lfs_dir_t dir;
  int fd;
};

static lfs_t s_lfs;
static struct mg_lfs_fd *s_fds;
static uint8_t *s_fs;
static bool s_lfs_ready;
#if LFS_USE_RAM
static uint8_t *s_ram_fs;
#endif

static int lfs_driver_read(const struct lfs_config *cfg, lfs_block_t block,
                           lfs_off_t off, void *buf, lfs_size_t len);
static int lfs_driver_prog(const struct lfs_config *cfg, lfs_block_t block,
                           lfs_off_t off, const void *buf, lfs_size_t len);
static int lfs_driver_erase(const struct lfs_config *cfg, lfs_block_t block);
static int lfs_driver_sync(const struct lfs_config *cfg);

static struct lfs_config s_cfg = {
    .read = lfs_driver_read,
    .prog = lfs_driver_prog,
    .erase = lfs_driver_erase,
    .sync = lfs_driver_sync,
    .block_cycles = 200,
    .cache_size = MG_LFS_BUF_SIZE,
    .read_size = MG_LFS_BUF_SIZE,
    .prog_size = MG_LFS_BUF_SIZE,
    .lookahead_size = MG_LFS_BUF_SIZE / 8,
};

static int lfs_driver_read(const struct lfs_config *cfg, lfs_block_t block,
                           lfs_off_t off, void *buf, lfs_size_t len) {
  uint8_t *src = &s_fs[block * cfg->block_size + off];
#if LFS_USE_RAM
  memmove(buf, src, len);
#else
  struct mg_flash *f = MG_LFS_FLASH;  // Variable: &x != NULL is a warning
  if (f == NULL || !f->read_fn(src, buf, len)) return LFS_ERR_IO;
#endif
  return 0;
}

static int lfs_driver_prog(const struct lfs_config *cfg, lfs_block_t block,
                           lfs_off_t off, const void *buf, lfs_size_t len) {
  uint8_t *dst = &s_fs[block * cfg->block_size + off];
#if LFS_USE_RAM
  memmove(dst, buf, len);
#else
  struct mg_flash *f = MG_LFS_FLASH;
  if (f == NULL || !f->write_fn(dst, buf, len)) return LFS_ERR_IO;
#endif
  return 0;
}

static int lfs_driver_erase(const struct lfs_config *cfg, lfs_block_t block) {
  (void) cfg, (void) block;
  return 0;
}

static int lfs_driver_sync(const struct lfs_config *cfg) {
  (void) cfg;
  return 0;
}

bool mg_lfs_init(size_t size) {
  //bool ok = false;
  MG_DEBUG(("size: %zu", size));
  if (s_lfs_ready) return true;
  if (size == 0) {
    MG_ERROR(("invalidsize = 0"));
  } else {
#if LFS_USE_RAM
    s_cfg.block_size = MG_LFS_BLOCK_SIZE;
    if (s_ram_fs == NULL) s_ram_fs = (uint8_t *) mg_calloc(1, size);
    s_fs = s_ram_fs;
#else
    struct mg_flash *f = MG_LFS_FLASH;
    if (f == NULL) {
      MG_ERROR(("no flash"));
    } else if (f->init_fn != NULL && !f->init_fn(f)) {
      MG_ERROR(("flash init failed"));
    } else if (f->secsz == 0 || f->size < size) {
      MG_ERROR(("secsz %zu flash_size %zu < size %zu", f->secsz, f->size,
                size));
    } else if (f->read_fn == NULL || f->write_fn == NULL) {
      MG_ERROR(("flash read_fn or write_fn == NULL"));
    } else {
      s_cfg.block_size = f->secsz;
      s_fs = (uint8_t *) f->start + f->size - size;
    }
#endif
    // s_fs can be NULL for a flash that starts at 0, e.g. an SPI flash
    if ((LFS_USE_RAM && s_fs == NULL) || s_cfg.block_size == 0 ||
        size % s_cfg.block_size != 0) {
      MG_ERROR(("s_fs %p blk_size %zu size %zu", s_fs, s_cfg.block_size));
    } else {
      s_cfg.block_count = (lfs_size_t) (size / s_cfg.block_size);
      if (s_cfg.block_count == 0) {
        MG_ERROR(("blk_count == 0"));
      } else {
        if (lfs_mount(&s_lfs, &s_cfg) != 0) lfs_format(&s_lfs, &s_cfg);
        if (lfs_mount(&s_lfs, &s_cfg) != 0) {
          MG_ERROR(("lfs_mount"));
        } else {
          s_lfs_ready = true;
        }
      }
    }
  }
  return s_lfs_ready;
}

static struct mg_lfs_fd *find_fd(int fd) {
  struct mg_lfs_fd *f;
  for (f = s_fds; f != NULL; f = f->next) {
    if (f->isopen && f->fd == fd) return f;
  }
  return NULL;
}

static struct mg_lfs_fd *open_fd(void) {
  struct mg_lfs_fd *f = NULL, *p = s_fds;
  if (s_lfs_ready == false) mg_lfs_init(MG_LFS_SIZE);
  if (s_lfs_ready && (f = (struct mg_lfs_fd *) mg_calloc(1, sizeof(*f)))) {
    f->isopen = true, f->fd = MG_LFS_FD_BASE, f->next = s_fds;
    while (p != NULL) p = p->fd == f->fd ? (f->fd++, s_fds) : p->next;
    s_fds = f;
  }
  return f;
}

static int close_fd(struct mg_lfs_fd *fd) {
  struct mg_lfs_fd **f = &s_fds;
  while (*f != NULL && *f != fd) f = &(*f)->next;
  if (*f == NULL) return -1;
  *f = fd->next;
  fd->isopen = false;
  mg_free(fd);
  return 0;
}

int _open(const char *path, int flags, mode_t mode) {
  int err, lfs_flags = 0, fd = -1;
  struct mg_lfs_fd *f = open_fd();
  (void) mode;
  MG_DEBUG(("%s -> %p, lfs_ready %d", path, f, s_lfs_ready));
  if (f == NULL) return -1;
  fd = f->fd;
  if ((flags & 3) == O_RDONLY) lfs_flags |= LFS_O_RDONLY;
  if ((flags & 3) == O_WRONLY) lfs_flags |= LFS_O_WRONLY;
  if ((flags & 3) == O_RDWR) lfs_flags |= LFS_O_RDWR;
  if (flags & O_CREAT) lfs_flags |= LFS_O_CREAT;
  if (flags & O_TRUNC) lfs_flags |= LFS_O_TRUNC;
  if (flags & O_APPEND) lfs_flags |= LFS_O_APPEND;
  err = lfs_file_open(&s_lfs, &f->file, path, lfs_flags);
  if (err < 0) close_fd(f), fd = -1;
  return fd;
}

int _close(int fd) {
  struct mg_lfs_fd *f = find_fd(fd);
  if (fd < 3) return 0;
  if (f == NULL) return -1;
  lfs_file_close(&s_lfs, &f->file);
  close_fd(f);
  return 0;
}

int _write(int fd, char *ptr, int len) {
  struct mg_lfs_fd *f = find_fd(fd);
  return fd < 3 ? len
                : f == NULL ? -1 : lfs_file_write(&s_lfs, &f->file, ptr, len);
}

int _read(int fd, char *ptr, int len) {
  struct mg_lfs_fd *f = find_fd(fd);
  return fd < 3 ? 0 : f == NULL ? -1 : lfs_file_read(&s_lfs, &f->file, ptr, len);
}

int _lseek(int fd, int offset, int whence) {
  struct mg_lfs_fd *f = find_fd(fd);
  return fd < 3 ? 0
                : f == NULL ? -1 : lfs_file_seek(&s_lfs, &f->file, offset,
                                                  whence);
}

int _rename(const char *oldname, const char *newname) {
  if (s_lfs_ready == false) mg_lfs_init(MG_LFS_SIZE);
  return s_lfs_ready ? lfs_rename(&s_lfs, oldname, newname) : -1;
}

// Some libc rename() implementations have no atomic rename syscall and emulate
// it as link() + unlink() instead of calling _rename() directly. LittleFS has
// no real hard links, but forwarding to _rename() gives the same end result
// (oldname becomes newname), which is all mg_file_write()'s atomic-write
// pattern (write to a temp file, then rename it into place) needs
int _link(const char *oldname, const char *newname) {
  return _rename(oldname, newname);
}

int _unlink(const char *a) {
  if (s_lfs_ready == false) mg_lfs_init(MG_LFS_SIZE);
  return s_lfs_ready ? lfs_remove(&s_lfs, a) : -1;
}

DIR *opendir(const char *name) {
  struct mg_lfs_fd *f = open_fd();
  if (f == NULL) return NULL;
  if (lfs_dir_open(&s_lfs, &f->dir, name) != 0) {
    close_fd(f);
    f = NULL;
  }
  return (DIR *) f;
}

int closedir(DIR *dir) {
  struct mg_lfs_fd *f = (struct mg_lfs_fd *) dir;
  if (f == NULL || find_fd(f->fd) != f) return -1;
  lfs_dir_close(&s_lfs, &f->dir);
  return close_fd(f);
}

struct dirent *readdir(DIR *dir) {
  static struct dirent dirent;
  struct mg_lfs_fd *f = (struct mg_lfs_fd *) dir;
  struct lfs_info info;
  if (f == NULL || !f->isopen) return NULL;
  if (lfs_dir_read(&s_lfs, &f->dir, &info) < 1) return NULL;
  memset(&dirent, 0, sizeof(dirent));
  strncpy(dirent.d_name, info.name, sizeof(dirent.d_name) - 1);
  if (info.type == LFS_TYPE_DIR) dirent.d_type |= DT_DIR;
  if (info.type == LFS_TYPE_REG) dirent.d_type |= DT_REG;
  return &dirent;
}

int _stat(const char *path, struct stat *st) {
  struct lfs_info info;
  if (s_lfs_ready == false) mg_lfs_init(MG_LFS_SIZE);
  if (!s_lfs_ready || lfs_stat(&s_lfs, path, &info) != 0) return -1;
  memset(st, 0, sizeof(*st));
  st->st_mode = info.type == LFS_TYPE_DIR ? S_IFDIR : S_IFREG;
  st->st_size = info.size;
  return 0;
}

int _fstat(int fd, struct stat *st) {
  if (fd >= 3 && find_fd(fd) == NULL) return -1;
  st->st_mode = S_IFCHR;
  return 0;
}

int mkdir(const char *path, mode_t mode) {
  (void) mode;
  if (s_lfs_ready == false) mg_lfs_init(MG_LFS_SIZE);
  return s_lfs_ready ? lfs_mkdir(&s_lfs, path) : -1;
}
#endif
