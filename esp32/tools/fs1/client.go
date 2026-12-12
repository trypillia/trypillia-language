package fs1

import (
	"bufio"
	"crypto/rand"
	"encoding/hex"
	"errors"
	"io"
	"strings"
	"sync"
	"time"
)

// DefaultTimeout bounds a single command round trip.
const DefaultTimeout = 4 * time.Second

// maxLine caps how much of a single response line is retained.
const maxLine = 4096

// ErrTimeout is returned by a transport read when no byte arrived in time.
var ErrTimeout = errors.New("fs1: read timeout")

// idleReader turns an empty read without error into ErrTimeout, so that
// bufio does not give up with io.ErrNoProgress on a quiet serial line.
type idleReader struct{ io.Reader }

func (r idleReader) Read(b []byte) (int, error) {
	n, err := r.Reader.Read(b)
	if n == 0 && err == nil {
		return 0, ErrTimeout
	}
	return n, err
}

// Client speaks FS1 over a byte transport whose Read returns after a short
// timeout, either with ErrTimeout or with zero bytes and no error.
type Client struct {
	mu      sync.Mutex
	w       io.Writer
	r       *bufio.Reader
	timeout time.Duration
}

// NewClient wraps a transport. Commands are serialized.
func NewClient(t io.ReadWriter) *Client {
	return &Client{w: t, r: bufio.NewReader(idleReader{t}), timeout: DefaultTimeout}
}

// Command sends one request and waits for its terminal reply. Every ENTRY
// line of the reply is passed to entry, which may be nil.
func (c *Client) Command(args string, timeout time.Duration, entry func(string)) (string, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	var token [8]byte
	if _, err := rand.Read(token[:]); err != nil {
		return "", EIO
	}
	id := hex.EncodeToString(token[:])
	msg := "\nFS1 " + id + " " + args + "\n"
	if n, err := io.WriteString(c.w, msg); err != nil || n != len(msg) {
		return "", EIO
	}
	prefix := "@FS1 " + id + " "
	deadline := time.Now().Add(timeout)
	var line strings.Builder
	for time.Now().Before(deadline) {
		b, err := c.r.ReadByte()
		if err == ErrTimeout {
			continue
		}
		if err != nil {
			return "", EIO
		}
		if b != '\n' {
			if line.Len() < maxLine {
				line.WriteByte(b)
			}
			continue
		}
		s := strings.TrimSuffix(line.String(), "\r")
		line.Reset()
		if !strings.HasPrefix(s, prefix) {
			continue
		}
		status, value, _ := strings.Cut(strings.TrimPrefix(s, prefix), " ")
		switch status {
		case "ENTRY":
			if entry != nil {
				entry(value)
			}
		case "OK":
			return value, nil
		case "ENOENT":
			return "", ENOENT
		case "EINVAL":
			return "", EINVAL
		case "EEXIST":
			return "", EEXIST
		case "ENOSPC":
			return "", ENOSPC
		default:
			return "", EIO
		}
	}
	return "", EIO
}
