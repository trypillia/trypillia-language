package main

import (
	"trypillia/fs1"

	"github.com/winfsp/cgofuse/fuse"
)

// errno translates a protocol error into the negative FUSE code that
// cgofuse expects on the current platform. A nil error maps to zero.
func errno(err error) int {
	if err == nil {
		return 0
	}
	switch fs1.AsErrno(err) {
	case fs1.ENOENT:
		return -fuse.ENOENT
	case fs1.EEXIST:
		return -fuse.EEXIST
	case fs1.ENOTDIR:
		return -fuse.ENOTDIR
	case fs1.EINVAL:
		return -fuse.EINVAL
	case fs1.ENOSPC:
		return -fuse.ENOSPC
	case fs1.ENAMETOOLONG:
		return -fuse.ENAMETOOLONG
	}
	return -fuse.EIO
}
