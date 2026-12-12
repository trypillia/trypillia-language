package fs1

import (
	"fmt"
	"time"
)

const (
	helloReply    = "Trypillia"
	helloAttempts = 3
	helloTimeout  = 1500 * time.Millisecond
)

// Handshake verifies that a Trypillia FS1 firmware is on the other end.
func (c *Client) Handshake() error {
	var last error
	for attempt := 0; attempt < helloAttempts; attempt++ {
		value, err := c.Command("hello", helloTimeout, nil)
		if err == nil && value == helloReply {
			return nil
		}
		if err == nil {
			err = EIO
		}
		last = err
	}
	return fmt.Errorf("Trypillia FS1 did not respond: %w", last)
}

// Ping checks that the device still answers.
func (c *Client) Ping() error {
	_, err := c.Command("hello", DefaultTimeout, nil)
	return err
}
