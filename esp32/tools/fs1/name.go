package fs1

import (
	"encoding/hex"
	"strings"
)

// MaxNameLen is the longest file name, in bytes, the firmware accepts.
const MaxNameLen = 30

// hiddenName is the firmware's internal boot marker and is never exposed.
const hiddenName = ".boot_guard"

// Key validates a bare file name and returns its wire encoding.
func Key(name string) (string, error) {
	if len(name) > MaxNameLen {
		return "", ENAMETOOLONG
	}
	if name == "" || strings.ContainsAny(name, "/\\") || strings.Contains(name, "..") || name == "." || name == hiddenName {
		return "", ENOENT
	}
	for _, c := range name {
		if c < 32 || c == 127 {
			return "", EINVAL
		}
	}
	return hex.EncodeToString([]byte(name)), nil
}
