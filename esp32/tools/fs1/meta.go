package fs1

import (
	"encoding/hex"
	"fmt"
)

// Info describes a file.
type Info struct {
	Size     int64
	Modified int64 // Unix seconds
}

// op sends a per-file command. The trailing space after an empty tail is
// part of the wire format the firmware already accepts.
func (c *Client) op(verb, name, tail string) (string, error) {
	key, err := Key(name)
	if err != nil {
		return "", err
	}
	return c.Command(verb+" "+key+" "+tail, c.timeout, nil)
}

// Stat returns the size and modification time of a file.
func (c *Client) Stat(name string) (Info, error) {
	value, err := c.op("stat", name, "")
	if err != nil {
		return Info{}, err
	}
	var info Info
	if _, err := fmt.Sscan(value, &info.Size, &info.Modified); err != nil || info.Size < 0 {
		return Info{}, EIO
	}
	return info, nil
}

// List returns the names of all files. The firmware has a single flat
// directory.
func (c *Client) List() ([]string, error) {
	var names []string
	_, err := c.Command("list", c.timeout, func(s string) {
		raw, e := hex.DecodeString(s)
		if e != nil {
			return
		}
		if _, e := Key(string(raw)); e == nil {
			names = append(names, string(raw))
		}
	})
	if err != nil {
		return nil, err
	}
	return names, nil
}

// Space returns total and free bytes of the file system.
func (c *Client) Space() (total, free uint64, err error) {
	value, err := c.Command("space", c.timeout, nil)
	if err != nil {
		return 0, 0, err
	}
	if _, e := fmt.Sscan(value, &total, &free); e != nil {
		return 0, 0, EIO
	}
	return total, free, nil
}
