// Package fs1 implements the host side of the Trypillia FS1 line protocol
// spoken by the ESP32 firmware over a serial link. It has no cgo or
// platform-specific dependencies so it can be shared by the desktop drive
// and the Android client.
package fs1

import "errors"

// Errno is a protocol-level error. Values follow Linux errno numbering; each
// platform front end translates them to its own error codes.
type Errno int

const (
	ENOENT       Errno = 2
	EIO          Errno = 5
	EEXIST       Errno = 17
	ENOTDIR      Errno = 20
	EINVAL       Errno = 22
	ENOSPC       Errno = 28
	ENAMETOOLONG Errno = 36
)

func (e Errno) Error() string {
	switch e {
	case ENOENT:
		return "ENOENT: no such file"
	case EIO:
		return "EIO: input/output error"
	case EEXIST:
		return "EEXIST: file exists"
	case ENOTDIR:
		return "ENOTDIR: not a directory"
	case EINVAL:
		return "EINVAL: invalid argument"
	case ENOSPC:
		return "ENOSPC: no space left on device"
	case ENAMETOOLONG:
		return "ENAMETOOLONG: file name too long"
	}
	return "EIO: unknown error"
}

// AsErrno extracts an Errno from err, falling back to EIO.
func AsErrno(err error) Errno {
	var e Errno
	if errors.As(err, &e) {
		return e
	}
	return EIO
}
