package fs1

import (
	"encoding/hex"
	"fmt"
)

// Chunk is the largest payload moved by a single read or write command.
const Chunk = 512

// Read fills b from the file at offset off. It returns the number of bytes
// read, which is short at the end of the file; that is not an error. When an
// error occurs the count of bytes already stored in b is still returned.
func (c *Client) Read(name string, off int64, b []byte) (int, error) {
	done := 0
	for done < len(b) {
		count := min(Chunk, len(b)-done)
		value, err := c.op("read", name, fmt.Sprintf("%d %d", off+int64(done), count))
		if err != nil {
			return done, err
		}
		data, e := hex.DecodeString(value)
		if e != nil || len(data) > count {
			return done, EIO
		}
		copy(b[done:], data)
		done += len(data)
		if len(data) < count {
			break
		}
	}
	return done, nil
}

// Write stores b in the file at offset off. It returns the number of bytes
// written, which on error is the part that did reach the device.
func (c *Client) Write(name string, off int64, b []byte) (int, error) {
	done := 0
	for done < len(b) {
		count := min(Chunk, len(b)-done)
		_, err := c.op("write", name, fmt.Sprintf("%d %s", off+int64(done), hex.EncodeToString(b[done:done+count])))
		if err != nil {
			return done, err
		}
		done += count
	}
	return done, nil
}
