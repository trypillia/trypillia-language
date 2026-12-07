package main

import (
	"bufio"
	"crypto/rand"
	"encoding/hex"
	"fmt"
	"io"
	"path/filepath"
	"strings"
	"sync"
	"time"

	"github.com/winfsp/cgofuse/fuse"
	"go.bug.st/serial"
)

type timedReader struct{ serial.Port }

func (r timedReader) Read(b []byte) (int, error) {
	n, e := r.Port.Read(b)
	if n == 0 && e == nil {
		return 0, errTimeout
	}
	return n, e
}

var errTimeout = fmt.Errorf("serial read timeout")

type device struct {
	port   serial.Port
	reader *bufio.Reader
	mu     sync.Mutex
}

func connect(path string) (*device, error) {
	mode := &serial.Mode{BaudRate: 115200, InitialStatusBits: &serial.ModemOutputBits{}}
	if resolved, _ := filepath.EvalSymlinks(path); strings.HasPrefix(resolved, "/dev/pts/") {
		mode.InitialStatusBits = nil
	}
	p, err := serial.Open(path, mode)
	if err != nil {
		return nil, err
	}
	if err = p.SetReadTimeout(250 * time.Millisecond); err != nil {
		p.Close()
		return nil, err
	}
	d := &device{port: p, reader: bufio.NewReader(timedReader{p})}
	var lastCode int
	for attempt := 0; attempt < 3; attempt++ {
		result, code := d.commandTimeout("hello", nil, 1500*time.Millisecond)
		if code == 0 && result == "Trypillia" {
			return d, nil
		}
		lastCode = code
	}
	p.Close()
	return nil, fmt.Errorf("%s: Trypillia FS1 did not respond (code %d)", path, lastCode)
}

func (d *device) command(args string, entry func(string)) (string, int) {
	return d.commandTimeout(args, entry, 4*time.Second)
}

func (d *device) commandTimeout(args string, entry func(string), timeout time.Duration) (string, int) {
	d.mu.Lock()
	defer d.mu.Unlock()
	var token [8]byte
	if _, err := rand.Read(token[:]); err != nil {
		return "", -fuse.EIO
	}
	id := hex.EncodeToString(token[:])
	msg := "\nFS1 " + id + " " + args + "\n"
	if n, err := io.WriteString(d.port, msg); err != nil || n != len(msg) {
		return "", -fuse.EIO
	}
	prefix := "@FS1 " + id + " "
	deadline := time.Now().Add(timeout)
	var line strings.Builder
	for time.Now().Before(deadline) {
		b, err := d.reader.ReadByte()
		if err == errTimeout {
			continue
		}
		if err != nil {
			return "", -fuse.EIO
		}
		if b != '\n' {
			if line.Len() < 4096 {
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
			return value, 0
		case "ENOENT":
			return "", -fuse.ENOENT
		case "EINVAL":
			return "", -fuse.EINVAL
		case "EEXIST":
			return "", -fuse.EEXIST
		case "ENOSPC":
			return "", -fuse.ENOSPC
		default:
			return "", -fuse.EIO
		}
	}
	return "", -fuse.EIO
}
