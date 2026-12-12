package drive

import "trypillia/fs1"

// Device is an open Trypillia board.
type Device struct {
	client *fs1.Client
	port   Port
}

// Open performs the FS1 handshake over port. On failure the caller still
// owns the port and must close it.
func Open(port Port) (*Device, error) {
	client := fs1.NewClient(portAdapter{port})
	if err := client.Handshake(); err != nil {
		return nil, err
	}
	return &Device{client: client, port: port}, nil
}

// Close closes the underlying port.
func (d *Device) Close() error { return d.port.Close() }

// Ping checks that the board still answers.
func (d *Device) Ping() error { return d.client.Ping() }
