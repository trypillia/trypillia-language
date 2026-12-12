package drive

import "trypillia/fs1"

// Read returns up to size bytes of a file starting at off. The result is
// shorter than size at the end of the file.
func (d *Device) Read(name string, off int64, size int) ([]byte, error) {
	if size < 0 || off < 0 {
		return nil, fs1.EINVAL
	}
	buf := make([]byte, size)
	n, err := d.client.Read(name, off, buf)
	if err != nil {
		return nil, err
	}
	return buf[:n], nil
}

// Write stores data in a file starting at off.
func (d *Device) Write(name string, off int64, data []byte) error {
	if off < 0 {
		return fs1.EINVAL
	}
	_, err := d.client.Write(name, off, data)
	return err
}

// Create makes an empty file.
func (d *Device) Create(name string) error { return d.client.Create(name) }

// Truncate sets the size of a file.
func (d *Device) Truncate(name string, size int64) error { return d.client.Truncate(name, size) }

// Remove deletes a file.
func (d *Device) Remove(name string) error { return d.client.Remove(name) }

// Rename moves a file to a new name.
func (d *Device) Rename(from, to string) error { return d.client.Rename(from, to) }

// SetModified sets the modification time in Unix seconds.
func (d *Device) SetModified(name string, sec int64) error {
	return d.client.SetModified(name, sec)
}
