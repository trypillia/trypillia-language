package drive

import "trypillia/fs1"

// Info describes a file.
type Info struct {
	Size     int64
	Modified int64 // Unix seconds
}

// Space reports the capacity of the board's file system, in bytes.
type Space struct {
	Total int64
	Free  int64
}

// Listing is a snapshot of the files on the board.
type Listing struct {
	names []string
	infos []fs1.Info
}

// Count returns the number of files.
func (l *Listing) Count() int { return len(l.names) }

// Name returns the name of file i.
func (l *Listing) Name(i int) string { return l.names[i] }

// Size returns the size of file i in bytes.
func (l *Listing) Size(i int) int64 { return l.infos[i].Size }

// Modified returns the modification time of file i in Unix seconds.
func (l *Listing) Modified(i int) int64 { return l.infos[i].Modified }

// Stat returns the size and modification time of a file.
func (d *Device) Stat(name string) (*Info, error) {
	info, err := d.client.Stat(name)
	if err != nil {
		return nil, err
	}
	return &Info{Size: info.Size, Modified: info.Modified}, nil
}

// Space returns the total and free bytes of the file system.
func (d *Device) Space() (*Space, error) {
	total, free, err := d.client.Space()
	if err != nil {
		return nil, err
	}
	return &Space{Total: int64(total), Free: int64(free)}, nil
}

// List returns every file together with its size and modification time.
// A file that disappears between the listing and its stat is skipped.
func (d *Device) List() (*Listing, error) {
	names, err := d.client.List()
	if err != nil {
		return nil, err
	}
	l := &Listing{}
	for _, name := range names {
		info, err := d.client.Stat(name)
		if err == fs1.ENOENT {
			continue
		}
		if err != nil {
			return nil, err
		}
		l.names = append(l.names, name)
		l.infos = append(l.infos, info)
	}
	return l, nil
}
