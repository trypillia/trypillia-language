package main

import (
	"bufio"
	"fmt"
	"os"
	"strings"
)

// A desktop file monitor can retain an inode after a lazy unmount. Keep the
// control fd of our own FUSE connection so a disconnect releases those requests.
func connectionControl(point string) *os.File {
	f, err := os.Open("/proc/self/mountinfo")
	if err != nil {
		return nil
	}
	defer f.Close()
	path := strings.NewReplacer("\\", "\\134", " ", "\\040", "\t", "\\011", "\n", "\\012").Replace(point)
	scanner := bufio.NewScanner(f)
	for scanner.Scan() {
		left, right, ok := strings.Cut(scanner.Text(), " - ")
		fields, kind := strings.Fields(left), strings.Fields(right)
		if !ok || len(fields) < 5 || len(kind) < 2 || fields[4] != path || !strings.HasPrefix(kind[0], "fuse") || kind[1] != "Trypillia" {
			continue
		}
		var minor uint32
		if _, err := fmt.Sscanf(fields[2], "0:%d", &minor); err != nil {
			continue
		}
		fd, _ := os.OpenFile(fmt.Sprintf("/sys/fs/fuse/connections/%d/abort", minor), os.O_WRONLY, 0)
		return fd
	}
	return nil
}
