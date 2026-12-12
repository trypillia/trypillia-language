package fs1

import "strconv"

// Create makes an empty file.
func (c *Client) Create(name string) error {
	_, err := c.op("create", name, "")
	return err
}

// Truncate sets the size of a file.
func (c *Client) Truncate(name string, size int64) error {
	_, err := c.op("truncate", name, strconv.FormatInt(size, 10))
	return err
}

// Remove deletes a file.
func (c *Client) Remove(name string) error {
	_, err := c.op("remove", name, "")
	return err
}

// Rename moves a file to a new name.
func (c *Client) Rename(from, to string) error {
	dest, err := Key(to)
	if err != nil {
		return err
	}
	_, err = c.op("rename", from, dest)
	return err
}

// SetModified sets the modification time, in Unix seconds.
func (c *Client) SetModified(name string, sec int64) error {
	_, err := c.op("mtime", name, strconv.FormatInt(sec, 10))
	return err
}
