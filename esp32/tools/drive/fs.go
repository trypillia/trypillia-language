package main

import (
	"encoding/hex"
	"fmt"
	"strconv"
	"strings"

	"github.com/winfsp/cgofuse/fuse"
)

type drive struct {
	fuse.FileSystemBase
	d     *device
	ready chan struct{}
}

func (fs *drive) Init() { close(fs.ready) }

func key(path string) (string, int) {
	name := strings.TrimPrefix(path, "/")
	if len(name) > 30 {
		return "", -fuse.ENAMETOOLONG
	}
	if name == "" || strings.ContainsAny(name, "/\\") || strings.Contains(name, "..") || name == "." || name == ".boot_guard" {
		return "", -fuse.ENOENT
	}
	for _, c := range name {
		if c < 32 || c == 127 {
			return "", -fuse.EINVAL
		}
	}
	return hex.EncodeToString([]byte(name)), 0
}

func (fs *drive) op(verb, path, tail string) (string, int) {
	name, c := key(path)
	if c != 0 {
		return "", c
	}
	return fs.d.command(verb+" "+name+" "+tail, nil)
}

func (fs *drive) Getattr(path string, st *fuse.Stat_t, fh uint64) int {
	st.Nlink = 1
	st.Uid, st.Gid, _ = fuse.Getcontext()
	if path == "/" {
		st.Mode = fuse.S_IFDIR | 0700
		st.Nlink = 2
		return 0
	}
	size, c := fs.op("stat", path, "")
	if c != 0 {
		return c
	}
	var n, modified int64
	_, err := fmt.Sscan(size, &n, &modified)
	st.Mtim.Sec = modified
	st.Atim = st.Mtim
	st.Ctim = st.Mtim
	if err != nil || n < 0 {
		return -fuse.EIO
	}
	st.Mode = fuse.S_IFREG | 0600
	st.Size = n
	return 0
}

func (fs *drive) Readdir(path string, fill func(string, *fuse.Stat_t, int64) bool, off int64, fh uint64) int {
	if path != "/" {
		return -fuse.ENOTDIR
	}
	names := []string{".", ".."}
	_, c := fs.d.command("list", func(s string) {
		b, e := hex.DecodeString(s)
		if e == nil {
			if _, c := key("/" + string(b)); c == 0 {
				names = append(names, string(b))
			}
		}
	})
	if c != 0 {
		return c
	}
	for _, n := range names {
		if !fill(n, nil, 0) {
			break
		}
	}
	return 0
}

func (fs *drive) Open(path string, flags int) (int, uint64) {
	var st fuse.Stat_t
	c := fs.Getattr(path, &st, 0)
	if c == 0 && flags&fuse.O_TRUNC != 0 {
		c = fs.Truncate(path, 0, 0)
	}
	return c, 0
}

func (fs *drive) Create(path string, flags int, mode uint32) (int, uint64) {
	_, c := fs.op("create", path, "")
	return c, 0
}

func (fs *drive) Truncate(path string, n int64, fh uint64) int {
	_, c := fs.op("truncate", path, strconv.FormatInt(n, 10))
	return c
}

func (fs *drive) Unlink(path string) int { _, c := fs.op("remove", path, ""); return c }

func (fs *drive) Rename(from, to string) int {
	dest, c := key(to)
	if c != 0 {
		return c
	}
	_, c = fs.op("rename", from, dest)
	return c
}

func (fs *drive) Read(path string, b []byte, off int64, fh uint64) int {
	done := 0
	for done < len(b) {
		count := min(512, len(b)-done)
		value, c := fs.op("read", path, fmt.Sprintf("%d %d", off+int64(done), count))
		if c != 0 {
			return c
		}
		bytes, e := hex.DecodeString(value)
		if e != nil || len(bytes) > count {
			return -fuse.EIO
		}
		copy(b[done:], bytes)
		done += len(bytes)
		if len(bytes) < count {
			break
		}
	}
	return done
}

func (fs *drive) Write(path string, b []byte, off int64, fh uint64) int {
	done := 0
	for done < len(b) {
		count := min(512, len(b)-done)
		_, c := fs.op("write", path, fmt.Sprintf("%d %s", off+int64(done), hex.EncodeToString(b[done:done+count])))
		if c != 0 {
			if done > 0 {
				return done
			}
			return c
		}
		done += count
	}
	return done
}

func (fs *drive) Statfs(path string, st *fuse.Statfs_t) int {
	data, c := fs.d.command("space", nil)
	if c != 0 {
		return c
	}
	var total, free uint64
	if _, e := fmt.Sscan(data, &total, &free); e != nil {
		return -fuse.EIO
	}
	st.Bsize = 512
	st.Frsize = 512
	st.Blocks = total / 512
	st.Bavail = free / 512
	st.Bfree = st.Bavail
	st.Namemax = 30
	return 0
}

func (fs *drive) Flush(string, uint64) int { return 0 }

func (fs *drive) Fsync(string, bool, uint64) int { return 0 }

func (fs *drive) Utimens(path string, times []fuse.Timespec) int {
	if len(times) != 2 {
		return -fuse.EINVAL
	}
	_, code := fs.op("mtime", path, strconv.FormatInt(times[1].Sec, 10))
	return code
}
