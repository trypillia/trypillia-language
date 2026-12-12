package fs1

import (
	"bytes"
	"errors"
	"strings"
	"testing"
)

func newTestClient() (*Client, *fakeDevice) {
	dev := newFakeDevice()
	return NewClient(dev), dev
}

func TestHandshake(t *testing.T) {
	c, _ := newTestClient()
	if err := c.Handshake(); err != nil {
		t.Fatal(err)
	}
	if err := c.Ping(); err != nil {
		t.Fatal(err)
	}
}

func TestKey(t *testing.T) {
	good := []string{"main.try", "a", strings.Repeat("x", MaxNameLen)}
	for _, name := range good {
		if _, err := Key(name); err != nil {
			t.Errorf("Key(%q): %v", name, err)
		}
	}
	bad := map[string]Errno{
		"":                                ENOENT,
		".":                               ENOENT,
		"..":                              ENOENT,
		"a/b":                             ENOENT,
		"a\\b":                            ENOENT,
		".boot_guard":                     ENOENT,
		"tab\there":                       EINVAL,
		strings.Repeat("x", MaxNameLen+1): ENAMETOOLONG,
	}
	for name, want := range bad {
		if _, err := Key(name); err != want {
			t.Errorf("Key(%q) = %v, want %v", name, err, want)
		}
	}
}

func TestCreateWriteRead(t *testing.T) {
	c, _ := newTestClient()
	if err := c.Create("main.try"); err != nil {
		t.Fatal(err)
	}
	if err := c.Create("main.try"); err != EEXIST {
		t.Fatalf("second create: %v", err)
	}
	payload := bytes.Repeat([]byte("0123456789"), 130) // spans three chunks
	if n, err := c.Write("main.try", 0, payload); err != nil || n != len(payload) {
		t.Fatalf("write: %d %v", n, err)
	}
	info, err := c.Stat("main.try")
	if err != nil || info.Size != int64(len(payload)) {
		t.Fatalf("stat: %+v %v", info, err)
	}
	got := make([]byte, len(payload)+100)
	n, err := c.Read("main.try", 0, got)
	if err != nil || n != len(payload) || !bytes.Equal(got[:n], payload) {
		t.Fatalf("read: %d %v", n, err)
	}
	part := make([]byte, 20)
	if n, err := c.Read("main.try", 505, part); err != nil || n != 20 || !bytes.Equal(part, payload[505:525]) {
		t.Fatalf("offset read: %d %v", n, err)
	}
}

func TestListRenameRemove(t *testing.T) {
	c, _ := newTestClient()
	for _, name := range []string{"b.try", "a.try"} {
		if err := c.Create(name); err != nil {
			t.Fatal(err)
		}
	}
	names, err := c.List()
	if err != nil || strings.Join(names, ",") != "a.try,b.try" {
		t.Fatalf("list: %v %v", names, err)
	}
	if err := c.Rename("a.try", "c.try"); err != nil {
		t.Fatal(err)
	}
	if _, err := c.Stat("a.try"); err != ENOENT {
		t.Fatalf("stat old name: %v", err)
	}
	if err := c.Remove("c.try"); err != nil {
		t.Fatal(err)
	}
	if err := c.Remove("c.try"); err != ENOENT {
		t.Fatalf("remove twice: %v", err)
	}
}

func TestTruncateAndModified(t *testing.T) {
	c, _ := newTestClient()
	if err := c.Create("x"); err != nil {
		t.Fatal(err)
	}
	if err := c.Truncate("x", 7); err != nil {
		t.Fatal(err)
	}
	if err := c.SetModified("x", 1700000000); err != nil {
		t.Fatal(err)
	}
	info, err := c.Stat("x")
	if err != nil || info.Size != 7 || info.Modified != 1700000000 {
		t.Fatalf("stat: %+v %v", info, err)
	}
}

func TestSpace(t *testing.T) {
	c, _ := newTestClient()
	total, free, err := c.Space()
	if err != nil || total != 1000000 || free != 640000 {
		t.Fatalf("space: %d %d %v", total, free, err)
	}
}

func TestInvalidNameSkipsDevice(t *testing.T) {
	c, dev := newTestClient()
	if err := c.Create("../etc"); !errors.Is(err, ENOENT) {
		t.Fatalf("create: %v", err)
	}
	if dev.out.Len() != 0 || len(dev.files) != 0 {
		t.Fatal("device was contacted")
	}
}
