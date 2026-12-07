package main

import (
	"context"
	"flag"
	"log"
	"os"
	"os/signal"
	"path/filepath"
	"runtime"
	"strings"
	"syscall"
	"time"

	"github.com/winfsp/cgofuse/fuse"
	"go.bug.st/serial/enumerator"
)

func candidates(port string) []string {
	if port != "" {
		return []string{port}
	}
	ports, _ := enumerator.GetDetailedPortsList()
	var result []string
	for _, p := range ports {
		if p.IsUSB && strings.EqualFold(p.VID, "1a86") && strings.EqualFold(p.PID, "7523") {
			result = append(result, p.Name)
		}
	}
	return result
}

func mount(ctx context.Context, d *device, point string) bool {
	defer d.port.Close()
	if runtime.GOOS != "windows" {
		if err := os.Mkdir(point, 0700); err == nil {
			defer os.Remove(point) // Only removes our own empty mount directory.
		} else if !os.IsExist(err) {
			log.Print(err)
			return false
		}
	}
	fs := &drive{d: d, ready: make(chan struct{})}
	host := fuse.NewFileSystemHost(fs)
	options := []string{"-o", "fsname=Trypillia,attr_timeout=0,entry_timeout=0,negative_timeout=0"}
	if runtime.GOOS == "windows" {
		options = append(options, "-o", "volname=Trypillia")
	} else {
		options = append(options, "-o", "direct_io")
	}
	done := make(chan struct{})
	defer close(done)
	go func() {
		select {
		case <-fs.ready:
		case <-done:
			return
		}
		control := connectionControl(point)
		if control != nil {
			defer control.Close()
		}
		disconnect := func() {
			host.Unmount()
			if control != nil {
				_, _ = control.WriteString("1")
			}
		}
		for {
			select {
			case <-done:
				return
			case <-ctx.Done():
				disconnect()
				return
			case <-time.After(3 * time.Second):
			}
			if _, c := d.command("hello", nil); c != 0 {
				disconnect()
				return
			}
		}
	}()
	log.Printf("Mounting Trypillia at %s", point)
	return host.Mount(point, options)
}

func main() {
	port := flag.String("port", "", "serial device or COM port (default: discover CH340)")
	point := flag.String("mount", "", "mount directory or free Windows drive letter")
	once := flag.Bool("once", false, "exit after one mount")
	flag.Parse()
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()
	if *point == "" {
		if runtime.GOOS == "windows" {
			for letter := 'Z'; letter >= 'D'; letter-- {
				drive := string(letter) + ":"
				if _, err := os.Stat(drive + "\\"); os.IsNotExist(err) {
					*point = drive
					break
				}
			}
			if *point == "" {
				log.Fatal("No drive letter available")
			}
		} else {
			home, err := os.UserHomeDir()
			if err != nil {
				log.Fatal(err)
			}
			*point = filepath.Join(home, "Trypillia")
		}
	}
	for ctx.Err() == nil {
		for _, p := range candidates(*port) {
			d, e := connect(p)
			if e != nil {
				if *once {
					log.Fatal(e)
				}
				continue
			}
			ok := mount(ctx, d, *point)
			if *once {
				if !ok {
					os.Exit(1)
				}
				return
			}
			break
		}
		if *once {
			log.Fatal("Trypillia USB device not found")
		}
		select {
		case <-ctx.Done():
		case <-time.After(3 * time.Second):
		}
	}
}
