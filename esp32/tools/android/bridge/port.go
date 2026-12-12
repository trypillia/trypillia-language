// Package drive is the gomobile-facing wrapper around the shared FS1 client.
// It exposes only types gomobile can bind: no unsigned integers, no slices
// other than []byte, and at most one result besides an error.
package drive

import "trypillia/fs1"

// Port is implemented on the Android side on top of a USB serial port.
type Port interface {
	// Read waits briefly for data and returns up to size bytes. An empty
	// result means that nothing arrived in time and is not an error.
	Read(size int) ([]byte, error)
	// Write sends all of p or fails.
	Write(p []byte) error
	// Close releases the port.
	Close() error
}

// portAdapter gives a Port the io.ReadWriter shape the fs1 client expects.
// Passing []byte into a Java callback would copy it, so reads return a fresh
// slice instead of filling the caller's buffer.
type portAdapter struct{ port Port }

func (a portAdapter) Read(b []byte) (int, error) {
	data, err := a.port.Read(len(b))
	if err != nil {
		return 0, err
	}
	return copy(b, data), nil
}

func (a portAdapter) Write(b []byte) (int, error) {
	if err := a.port.Write(b); err != nil {
		return 0, err
	}
	return len(b), nil
}

var _ = fs1.DefaultTimeout
