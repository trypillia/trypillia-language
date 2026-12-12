package main

import (
	"fmt"
	"path/filepath"
	"strings"
	"time"

	"trypillia/fs1"

	"go.bug.st/serial"
)

type device struct {
	port   serial.Port
	client *fs1.Client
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
	d := &device{port: p, client: fs1.NewClient(p)}
	if err := d.client.Handshake(); err != nil {
		p.Close()
		return nil, fmt.Errorf("%s: %w", path, err)
	}
	return d, nil
}

// command is a thin adapter kept while the FUSE layer moves to the typed
// client operations.
func (d *device) command(args string, entry func(string)) (string, int) {
	value, err := d.client.Command(args, fs1.DefaultTimeout, entry)
	return value, errno(err)
}
