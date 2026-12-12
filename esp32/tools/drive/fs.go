package main

import (
	"strings"

	"github.com/winfsp/cgofuse/fuse"
)

type drive struct {
	fuse.FileSystemBase
	d     *device
	ready chan struct{}
}

func (fs *drive) Init() { close(fs.ready) }

// base turns a FUSE path into the bare file name used by the protocol.
func base(path string) string { return strings.TrimPrefix(path, "/") }

func (fs *drive) Getattr(path string, st *fuse.Stat_t, fh uint64) int {
	st.Nlink = 1
	st.Uid, st.Gid, _ = fuse.Getcontext()
	if path == "/" {
		st.Mode = fuse.S_IFDIR | 0700
		st.Nlink = 2
		return 0
	}
	info, err := fs.d.client.Stat(base(path))
	if err != nil {
		return errno(err)
	}
	st.Mtim.Sec = info.Modified
	st.Atim = st.Mtim
	st.Ctim = st.Mtim
	st.Mode = fuse.S_IFREG | 0600
	st.Size = info.Size
	return 0
}

func (fs *drive) Readdir(path string, fill func(string, *fuse.Stat_t, int64) bool, off int64, fh uint64) int {
	if path != "/" {
		return -fuse.ENOTDIR
	}
	files, err := fs.d.client.List()
	if err != nil {
		return errno(err)
	}
	for _, n := range append([]string{".", ".."}, files...) {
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
	return errno(fs.d.client.Create(base(path))), 0
}

func (fs *drive) Truncate(path string, n int64, fh uint64) int {
	return errno(fs.d.client.Truncate(base(path), n))
}

func (fs *drive) Unlink(path string) int { return errno(fs.d.client.Remove(base(path))) }

func (fs *drive) Rename(from, to string) int {
	return errno(fs.d.client.Rename(base(from), base(to)))
}

func (fs *drive) Read(path string, b []byte, off int64, fh uint64) int {
	n, err := fs.d.client.Read(base(path), off, b)
	if err != nil {
		return errno(err)
	}
	return n
}

func (fs *drive) Write(path string, b []byte, off int64, fh uint64) int {
	n, err := fs.d.client.Write(base(path), off, b)
	if err != nil && n == 0 {
		return errno(err)
	}
	return n
}

func (fs *drive) Statfs(path string, st *fuse.Statfs_t) int {
	total, free, err := fs.d.client.Space()
	if err != nil {
		return errno(err)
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
	return errno(fs.d.client.SetModified(base(path), times[1].Sec))
}
