module trypillia/drive

go 1.22

require (
	trypillia/fs1 v0.0.0
	github.com/winfsp/cgofuse v1.6.0
	go.bug.st/serial v1.6.4
)

require (
	github.com/creack/goselect v0.1.2 // indirect
	golang.org/x/sys v0.19.0 // indirect
)

replace trypillia/fs1 => ../fs1
