package fs1

import (
	"bytes"
	"encoding/hex"
	"fmt"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"
)

// fakeDevice is an in-memory FS1 firmware. It satisfies io.ReadWriter and
// answers each complete request line synchronously.
type fakeDevice struct {
	mu    sync.Mutex
	in    bytes.Buffer // bytes written by the client, not yet a full line
	out   bytes.Buffer // bytes waiting to be read by the client
	files map[string][]byte
	mtime map[string]int64
}

func newFakeDevice() *fakeDevice {
	return &fakeDevice{files: map[string][]byte{}, mtime: map[string]int64{}}
}

func (f *fakeDevice) Write(p []byte) (int, error) {
	f.mu.Lock()
	defer f.mu.Unlock()
	f.in.Write(p)
	for {
		raw := f.in.Bytes()
		i := bytes.IndexByte(raw, '\n')
		if i < 0 {
			break
		}
		line := string(raw[:i])
		f.in.Next(i + 1)
		f.handle(line)
	}
	return len(p), nil
}

func (f *fakeDevice) Read(b []byte) (int, error) {
	f.mu.Lock()
	n, _ := f.out.Read(b)
	f.mu.Unlock()
	if n == 0 {
		time.Sleep(time.Millisecond)
	}
	return n, nil
}

func (f *fakeDevice) reply(id, status, value string) {
	fmt.Fprintf(&f.out, "@FS1 %s %s %s\n", id, status, value)
}

func (f *fakeDevice) handle(line string) {
	fields := strings.Fields(line)
	if len(fields) < 3 || fields[0] != "FS1" {
		return
	}
	id, verb, args := fields[1], fields[2], fields[3:]
	name := ""
	if len(args) > 0 {
		raw, _ := hex.DecodeString(args[0])
		name = string(raw)
	}
	_, exists := f.files[name]
	switch verb {
	case "hello":
		f.reply(id, "OK", "Trypillia")
	case "list":
		names := make([]string, 0, len(f.files))
		for n := range f.files {
			names = append(names, n)
		}
		sort.Strings(names)
		for _, n := range names {
			f.reply(id, "ENTRY", hex.EncodeToString([]byte(n)))
		}
		f.reply(id, "OK", "")
	case "space":
		f.reply(id, "OK", "1000000 640000")
	case "create":
		if exists {
			f.reply(id, "EEXIST", "")
			return
		}
		f.files[name] = []byte{}
		f.reply(id, "OK", "")
	case "stat":
		if !exists {
			f.reply(id, "ENOENT", "")
			return
		}
		f.reply(id, "OK", fmt.Sprintf("%d %d", len(f.files[name]), f.mtime[name]))
	case "remove":
		if !exists {
			f.reply(id, "ENOENT", "")
			return
		}
		delete(f.files, name)
		delete(f.mtime, name)
		f.reply(id, "OK", "")
	case "rename":
		raw, _ := hex.DecodeString(args[1])
		if !exists {
			f.reply(id, "ENOENT", "")
			return
		}
		f.files[string(raw)] = f.files[name]
		f.mtime[string(raw)] = f.mtime[name]
		delete(f.files, name)
		delete(f.mtime, name)
		f.reply(id, "OK", "")
	case "mtime":
		sec, _ := strconv.ParseInt(args[1], 10, 64)
		f.mtime[name] = sec
		f.reply(id, "OK", "")
	case "truncate":
		size, _ := strconv.Atoi(args[1])
		data := f.files[name]
		for len(data) < size {
			data = append(data, 0)
		}
		f.files[name] = data[:size]
		f.reply(id, "OK", "")
	case "read":
		off, _ := strconv.Atoi(args[1])
		count, _ := strconv.Atoi(args[2])
		data := f.files[name]
		if off > len(data) {
			off = len(data)
		}
		end := min(off+count, len(data))
		f.reply(id, "OK", hex.EncodeToString(data[off:end]))
	case "write":
		off, _ := strconv.Atoi(args[1])
		payload, _ := hex.DecodeString(args[2])
		data := f.files[name]
		for len(data) < off+len(payload) {
			data = append(data, 0)
		}
		copy(data[off:], payload)
		f.files[name] = data
		f.reply(id, "OK", "")
	default:
		f.reply(id, "EINVAL", "")
	}
}
